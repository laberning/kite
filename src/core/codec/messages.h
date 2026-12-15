#pragma once

/// @file messages.h
/// @brief The body of every Bridle message (spec §3, layouts in `bridle.ksy`), decoded into a
/// plain struct and encoded back.
///
/// The codec checks layout only: field sizes, lengths and that a body is consumed exactly. Ranges
/// and meaning (a valid radio index, a strobe count of 1..1024) are the dispatcher's. Codes are
/// kept as raw integers, so a value this build does not name still round-trips; compare them with
/// the enums of the generated `bridle_protocol.h`. Variable parts (payloads, templates, TLV lists,
/// frequency lists, counters, text) are views into the decoded body, which must outlive the struct.
/// @ingroup kite_codec

#include "bridle_protocol.h"
#include "core/codec/byte_io.h"

#include <cstddef>
#include <cstdint>

namespace kite::codec {

/// Short alias for the generated spec enums, so field comments and code read `msg::tx_flags`.
namespace msg = ::bridle;

// === TLV lists (set_params, params_ack, ready) ===

/// @brief One TLV: `id u8 · len u8 · value`, as a view into the list it came from.
struct Tlv {
  uint8_t id{0};                  ///< `msg::ParamId` or `msg::InfoId`, depending on the list.
  uint8_t len{0};                 ///< Bytes at @ref value.
  const uint8_t *value{nullptr};  ///< The value bytes; their layout depends on @ref id.
};

/// @brief A list of TLVs that fills the rest of a body, as a view. Walk it with next():
/// @code
/// size_t offset = 0;
/// Tlv tlv;
/// while (list.next(offset, tlv)) { ... }
/// @endcode
struct TlvList {
  const uint8_t *data{nullptr};  ///< First byte of the first TLV.
  size_t len{0};                 ///< Bytes in the whole list.

