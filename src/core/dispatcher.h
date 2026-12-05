#pragma once

/// @file dispatcher.h
/// @brief Command validation in the spec's check order (§2.2), the device commands, `set_params`
/// and the `ready` builder. Radio commands are handed to RadioCommands only once fully validated.
/// @ingroup kite_core

#include "core/core_commands.h"
#include "core/event_queue.h"
#include "core/host_link.h"
#include "core/stats.h"
#include "hal/platform_hal.h"

#include <cstddef>
#include <cstdint>

namespace kite::core {

/// The id of the development-build radio param `test_fcs_xor` (spec §4 leaves 0x80..0xFF to vendors):
/// two bytes, little-endian; the FCS of the next frame the radio transmits is XORed with the value,
/// then the param is back to 0. Conformance check Q2 needs a frame with a bad FCS, which a radio with
/// a hardware FCS cannot send on its own. A release build answers it `unsupported`.
static constexpr uint8_t DEV_PARAM_TEST_FCS_XOR = 0x80;

/// @brief What the composition root tells `ready` about this build.
struct DeviceInfo {
  const char *fw_version{""};                 ///< The `fw_version` info TLV (ASCII), e.g. from `git describe`.
  const char *board{""};                      ///< The `board` info TLV (ASCII); empty omits it.
  bridle::Chip chip{bridle::Chip::NRF52840};  ///< `ready.mcu`: the MCU that runs the firmware.
  uint32_t caps{0};                           ///< `bridle::device_caps` bits.
  bool dev_params{false};                     ///< A development build: DEV_PARAM_TEST_FCS_XOR is accepted.
};

/// How long a pending reboot waits, in ms, for the queued replies to leave a link that takes bytes: for the
/// transmitter to send them and, on USB, for the host to poll them. A time the link itself withholds bytes
/// (hal::LinkHal::tx_withhold_max_ms()) comes on top, see reboot_drain_bound_ms().
static constexpr uint32_t REBOOT_DRAIN_MAX_MS = 200;

/// The longest a pending reboot waits for the queued replies to leave, in ms, on links that withhold bytes for up to
/// @p link_withhold_ms: the time the link withholds them plus REBOOT_DRAIN_MAX_MS. The bound is never shorter than
/// the withholding, so a reply queued while the link was still waiting is not dropped by the reboot; a link that
/// never accepts a byte still cannot hold the reboot back longer.
[[nodiscard]] constexpr uint32_t reboot_drain_bound_ms(uint32_t link_withhold_ms) {
  return link_withhold_ms + REBOOT_DRAIN_MAX_MS;
}

/// @brief Turns validated host commands into calls on the core, and answers the rest.
///
/// **Check order** (spec §2.2), answering only the first failure: a known host `msg_type`
/// (`unknown_type`), the body layout (`malformed`, the codec's decode), the radio index
/// (`no_such_radio`), the capability the command needs (`unsupported`), the radio's configuration
/// (`not_configured`), then the values (`out_of_range`, `payload_too_long`, `radio_busy`, `not_receiving`).
///
/// **set_params is atomic.** Every TLV is judged, in order, against a staged copy of the radio's
/// params (so a TLV sees what the ones before it set), `unsupported` before `out_of_range`. The first
/// failing TLV is named in one `error` and nothing changes; otherwise a radio that is transmitting
/// answers `radio_busy` (detail 0), and a radio that is not takes every value in one critical section and
/// answers one `params_ack`. `phy_profile` must be the first TLV when it is present.
///
/// **gfsk_raw params.** Each TLV is checked against spec §4 (value ranges, `preamble_detect_bits`
/// fewer than the sync word has, `rx_capture_bytes` within `max_payload_bytes`) and then offered to the radio's port,
/// which says whether the chip can do it, including what it must program later; both answer
/// `out_of_range`. A radio whose profile is not `gfsk_raw` answers `unsupported`, as for any param of
/// another profile. `params_ack` echoes each value, `rx_bw_hz` as the chip applies it.
///
/// **Details.** `out_of_range` names the field: the TLV id for `set_params`, otherwise the position
/// of the field in the command's `seq` list in `bridle.ksy` (0-based, `bridle::field`).
/// `unsupported` names the capability by its bit position, or the TLV id.
///
/// **Replies.** A command yields exactly one reply: its own, `ack`, or `error`. The `ack` of `rx_on`,
/// `rx_scan` and `idle` is queued before the command's effect, so it precedes any event the effect
/// raises. `soft_reset`, `enter_bootloader` and `enter_loader` queue their `ack` and then wait in service_reboot()
/// for it, and every reply queued before it, to leave before they reboot (reboot_drain_bound_ms() at most); the
/// dispatcher takes no further command meanwhile.
class Dispatcher : public CommandHandler, public ReadySource {
 public:
  /// A dispatcher for @p info, answering into @p queue and driving @p radios.
  Dispatcher(const DeviceInfo &info, EventQueue &queue, Stats &stats, RadioCommands &radios, hal::PlatformHal &platform)
      : info_(info), queue_(queue), stats_(stats), radios_(radios), platform_(platform) {}

