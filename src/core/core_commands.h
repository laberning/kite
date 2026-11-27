#pragma once

/// @file core_commands.h
/// @brief What the dispatcher hands over once a radio command has been validated completely, and
/// what it may ask the core about its radios while validating.
/// @ingroup kite_core

#include "bridle_protocol.h"
#include "core/codec/messages.h"
#include "core/profile_gfsk.h"
#include "hal/radio_hal.h"

#include <cstdint>

namespace kite::core {

/// @brief A radio's state, as the diagram of spec §9 names them (`Receiving` and `Strobe`/`TxMain`
/// are folded into RECEIVING and TX).
enum class RadioState : uint8_t {
  UNCONFIGURED,  ///< Its profile or a required param is not set yet.
  IDLE,          ///< Configured, doing nothing.
  RX,            ///< Receiving continuously on one frequency.
  SCAN,          ///< Receiving while cycling through a frequency list.
  RECEIVING,     ///< A frame is arriving (from the SFD).
  TX,            ///< Transmitting, strobe included.
};

/// @brief The `gfsk_raw` params of a radio (spec §4): the modem's, which the port programs, and the
/// ones the core keeps itself. All are back to their defaults after every `phy_profile`.
struct GfskParams {
  hal::GfskConfig modem;  ///< What the port programs; `rx_bw_hz` as the chip applied it.
  /// How long after a preamble the sync word may take, in µs (`sync_timeout_us`); 0 = the longest wait,
  /// gfsk::SYNC_TIMEOUT_MAX_US.
  uint32_t sync_timeout_us{0};
  uint8_t set{0};  ///< Which required params were set since the profile: gfsk::required bits.

  /// The wait for a sync word after a preamble, in µs: @ref sync_timeout_us, or the longest wait for 0.
  [[nodiscard]] uint32_t effective_sync_timeout_us() const {
    return sync_timeout_us != 0 ? sync_timeout_us : gfsk::SYNC_TIMEOUT_MAX_US;
  }
};

/// @brief The params a radio holds, and whether it may transmit and receive yet.
struct RadioConfig {
  bool profile_set{false};                                                ///< `phy_profile` was set since boot.
  bridle::PhyProfile profile{bridle::PhyProfile::IEEE802154_OQPSK_250K};  ///< Valid with @ref profile_set.
  bool sfd_set{false};  ///< `sfd` was set since the profile (802.15.4 only).
  uint8_t sfd{0};       ///< The start-of-frame delimiter, valid with @ref sfd_set.
  /// The smallest PHR length, FCS included, a received frame may announce and still be reported
  /// (`rx_min_psdu`, 802.15.4 only); 0 reports every frame. Back at 0 after `phy_profile`.
  uint8_t rx_min_psdu{0};
  int8_t tx_power_dbm{0};  ///< The applied TX power.
  GfskParams gfsk;         ///< The gfsk_raw params, meaningful when @ref profile is `gfsk_raw`.
  /// True when every param the profile requires before `tx`/`rx_on` is set (spec §4): the SFD on
  /// 802.15.4, the bit rate, deviation, sync word and `rx_capture_bytes` on gfsk_raw.
  [[nodiscard]] bool configured() const {
    if (!profile_set)
      return false;
    return profile == bridle::PhyProfile::GFSK_RAW ? gfsk.set == gfsk::required::ALL : sfd_set;
  }
};

/// @brief The core as the dispatcher sees it.
///
/// **Contract.** Every command method is called only with arguments the dispatcher has validated
/// against spec §2.2's check order: the radio exists and offers the capability, it is configured
/// where the command needs it, frequencies are in the band and (802.15.4) on a channel centre,
/// payload and strobe limits hold. The implementation does not validate again; it asserts the
/// preconditions in debug builds. Calls come from the main loop inside a critical section.
class RadioCommands {
 public:
  virtual ~RadioCommands() = default;

  // === Questions ===