  /// The TLV at @p offset, advancing @p offset past it. @return false at the end of the list.
  bool next(size_t &offset, Tlv &out) const;
  /// True when the TLVs fill the list exactly, none running past its end.
  [[nodiscard]] bool valid() const;
};

/// Appends one TLV to @p w. The caller keeps the body within MAX_BODY; a TLV that does not fit
/// fails @p w (ByteWriter::ok()).
void put_tlv(ByteWriter &w, uint8_t id, const uint8_t *value, uint8_t len);

/// @brief The value of info TLV `radio` (spec §4): what one radio can do. `ready` carries one per
/// radio, and the host sizes every later command against it.
struct RadioDescriptor {
  uint8_t radio{0};                ///< The index every command for this radio names.
  uint16_t chip{0};                ///< `msg::Chip` of the radio's own chip.
  uint16_t profiles{0};            ///< Bit n set = profile value n (`msg::phy_profiles`).
  uint32_t band_min_hz{0};         ///< Lowest frequency `rx_on` / `tx` accept.
  uint32_t band_max_hz{0};         ///< Highest frequency `rx_on` / `tx` accept.
  int8_t tx_power_min_dbm{0};      ///< `tx_power_dbm` is clamped to this range.
  int8_t tx_power_max_dbm{0};      ///< `tx_power_dbm` is clamped to this range.
  uint8_t max_payload_bytes{0};    ///< Longest `tx` payload, at most 186 (spec §4).
  uint16_t max_preamble_bytes{0};  ///< Longest `tx.preamble_bytes` on a per-packet-preamble profile; 0 without.
  uint16_t strobe_jitter_us{0};    ///< Worst-case strobe slot error; 0 without radio cap `strobe`.
  uint32_t caps{0};                ///< `msg::radio_caps` bits.
  uint16_t strobe_min_gap_us{
      0};  ///< Least gap between two strobe frames the radio keeps on time; 0 = only the ramp-up.
};
/// Decodes a `radio` info value; false unless it is exactly the descriptor (`msg::RADIO_DESCRIPTOR_BYTES`).
bool decode(const uint8_t *value, size_t len, RadioDescriptor &out);
/// Encodes a `radio` info value; false if it does not fit @p w.
bool encode(const RadioDescriptor &in, ByteWriter &w);

// === Host -> co-processor ===

/// @brief `hello`, `soft_reset`: no body.
struct EmptyBody {};

/// @brief `idle`, `get_rssi`: a radio index and nothing else.
struct RadioOnly {
  uint8_t radio{0};  ///< Index from the radio's descriptor.
};

/// @brief `set_params`: settings for one radio, or for the whole device (spec §4). Answered by
/// `params_ack` with the values as applied.
struct SetParams {
  uint8_t radio{0};  ///< A radio index, or 0xFF for device-scope params.
  TlvList params;    ///< Ids from `msg::ParamId`.
};

/// @brief `rx_on`: receive on a frequency; one that differs from the radio's current state is a
/// retune. Answered by `ack` as soon as the command has passed its checks, before a deferred retune
/// takes effect (spec §3.1).
struct RxOn {
  uint8_t radio{0};     ///< Index from the radio's descriptor.
  uint32_t freq_hz{0};  ///< Within the descriptor's band.
  uint8_t flags{0};     ///< `msg::rx_on_flags` bits.
  /// Retune at once, even mid-frame; otherwise a frame that is arriving finishes first (spec §3.1).
  [[nodiscard]] bool force() const { return (flags & msg::rx_on_flags::FORCE) != 0; }
};

/// @brief The strobe of a `tx` (spec §5): `count` copies of a short template frame before the main
/// frame, each stamped with a countdown so a receiver that wakes mid-train knows when the main
/// frame comes. It is the 802.15.4 counterpart of 868 MHz io's long wake-up preamble.
///
/// Frame k (0 <= k < count) starts at `T_main - main_gap_ns - (count - 1 - k) * period_ns`. Times
/// are in ns because a period that is no whole number of µs would drift on a µs grid over a long train.
struct Strobe {
  uint16_t count{0};          ///< Strobe frames, 1..1024.
  uint32_t period_ns{0};      ///< Start-to-start spacing of the strobe frames.
  uint32_t main_gap_ns{0};    ///< From the last strobe frame's start to the main frame's start.
  uint8_t counter_offset{0};  ///< Byte offset of the counter inside the template.
  uint8_t counter_width{0};   ///< Counter width in bytes, written big-endian.
  /// Counter tick: the counter is `floor((T_main - actual_start_k) / counter_unit_ns) + counter_adjust`,
  /// taken from the actual start time so a late slot shows as a skipped value.
  uint32_t counter_unit_ns{0};
  int16_t counter_adjust{0};      ///< Added to the counter (io 2.4 GHz uses -1, so the last frame counts 0).
  const uint8_t *frame{nullptr};  ///< The template, 1..32 bytes; each strobe frame is it with its counter.
  uint8_t frame_len{0};           ///< Bytes at @ref frame.
};

/// @brief `tx`: send one payload on one radio and frequency (spec §5). Answered by `tx_done`, or
/// by `error(channel_busy)` when the clear-channel check failed and nothing was sent.
struct Tx {
  uint8_t radio{0};     ///< Index from the radio's descriptor.
  uint32_t freq_hz{0};  ///< Becomes the radio's current frequency, also for a later `rx_on`.
  uint8_t flags{0};     ///< `msg::tx_flags` bits; they also say which optional fields are present.
  /// Main-frame preamble length; 0 = the profile's standard preamble (`msg::profile_*::STANDARD_PREAMBLE_BYTES`).
  /// 868 MHz io wakes a sleeping receiver with 1024 B.
  uint16_t preamble_bytes{0};
  uint32_t t_main_start_us{0};      ///< Present with `tx_flags::AT_TIME`: main-frame start on the `t_us` clock.
  int8_t cca_threshold_dbm{0};      ///< Present with `tx_flags::CCA`: at or above this level, send nothing.
  Strobe strobe;                    ///< Present with `tx_flags::HAS_STROBE`.
  const uint8_t *payload{nullptr};  ///< The main frame's payload (per profile, spec §4).
  uint8_t payload_len{0};           ///< At most the descriptor's `max_payload_bytes`.