  /// Takes the protocol state back to a boot's (spec §2.1) after the host link was released or taken over: the
  /// radios idle and unconfigured, `event_mask` at its boot value, the event queue empty. With @p takeover the
  /// `ready` reports `reset_cause` `link_takeover` from now on, until the next reboot. Ignored while a
  /// reboot is pending: the reboot does all of it.
  void reset_protocol_state(bool takeover) override;

  /// False while a `get_rssi` waits for its reading: the command behind it waits in the link's buffer until the
  /// reply is queued, so no reply overtakes it (spec §2.2).
  [[nodiscard]] bool ready_for_command() const override { return !radios_.reading_pending(); }

  /// Runs one command in a critical section of its own (ADR 0005); `set_params` judges its TLVs outside
  /// any section and applies them in one, so no section grows with the number of TLVs.
  void handle_command(const codec::Message &message, bool loader_served) override;

  /// True from the `ack` of a `soft_reset`, `enter_bootloader` or `enter_loader` until the reboot happens.
  [[nodiscard]] bool reboot_pending() const { return reboot_ != Reboot::NONE; }
  /// Performs a pending reboot once the replies have left (@p output_drained: the event queue and every
  /// link's staged bytes are empty and its transmitters have sent what they took) or reboot_drain_bound_ms() of
  /// @p link_withhold_ms (HostLinks::tx_withhold_max_ms()) have passed since the request. The main loop calls it
  /// every pass.
  void service_reboot(bool output_drained, uint32_t link_withhold_ms);

  /// Encodes the `ready` body for @p cmd_seq (0 for the unsolicited boot `ready`) into @p out, for a link whose loader
  /// is served or not (@p loader_served): a build with cap `loader_entry` states it as `loader_link` (spec §4).
  /// @return the body length; 0 if it does not fit.
  size_t build_ready(uint8_t cmd_seq, bool loader_served, uint8_t *out, size_t capacity) override;

 private:
  /// The body of handle_command() for a caller that has taken the sections it needs.
  void handle_unlocked_(const codec::Message &message);
  /// Runs one decoded command body: one overload per host command, answering through the queue. The generic
  /// overload below is never reached for a reply type (bridle::is_known_command() keeps it out) but visit_body()
  /// instantiates it.
  /// @param type the message type of the frame.
  /// @param seq the frame's `seq`, which every answer to the command echoes as `cmd_seq`.
  /// @param body the decoded body.
  void run_(uint8_t type, uint8_t seq, const codec::EmptyBody &body);
  void run_(uint8_t type, uint8_t seq, const codec::RadioOnly &body);
  void run_(uint8_t type, uint8_t seq, const codec::SetParams &body);
  void run_(uint8_t type, uint8_t seq, const codec::RxOn &body);
  void run_(uint8_t type, uint8_t seq, const codec::Tx &body);
  void run_(uint8_t type, uint8_t seq, const codec::RxScan &body);
  void run_(uint8_t type, uint8_t seq, const codec::GetStats &body);
  void run_(uint8_t type, uint8_t seq, const codec::EnterBootloader &body);
  void run_(uint8_t type, uint8_t seq, const codec::EnterLoader &body);
  template<class Other> void run_(uint8_t /*type*/, uint8_t /*seq*/, const Other & /*body*/) {}