  /// Number of radios, at most `MAX_RADIOS`.
  [[nodiscard]] virtual uint8_t radio_count() const = 0;
  /// The advertised facts of radio @p radio.
  [[nodiscard]] virtual const hal::RadioInfo &info(uint8_t radio) const = 0;
  /// The params of radio @p radio.
  [[nodiscard]] virtual const RadioConfig &config(uint8_t radio) const = 0;
  /// The state of radio @p radio.
  [[nodiscard]] virtual RadioState state(uint8_t radio) const = 0;
  /// True while a command of radio @p radio waits for a frame or a transmission to end (spec §2.2: a retune or
  /// an `rx_scan` behind a frame, and a command that arrived during a transmission).
  [[nodiscard]] virtual bool command_waiting(uint8_t radio) const = 0;
  /// True while a `get_rssi` of any radio has not been answered: its reading has not arrived yet. The
  /// dispatcher takes no command meanwhile, so replies leave in the order of their commands.
  [[nodiscard]] virtual bool reading_pending() const = 0;
  /// The `event_mask` in force (`bridle::event_mask` bits).
  [[nodiscard]] virtual uint8_t event_mask() const = 0;

  // === Params ===

  /// Sets `phy_profile` (which resets the profile's params) on @p radio.
  virtual void set_profile(uint8_t radio, bridle::PhyProfile profile) = 0;
  /// Sets `sfd` on @p radio.
  virtual void set_sfd(uint8_t radio, uint8_t sfd) = 0;
  /// Sets `rx_min_psdu` on @p radio (802.15.4; the dispatcher has checked the range).
  virtual void set_rx_min_psdu(uint8_t radio, uint8_t min_psdu) = 0;
  /// Checks the `gfsk_raw` params @p wanted for @p radio without changing anything: the dispatcher has
  /// checked every range of spec §4, and this asks the radio's port whether the chip can do the values.
  /// @param[out] applied @p wanted with the port's `rx_bw_hz`.
  /// @return false when the port cannot (the dispatcher answers `out_of_range`).
  [[nodiscard]] virtual bool check_gfsk(uint8_t radio, const GfskParams &wanted, GfskParams &applied) const = 0;
  /// Sets the `gfsk_raw` params of @p radio to @p applied, which check_gfsk() produced. Cannot fail.
  virtual void set_gfsk(uint8_t radio, const GfskParams &applied) = 0;
  /// Sets `tx_power_dbm` on @p radio, clamped by the radio. @return the applied value.
  virtual int8_t set_tx_power(uint8_t radio, int8_t requested_dbm) = 0;
  /// Sets the development-build param `test_fcs_xor` on @p radio (see hal::RadioHal::set_test_fcs_xor()).
  virtual void set_test_fcs_xor(uint8_t radio, uint16_t mask) = 0;
  /// Sets the device-scope `event_mask` (only the defined bits).
  virtual void set_event_mask(uint8_t mask) = 0;
  /// Takes the protocol state back to what a boot leaves (spec §2.1, host link takeover and release): a
  /// transmission in progress stops without a `tx_done`, every radio is idle and unconfigured, and
  /// `event_mask` is back at its boot value. The event queue and the counters are not this call's.
  virtual void reset_protocol_state() = 0;

  // === Commands ===

  /// `rx_on` (spec §3.1): receive on @p freq_hz. A different frequency than the radio's is a retune,
  /// now with @p force and otherwise once no frame is arriving and no transmission is under way; a
  /// newer `rx_on` replaces a waiting retune and one to the current frequency cancels it. It ends a scan.
  virtual void rx_on(uint8_t radio, uint32_t freq_hz, bool force) = 0;
  /// `idle`: stop receiving, scanning and any waiting retune.
  virtual void idle(uint8_t radio) = 0;
  /// `tx`: send. The radio is not transmitting (`radio_busy` was checked). The reply is a later
  /// `tx_done` or `error(channel_busy)`.
  virtual void tx(uint8_t radio, uint8_t cmd_seq, const codec::Tx &command) = 0;
  /// `rx_scan`: receive while cycling through the list.
  virtual void rx_scan(uint8_t radio, const codec::RxScan &command) = 0;
  /// `get_rssi` (spec §3.1): the radio is receiving, no command waits and no reading is pending. Asks the radio for
  /// a fresh reading; the `rssi` reply for @p cmd_seq is queued when it arrives, or an `error(radio_fault)` when the
  /// radio cannot take one.
  virtual void request_rssi(uint8_t radio, uint8_t cmd_seq) = 0;
};

}  // namespace kite::core