  /// Return to RX on `freq_hz` after the main frame, without waiting for the host.
  [[nodiscard]] bool then_rx() const { return (flags & msg::tx_flags::THEN_RX) != 0; }
  /// A strobe precedes the main frame; @ref strobe is valid.
  [[nodiscard]] bool has_strobe() const { return (flags & msg::tx_flags::HAS_STROBE) != 0; }
  /// The main frame starts at @ref t_main_start_us rather than as soon as possible.
  [[nodiscard]] bool at_time() const { return (flags & msg::tx_flags::AT_TIME) != 0; }
  /// Measure the channel right before the first frame; @ref cca_threshold_dbm is valid.
  [[nodiscard]] bool cca() const { return (flags & msg::tx_flags::CCA) != 0; }
};

/// @brief `rx_scan`: receive while cycling through a frequency list (spec §3.1). It lets the
/// co-processor catch an 8-frame, 8 ms io wake-up train on one of three channels, a hop rate a
/// host behind a UART cannot keep.
struct RxScan {
  uint8_t radio{0};               ///< Index from the radio's descriptor.
  uint16_t dwell_us{0};           ///< Time per frequency, at least 200; a frame in progress is never cut off.
  uint16_t hold_us{0};            ///< After a frame ends, stay on its frequency this long (restarted per frame).
  uint8_t num_freqs{0};           ///< 1..16.
  const uint8_t *freqs{nullptr};  ///< num_freqs little-endian u32 values; read them with freq().
  /// Frequency @p i in Hz; the caller keeps @p i below @ref num_freqs.
  [[nodiscard]] uint32_t freq(uint8_t i) const;
};

/// @brief `get_stats`: read the device-scope counters, answered by `stats`.
struct GetStats {
  uint8_t flags{0};  ///< `msg::get_stats` bits.
  /// Zero the counters after reading them, so the next read covers a fresh interval.
  [[nodiscard]] bool reset_after_read() const { return (flags & msg::get_stats::RESET_AFTER_READ) != 0; }
};

/// @brief `enter_bootloader`: decodes only with its fixed magic, so a corrupted command cannot reboot.
struct EnterBootloader {};

/// @brief `enter_loader`: decodes only with its fixed magic, so a corrupted command cannot reboot (spec §3.3).
struct EnterLoader {};

/// @brief `fw_begin`: the header of the firmware image about to be sent (spec §3.3, `image_header` in `bridle.ksy`).
/// Decodes only with the magic `BRIM` and exactly `msg::IMAGE_HEADER_BYTES`; the values (header version, length,
/// board) are the loader's to judge.
struct FwBegin {
  /// Bytes of @ref sha256.
  static constexpr size_t SHA256_BYTES = 32;
  /// Bytes of @ref board and of @ref fw_version: ASCII padded with 0, a name of 32 bytes has no ending 0.
  static constexpr size_t FIELD_BYTES = 32;
  /// Bytes of the reserved field where a signature could go (Bridle ADR 0019): sent as 0, ignored.
  static constexpr size_t SIGNATURE_BYTES = 64;