  /// Queues the `ack` of command @p seq.
  void ack_(uint8_t seq);
  /// A reboot a command asked for.
  enum class Reboot : uint8_t {
    NONE,        ///< None pending.
    SOFT,        ///< `soft_reset`.
    BOOTLOADER,  ///< `enter_bootloader`.
    LOADER,      ///< `enter_loader`.
  };
  /// Records that @p kind is due once the `ack` has left.
  void request_reboot_(Reboot kind);
  /// Queues `error_(cmd_seq, code, detail)`.
  void error_(uint8_t cmd_seq, bridle::ErrorCode code, uint16_t detail);
  /// Checks radio index and capability; answers the first failure. @return true if the command may go on.
  bool check_radio_(uint8_t seq, uint8_t radio, uint32_t needed_caps);
  /// What a `set_params` for one radio would leave behind, built TLV by TLV while it is judged and
  /// applied only when every TLV passed.
  struct StagedRadio {
    bool profile_present{false};  ///< A `phy_profile` TLV was seen (it resets the profile's params).
    bridle::PhyProfile profile{bridle::PhyProfile::IEEE802154_OQPSK_250K};  ///< Valid with @ref profile_present.
    bool sfd_touched{false};                                                ///< An `sfd` TLV was seen.
    uint8_t sfd{0};                                                         ///< Its value.
    bool min_psdu_touched{false};                                           ///< An `rx_min_psdu` TLV was seen.
    uint8_t min_psdu{0};                                                    ///< Its value.
    bool gfsk_touched{false};        ///< A `gfsk_raw` TLV was seen: @ref applied is to be set.
    GfskParams gfsk;                 ///< The `gfsk_raw` params as the host asked for them so far.
    GfskParams applied;              ///< @ref gfsk as the chip would apply it (the receiver bandwidth on its grid).
    bool power_touched{false};       ///< A `tx_power_dbm` TLV was seen.
    int8_t power_dbm{0};             ///< The requested power; the radio clamps it when applied.
    bool fcs_touched{false};         ///< A DEV_PARAM_TEST_FCS_XOR TLV was seen.
    uint16_t fcs_xor{0};             ///< Its mask.
    bool event_mask_touched{false};  ///< An `event_mask` TLV was seen (device scope).
    uint8_t event_mask{0};           ///< Its value, masked to the defined bits.
  };
  /// Judges one radio-scope TLV of `set_params` against @p staged and records its value there; changes
  /// nothing else. @param first the TLV is the first of the list. @return false with the error in @p code.
  [[nodiscard]] bool stage_radio_param_(uint8_t radio, const codec::Tlv &tlv, bool first, StagedRadio &staged,
                                        bridle::ErrorCode &code) const;
  /// Applies the staged values of a `set_params` that passed every check, in one critical section, and
  /// queues its `params_ack`; a radio that transmits answers `radio_busy` instead and changes nothing.
  void apply_staged_(uint8_t seq, const codec::SetParams &body, const StagedRadio &staged);
  /// The profile params are judged against while staging: the staged `phy_profile`, else the radio's.
  [[nodiscard]] bridle::PhyProfile staged_profile_(uint8_t radio, const StagedRadio &staged) const;
  /// Reads the value of @p tlv, a `gfsk_raw` param of @p radio, into @p params and checks its range
  /// (spec §4). @return false when the length or the value is wrong.
  bool parse_gfsk_param_(uint8_t radio, const codec::Tlv &tlv, GfskParams &params) const;
  /// Checks the values of a `tx` in the spec's order (`out_of_range`, `payload_too_long`, `radio_busy`),
  /// answering the first failure. @return true if the `tx` may go on.
  bool check_tx_values_(uint8_t seq, uint8_t radio, const codec::Tx &tx);
  /// True when the strobe of a `tx` is inside every limit of spec §5.
  [[nodiscard]] bool strobe_ok_(uint8_t radio, const codec::Strobe &strobe) const;
  /// True when the `at_time` of @p tx is 1 ms to 1.1 s after now and, with a strobe, its first frame
  /// would start at least @p radio's ramp-up after now (spec §5).
  [[nodiscard]] bool at_time_ok_(uint8_t radio, const codec::Tx &tx) const;
  /// True when @p hz is a frequency @p radio accepts.
  [[nodiscard]] bool frequency_ok_(uint8_t radio, uint32_t hz) const;
  /// The profile params are judged against: the one set, else the first the radio offers.
  [[nodiscard]] bridle::PhyProfile effective_profile_(uint8_t radio) const;

  DeviceInfo info_;                  ///< Identity for `ready`.
  EventQueue &queue_;                ///< Where replies go.
  Stats &stats_;                     ///< Read by `get_stats`.
  RadioCommands &radios_;            ///< The core.
  hal::PlatformHal &platform_;       ///< Reset services and the clock.
  Reboot reboot_{Reboot::NONE};      ///< The reboot waiting for its `ack` to leave.
  uint32_t reboot_requested_ms_{0};  ///< `uptime_ms` when it was requested.
  bool took_over_{false};            ///< A host link takeover happened since boot: `ready` reports `link_takeover`.
  bool loader_served_{false};        ///< The loader serves the link of the command in hand (spec §3.3).
};

}  // namespace kite::core