  uint8_t header_version{0};           ///< The version of the header layout; 1.
  uint8_t app_proto_major{0};          ///< The `proto_major` the application in the image reports.
  uint8_t app_proto_minor{0};          ///< The `proto_minor` the application in the image reports.
  uint32_t body_bytes{0};              ///< Length of the application that follows the header.
  const uint8_t *sha256{nullptr};      ///< SHA-256 of the application, SHA256_BYTES bytes.
  const uint8_t *board{nullptr};       ///< The board the image is for, FIELD_BYTES bytes, padded with 0.
  const uint8_t *fw_version{nullptr};  ///< The image's firmware version, FIELD_BYTES bytes, padded with 0.
  /// The reserved signature field, SIGNATURE_BYTES bytes, or nullptr to encode it as 0. Kept, not judged, so the
  /// codec writes back what it read; the loader ignores it.
  const uint8_t *signature{nullptr};
};

/// @brief `fw_data`: one chunk of the application at an offset (spec §3.3).
struct FwData {
  uint32_t offset{0};            ///< Where the chunk starts in the application.
  const uint8_t *data{nullptr};  ///< The chunk.
  size_t data_len{0};            ///< Bytes at @ref data; the layout allows 0, the loader 1 to `FW_DATA_MAX_BYTES`.
};

// === Co-processor -> host ===

// Every reply's first field is `cmd_seq`: the `seq` of the command it answers (0 for the boot `ready` and for
// `error(radio_fault)`, which answer none). An event has no `cmd_seq` (spec §2.2).

/// @brief `ack`: the reply to a command that has nothing to report (`rx_on`, `rx_scan`, `idle`,
/// `soft_reset`, `enter_bootloader`).
struct Ack {
  uint8_t cmd_seq{0};  ///< The command answered.
};

/// @brief `ready`: who the co-processor is and what it has. Sent unsolicited after every boot and
/// in reply to `hello`.
///
/// A loader's `ready` (spec §3.3) has `proto_major` `msg::LOADER_PROTO_MAJOR` and no `mcu` and no `caps`: both stay 0
/// here, and the body holds the info TLVs right after `proto_minor`.
struct Ready {
  uint8_t cmd_seq{0};      ///< The command answered, 0 when unsolicited.
  uint8_t proto_major{0};  ///< Bridle version the firmware speaks; `msg::LOADER_PROTO_MAJOR` for a loader.
  uint8_t proto_minor{0};  ///< Bridle version the firmware speaks; a loader's revision of the loader protocol.
  uint16_t mcu{0};         ///< `msg::Chip` of the MCU that runs the firmware; absent (0) in a loader's `ready`.
  uint32_t caps{0};        ///< `msg::device_caps` bits; absent (0) in a loader's `ready`.
  TlvList info;            ///< Ids from `msg::InfoId`; `RADIO` values decode as RadioDescriptor.
  /// True for the `ready` of a loader.
  [[nodiscard]] bool from_loader() const { return proto_major == msg::LOADER_PROTO_MAJOR; }
};

/// @brief `params_ack`: the settings of a `set_params` as applied, e.g. a clamped TX power or a
/// rounded RX bandwidth.
struct ParamsAck {
  uint8_t cmd_seq{0};  ///< The `set_params` answered.
  uint8_t radio{0};    ///< As in the command, 0xFF for device-scope params.
  TlvList applied;     ///< Ids from `msg::ParamId`, with the applied values.
};

/// @brief `rx_start` and `rx_abort` share a layout; `code` is the stage or the abort reason.
struct FrameEvent {
  uint8_t radio{0};     ///< The radio it happened on.
  uint32_t t_us{0};     ///< Co-processor time (free-running 1 MHz, wraps after ~71.6 min).
  uint32_t freq_hz{0};  ///< The frequency it happened on, so a host that hops can attribute it.
  uint8_t code{0};      ///< `msg::RxStage` for rx_start, `msg::RxAbortReason` for rx_abort.
};

/// @brief `rx_frame`: one received frame.
struct RxFrame {
  uint8_t radio{0};       ///< The radio that received it.
  uint32_t t_sync_us{0};  ///< End of the frame's sync word or SFD, co-processor time (1 MHz, wraps ~71.6 min).
  uint32_t freq_hz{0};    ///< The frequency it arrived on.
  int8_t rssi_dbm{0};     ///< Received signal strength.
  uint8_t lqi{0};         ///< Link quality indicator, as the radio reports it.
  uint8_t fcs{0};         ///< `msg::FcsState`: `ok`/`bad` on 802.15.4, `not_checked` on gfsk_raw.
  const uint8_t *payload{nullptr};  ///< Per profile (spec §4): the PSDU with its FCS, or `rx_capture_bytes` raw bytes.
  uint8_t payload_len{0};           ///< Bytes at @ref payload.
};

/// @brief `tx_done`: a `tx` finished, with the timing the host needs to place its reply window.
struct TxDone {
  uint8_t cmd_seq{0};           ///< The `tx` answered.
  uint8_t radio{0};             ///< The radio that sent.
  uint32_t t_main_start_us{0};  ///< When the main frame started, on the `t_us` clock.
  uint32_t t_main_end_us{0};    ///< When the main frame ended, on the `t_us` clock.
  uint16_t strobe_sent{0};      ///< Strobe frames sent.
  uint16_t strobe_late{0};      ///< Strobe slots skipped for starting more than half a period late.
};

/// @brief `rssi`: reply to `get_rssi`.
struct Rssi {
  uint8_t cmd_seq{0};  ///< The `get_rssi` answered.
  uint8_t radio{0};    ///< The radio measured.
  int8_t rssi_dbm{0};  ///< Instantaneous level.
};

/// @brief `stats`: an append-only list of u32 counters (spec §3.2), as many as the body holds, so
/// a host reads what it knows and a newer firmware may send more.
struct Stats {
  uint8_t cmd_seq{0};                ///< The `get_stats` answered.
  uint8_t num_counters{0};           ///< Counters in the body.
  const uint8_t *counters{nullptr};  ///< num_counters little-endian u32 values; read them with counter().
  /// Counter @p i, in the order of the `.ksy` `stats` type; the caller keeps @p i below @ref num_counters.
  [[nodiscard]] uint32_t counter(uint8_t i) const;
};

/// @brief `error`: a command that could not be carried out. Only the first failing check is
/// reported (spec §2.2 gives the order).
struct Error {
  uint8_t cmd_seq{0};  ///< The command answered.
  uint8_t code{0};     ///< `msg::ErrorCode`.
  uint16_t detail{0};  ///< Per code (spec §3.2), e.g. the TLV id or the measured level.
  /// Present with `msg::ErrorCode::OUT_OF_ORDER` only: the offset in the application at which the loader expects
  /// the next `fw_data`. Other codes carry 0 here and do not send it.
  uint32_t expected_offset{0};
};

/// @brief `log`: debug text. Diagnostic only; the host never acts on its content.
struct Log {
  uint8_t level{0};              ///< `msg::LogLevel`.
  const uint8_t *text{nullptr};  ///< ASCII, not terminated.
  uint8_t text_len{0};           ///< Bytes at @ref text.
};

/// @brief `rx_overflow`: reception events dropped because the host did not drain the event queue.
struct RxOverflow {
  uint16_t dropped{0};  ///< Reception events (`rx_start`, `rx_frame`, `rx_abort`) dropped, not reported before.
};

// === Decode and encode, one pair per body type ===
// decode() fills @p out from a body and returns false unless the body matches the layout exactly
// (no byte short, none left), so trailing garbage is `malformed`, not silently ignored (spec §2.2,
// 0.y). Views in @p out point into @p body.
// encode() appends the body to @p w and returns false if it does not fit.

bool decode(const uint8_t *body, size_t len, EmptyBody &out);
bool encode(const EmptyBody &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, RadioOnly &out);
bool encode(const RadioOnly &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, SetParams &out);
bool encode(const SetParams &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, RxOn &out);
bool encode(const RxOn &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, Tx &out);
bool encode(const Tx &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, RxScan &out);
bool encode(const RxScan &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, GetStats &out);
bool encode(const GetStats &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, EnterBootloader &out);
bool encode(const EnterBootloader &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, EnterLoader &out);
bool encode(const EnterLoader &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, FwBegin &out);
bool encode(const FwBegin &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, FwData &out);
bool encode(const FwData &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, Ready &out);
bool encode(const Ready &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, Ack &out);
bool encode(const Ack &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, ParamsAck &out);
bool encode(const ParamsAck &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, FrameEvent &out);
bool encode(const FrameEvent &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, RxFrame &out);
bool encode(const RxFrame &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, TxDone &out);
bool encode(const TxDone &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, Rssi &out);
bool encode(const Rssi &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, Stats &out);
bool encode(const Stats &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, Error &out);
bool encode(const Error &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, Log &out);
bool encode(const Log &in, ByteWriter &w);
bool decode(const uint8_t *body, size_t len, RxOverflow &out);
bool encode(const RxOverflow &in, ByteWriter &w);

/// Decodes @p body as the body type of @p msg_type and calls @p visit with the struct. @return false
/// for a message type the spec does not define or a body that does not match its layout. This is
/// the one table from message type to body type; the dispatcher and the tests both go through it.
template<class F> bool visit_body(uint8_t msg_type, const uint8_t *body, size_t len, F &&visit) {
  auto with = [&](auto body_struct) {
    if (!decode(body, len, body_struct))
      return false;
    visit(body_struct);
    return true;
  };
  switch (static_cast<msg::MsgType>(msg_type)) {
    case msg::MsgType::HELLO:
    case msg::MsgType::SOFT_RESET:
    case msg::MsgType::FW_END:
    case msg::MsgType::LOADER_EXIT:
      return with(EmptyBody{});
    case msg::MsgType::IDLE:
    case msg::MsgType::GET_RSSI:
      return with(RadioOnly{});
    case msg::MsgType::SET_PARAMS:
      return with(SetParams{});
    case msg::MsgType::RX_ON:
      return with(RxOn{});
    case msg::MsgType::TX:
      return with(Tx{});
    case msg::MsgType::RX_SCAN:
      return with(RxScan{});
    case msg::MsgType::GET_STATS:
      return with(GetStats{});
    case msg::MsgType::ENTER_BOOTLOADER:
      return with(EnterBootloader{});
    case msg::MsgType::ENTER_LOADER:
      return with(EnterLoader{});
    case msg::MsgType::FW_BEGIN:
      return with(FwBegin{});
    case msg::MsgType::FW_DATA:
      return with(FwData{});
    case msg::MsgType::READY:
      return with(Ready{});
    case msg::MsgType::PARAMS_ACK:
      return with(ParamsAck{});
    case msg::MsgType::ACK:
      return with(Ack{});
    case msg::MsgType::RX_START:
    case msg::MsgType::RX_ABORT:
      return with(FrameEvent{});
    case msg::MsgType::RX_FRAME:
      return with(RxFrame{});
    case msg::MsgType::TX_DONE:
      return with(TxDone{});
    case msg::MsgType::RSSI:
      return with(Rssi{});
    case msg::MsgType::STATS:
      return with(Stats{});
    case msg::MsgType::ERROR:
      return with(Error{});
    case msg::MsgType::LOG:
      return with(Log{});
    case msg::MsgType::RX_OVERFLOW:
      return with(RxOverflow{});
  }
  return false;  // a msg_type the spec does not define
}

}  // namespace kite::codec
