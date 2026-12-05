/// @file dispatcher.cpp
/// @brief Command validation and the device commands (see the header).
/// @ingroup kite_core

#include "core/dispatcher.h"

#include "core/critical_section.h"

#include "core/profile_802154.h"
#include "core/profile_gfsk.h"
#include "core/scan.h"
#include "core/strobe.h"
#include "core/time.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace kite::core {

namespace {

using bridle::ErrorCode;
using bridle::MsgType;
using codec::ByteWriter;

// === Limits of spec §3.1 and §5 ===
constexpr int32_t AT_TIME_MIN_US = 1000;     ///< Earliest `at_time`, after the command arrives.
constexpr int32_t AT_TIME_MAX_US = 1100000;  ///< Latest `at_time`, after the command arrives.

/// The device-scope radio index of `set_params`.
constexpr uint8_t DEVICE_SCOPE = 0xFF;
/// The bits of `event_mask` the spec defines; the reserved ones are dropped.
constexpr uint8_t EVENT_MASK_BITS = bridle::event_mask::RX_START | bridle::event_mask::RX_FCS_BAD |
                                    bridle::event_mask::RX_ABORT | bridle::event_mask::LOG;
/// Longest ASCII info value copied into `ready`.
constexpr size_t INFO_TEXT_MAX = bridle::INFO_FW_VERSION_MAX_BYTES;
static_assert(bridle::INFO_FW_VERSION_MAX_BYTES == bridle::INFO_BOARD_MAX_BYTES, "one bound serves both strings");
/// Bits in a byte, for assembling the little-endian mask of DEV_PARAM_TEST_FCS_XOR.
constexpr unsigned BITS_PER_BYTE = 8;
/// Bytes of the value of DEV_PARAM_TEST_FCS_XOR: the 16-bit mask.
constexpr uint8_t TEST_FCS_XOR_LEN = 2;

/// The bit position of the lowest set bit of @p mask, for naming a capability in `unsupported`.
uint16_t lowest_bit(uint32_t mask) {
  uint16_t bit = 0;
  while ((mask & 1U) == 0) {
    mask >>= 1U;
    bit++;
  }
  return bit;
}

/// True when `preamble_detect_bits` of @p modem is fewer than the sync word has (spec §4); true
/// while the sync word is not set.
bool detect_bits_fit(const hal::GfskConfig &modem) {
  return modem.sync_len == 0 || modem.preamble_detect_bits < modem.sync_len * gfsk::BITS_PER_BYTE;
}

/// The value of a one-byte TLV, or false when the TLV has another length.
bool byte_value(const codec::Tlv &tlv, uint8_t &out) {
  if (tlv.len != 1)
    return false;
  out = tlv.value[0];
  return true;
}

/// Reads the one-byte 802.15.4 param @p tlv into @p value: `unsupported` on another profile (spec §4), `out_of_range`
/// for another length or a value above @p max. @return false with the error in @p code.
bool ieee802154_byte_param(bridle::PhyProfile profile, const codec::Tlv &tlv, uint32_t max, uint8_t &value,
                           ErrorCode &code) {
  if (profile != bridle::PhyProfile::IEEE802154_OQPSK_250K) {
    code = ErrorCode::UNSUPPORTED;
    return false;
  }
  if (!byte_value(tlv, value) || value > max) {
    code = ErrorCode::OUT_OF_RANGE;
    return false;
  }
  return true;
}

/// Judges one device-scope TLV (`event_mask`) and records its masked value in @p mask. @return false with the
/// error in @p code.
bool stage_device_param(const codec::Tlv &tlv, bool &touched, uint8_t &mask, ErrorCode &code) {
  if (tlv.id != static_cast<uint8_t>(bridle::ParamId::EVENT_MASK)) {
    code = ErrorCode::UNSUPPORTED;  // every other param is radio-scoped
    return false;
  }
  uint8_t value = 0;
  if (!byte_value(tlv, value)) {
    code = ErrorCode::OUT_OF_RANGE;
    return false;
  }
  touched = true;
  mask = value & EVENT_MASK_BITS;
  return true;
}

}  // namespace

// === Replies ===

void Dispatcher::error_(uint8_t cmd_seq, ErrorCode code, uint16_t detail) {
  const CriticalSection section(platform_);  // the queue is shared with the radio interrupts
  queue_.reply(MsgType::ERROR, codec::Error{cmd_seq, static_cast<uint8_t>(code), detail});
}

// === Entry ===

void Dispatcher::handle_command(const codec::Message &message, bool loader_served) {
  loader_served_ = loader_served;
  // One section per command, except `set_params`, which validates outside any section and then applies in
  // one (see run_()): the checks of a gfsk_raw setup took about 22 µs per TLV, so a section around them
  // held the interrupts 231 µs against the budget of 100, where the apply alone is setter calls.
  if (message.msg_type == static_cast<uint8_t>(MsgType::SET_PARAMS)) {
    handle_unlocked_(message);
    return;
  }
  const CriticalSection section(platform_);
  handle_unlocked_(message);
}

void Dispatcher::reset_protocol_state(bool takeover) {
  const CriticalSection section(platform_);
  if (reboot_ != Reboot::NONE)
    return;
  radios_.reset_protocol_state();
  queue_.clear();
  took_over_ = took_over_ || takeover;
}

void Dispatcher::handle_unlocked_(const codec::Message &message) {
  if (reboot_ != Reboot::NONE)
    return;  // the ack of the reboot is queued; nothing after it is taken
  if (!bridle::is_known_command(message.msg_type)) {
    error_(message.seq, ErrorCode::UNKNOWN_TYPE, 0);
    return;
  }
  const bool decoded = codec::visit_body(message.msg_type, message.body, message.body_len,
                                         [&](const auto &body) { run_(message.msg_type, message.seq, body); });
  if (!decoded)
    error_(message.seq, ErrorCode::MALFORMED, 0);
}

bool Dispatcher::check_radio_(uint8_t seq, uint8_t radio, uint32_t needed_caps) {
  if (radio >= radios_.radio_count()) {
    error_(seq, ErrorCode::NO_SUCH_RADIO, radio);
    return false;
  }
  const uint32_t missing = needed_caps & ~radios_.info(radio).caps;
  if (missing != 0) {
    error_(seq, ErrorCode::UNSUPPORTED, lowest_bit(missing));
    return false;
  }
  return true;
}

bridle::PhyProfile Dispatcher::effective_profile_(uint8_t radio) const {
  const RadioConfig &config = radios_.config(radio);
  if (config.profile_set)
    return config.profile;
  return (radios_.info(radio).profiles & bridle::phy_profiles::IEEE802154_OQPSK_250K) != 0
             ? bridle::PhyProfile::IEEE802154_OQPSK_250K
             : bridle::PhyProfile::GFSK_RAW;
}

bool Dispatcher::frequency_ok_(uint8_t radio, uint32_t hz) const {
  const hal::RadioInfo &info = radios_.info(radio);
  if (hz < info.band_min_hz || hz > info.band_max_hz)
    return false;
  // An 802.15.4 radio accepts channel centres only (spec §1).
  return effective_profile_(radio) != bridle::PhyProfile::IEEE802154_OQPSK_250K || ieee802154::is_channel_centre(hz);
}

// === Commands without a radio ===

void Dispatcher::ack_(uint8_t seq) { queue_.reply(MsgType::ACK, codec::Ack{seq}); }

void Dispatcher::run_(uint8_t type, uint8_t seq, const codec::EmptyBody & /*body*/) {
  switch (static_cast<MsgType>(type)) {
    case MsgType::HELLO: {
      uint8_t body[MAX_EVENT_BODY];
      const size_t len = build_ready(seq, loader_served_, body, sizeof(body));
      if (len != 0)
        queue_.push_reply(static_cast<uint8_t>(MsgType::READY), body, len);
      break;
    }
    case MsgType::SOFT_RESET:
      ack_(seq);  // answered before the reboot; service_reboot() reboots once the ack is out
      request_reboot_(Reboot::SOFT);
      break;
    default:
      break;
  }
}

void Dispatcher::run_(uint8_t /*type*/, uint8_t seq, const codec::EnterBootloader & /*body*/) {
  if ((info_.caps & bridle::device_caps::BOOTLOADER) == 0) {
    error_(seq, ErrorCode::UNSUPPORTED, lowest_bit(bridle::device_caps::BOOTLOADER));
    return;
  }
  ack_(seq);
  request_reboot_(Reboot::BOOTLOADER);
}

void Dispatcher::run_(uint8_t /*type*/, uint8_t seq, const codec::EnterLoader & /*body*/) {
  if ((info_.caps & bridle::device_caps::LOADER_ENTRY) == 0) {
    error_(seq, ErrorCode::UNSUPPORTED, lowest_bit(bridle::device_caps::LOADER_ENTRY));
    return;
  }
  if (!loader_served_) {
    // The loader does not serve the link the command came on: the host would lose the board until a reset (spec §3.3).
    error_(seq, ErrorCode::UNSUPPORTED, lowest_bit(bridle::device_caps::LOADER_ENTRY));
    return;
  }
  ack_(seq);
  request_reboot_(Reboot::LOADER);
}

void Dispatcher::request_reboot_(Reboot kind) {
  reboot_ = kind;
  reboot_requested_ms_ = platform_.uptime_ms();
}

void Dispatcher::service_reboot(bool output_drained, uint32_t link_withhold_ms) {
  if (reboot_ == Reboot::NONE)
    return;
  // The ack must reach the host first; a link that stops accepting bytes cannot hold the reboot back
  // for longer than the bound, which allows for the time a healthy link itself withholds them.
  if (!output_drained && platform_.uptime_ms() - reboot_requested_ms_ < reboot_drain_bound_ms(link_withhold_ms))
    return;
  const Reboot kind = reboot_;
  reboot_ = Reboot::NONE;
  switch (kind) {
    case Reboot::SOFT:
      platform_.soft_reset();
      break;
    case Reboot::BOOTLOADER:
      platform_.enter_bootloader();
      break;
    case Reboot::LOADER:
      platform_.enter_loader();
      break;
    case Reboot::NONE:
      break;
  }
}

void Dispatcher::run_(uint8_t /*type*/, uint8_t seq, const codec::GetStats &body) {
  uint8_t counters[Stats::WIRE_BYTES];
  stats_.encode(platform_.uptime_ms(), counters);
  uint8_t out[1 + Stats::WIRE_BYTES];
  out[0] = seq;
  std::memcpy(out + 1, counters, sizeof(counters));
  queue_.push_reply(static_cast<uint8_t>(MsgType::STATS), out, sizeof(out));
  if (body.reset_after_read())
    stats_.reset();
}

// === ready ===

size_t Dispatcher::build_ready(uint8_t cmd_seq, bool loader_served, uint8_t *out, size_t capacity) {
  ByteWriter w(out, capacity);
  w.u8(cmd_seq);
  w.u8(bridle::PROTO_MAJOR);
  w.u8(bridle::PROTO_MINOR);
  w.u16(static_cast<uint16_t>(info_.chip));
  w.u32(info_.caps);

  auto put_text = [&w](bridle::InfoId id, const char *text) {
    size_t n = std::strlen(text);
    n = n < INFO_TEXT_MAX ? n : INFO_TEXT_MAX;
    uint8_t bytes[INFO_TEXT_MAX];
    for (size_t i = 0; i < n; i++)
      bytes[i] = static_cast<uint8_t>(text[i]);
    codec::put_tlv(w, static_cast<uint8_t>(id), bytes, static_cast<uint8_t>(n));
  };
  put_text(bridle::InfoId::FW_VERSION, info_.fw_version);
  if (info_.board[0] != '\0')
    put_text(bridle::InfoId::BOARD, info_.board);

  for (uint8_t i = 0; i < radios_.radio_count(); i++) {
    const hal::RadioInfo &radio = radios_.info(i);
    codec::RadioDescriptor descriptor;
    descriptor.radio = i;
    descriptor.chip = static_cast<uint16_t>(radio.chip);
    descriptor.profiles = radio.profiles;
    descriptor.band_min_hz = radio.band_min_hz;
    descriptor.band_max_hz = radio.band_max_hz;
    descriptor.tx_power_min_dbm = radio.tx_power_min_dbm;
    descriptor.tx_power_max_dbm = radio.tx_power_max_dbm;
    descriptor.max_payload_bytes = radio.max_payload_bytes;
    descriptor.max_preamble_bytes = radio.max_preamble_bytes;
    descriptor.strobe_jitter_us = radio.strobe_jitter_us;
    descriptor.strobe_min_gap_us = radio.strobe_min_gap_us;
    descriptor.caps = radio.caps;
    uint8_t value[MAX_EVENT_BODY];
    ByteWriter vw(value, sizeof(value));
    codec::encode(descriptor, vw);
    codec::put_tlv(w, static_cast<uint8_t>(bridle::InfoId::RADIO), value, static_cast<uint8_t>(vw.size()));
  }
  const auto depth = static_cast<uint8_t>(EVENT_CAPACITY);
  codec::put_tlv(w, static_cast<uint8_t>(bridle::InfoId::EVENT_QUEUE_DEPTH), &depth, 1);
  const auto cause = static_cast<uint8_t>(took_over_ ? bridle::ResetCause::LINK_TAKEOVER : platform_.reset_cause());
  codec::put_tlv(w, static_cast<uint8_t>(bridle::InfoId::RESET_CAUSE), &cause, 1);
  if ((info_.caps & bridle::device_caps::LOADER_ENTRY) != 0) {
    const auto link = static_cast<uint8_t>(loader_served ? 1 : 0);
    codec::put_tlv(w, static_cast<uint8_t>(bridle::InfoId::LOADER_LINK), &link, 1);
  }
  return w.ok() ? w.size() : 0;
}

// === set_params ===

bool Dispatcher::parse_gfsk_param_(uint8_t radio, const codec::Tlv &tlv, GfskParams &params) const {
  codec::ByteReader reader(tlv.value, tlv.len);
  hal::GfskConfig &modem = params.modem;
  const hal::RadioInfo &info = radios_.info(radio);
  switch (static_cast<bridle::ParamId>(tlv.id)) {
    case bridle::ParamId::BITRATE_BPS:
      modem.bitrate_bps = reader.u32();
      if (modem.bitrate_bps == 0)
        return false;
      params.set |= gfsk::required::BITRATE;
      break;
    case bridle::ParamId::FDEV_HZ:
      modem.fdev_hz = reader.u32();
      if (modem.fdev_hz == 0)
        return false;
      params.set |= gfsk::required::FDEV;
      break;
    case bridle::ParamId::RX_BW_HZ:
      modem.rx_bw_hz = reader.u32();
      if (modem.rx_bw_hz == 0)
        return false;
      break;
    case bridle::ParamId::PULSE_SHAPE:
      modem.pulse_shape = reader.u8();
      if (modem.pulse_shape > static_cast<uint8_t>(bridle::PulseShape::GAUSSIAN_BT_1_0))
        return false;
      break;
    case bridle::ParamId::SYNC_WORD:
      if (tlv.len < 1 || tlv.len > hal::GfskConfig::SYNC_WORD_MAX)
        return false;
      std::memcpy(modem.sync_word, reader.bytes(tlv.len), tlv.len);
      modem.sync_len = tlv.len;
      params.set |= gfsk::required::SYNC_WORD;
      break;
    case bridle::ParamId::RX_CAPTURE_BYTES:
      modem.rx_capture_bytes = reader.u8();
      if (modem.rx_capture_bytes < 1 || modem.rx_capture_bytes > info.max_payload_bytes)
        return false;
      params.set |= gfsk::required::RX_CAPTURE_BYTES;
      break;
    case bridle::ParamId::PREAMBLE_DETECT_BITS:
      modem.preamble_detect_bits = reader.u8();
      if (!gfsk::is_preamble_detect_bits(modem.preamble_detect_bits))
        return false;
      break;
    case bridle::ParamId::SYNC_TIMEOUT_US:
      params.sync_timeout_us = reader.u32();
      if (params.sync_timeout_us > gfsk::SYNC_TIMEOUT_MAX_US)
        return false;
      break;
    default:
      return false;
  }
  return reader.done() && detect_bits_fit(modem);
}

bridle::PhyProfile Dispatcher::staged_profile_(uint8_t radio, const StagedRadio &staged) const {
  return staged.profile_present ? staged.profile : effective_profile_(radio);
}

bool Dispatcher::stage_radio_param_(uint8_t radio, const codec::Tlv &tlv, bool first, StagedRadio &staged,
                                    ErrorCode &code) const {
  const hal::RadioInfo &info = radios_.info(radio);
  const bridle::PhyProfile profile = staged_profile_(radio, staged);
  uint8_t value = 0;
  if (tlv.id == DEV_PARAM_TEST_FCS_XOR) {
    // A radio with a hardware FCS to corrupt: every 802.15.4 radio, in a development build.
    if (!info_.dev_params || profile != bridle::PhyProfile::IEEE802154_OQPSK_250K) {
      code = ErrorCode::UNSUPPORTED;
      return false;
    }
    if (tlv.len != TEST_FCS_XOR_LEN) {
      code = ErrorCode::OUT_OF_RANGE;
      return false;
    }
    staged.fcs_touched = true;
    staged.fcs_xor = static_cast<uint16_t>(tlv.value[0] | (tlv.value[1] << BITS_PER_BYTE));
    return true;
  }
  switch (static_cast<bridle::ParamId>(tlv.id)) {
    case bridle::ParamId::PHY_PROFILE: {
      // First in the list, once: it resets the radio's profile params, which later TLVs then set (spec §4).
      if (!first || staged.profile_present || !byte_value(tlv, value) ||
          value > static_cast<uint8_t>(bridle::PhyProfile::GFSK_RAW) || (info.profiles & (1U << value)) == 0) {
        code = ErrorCode::OUT_OF_RANGE;
        return false;
      }
      staged.profile_present = true;
      staged.profile = static_cast<bridle::PhyProfile>(value);
      staged.sfd_touched = false;
      staged.min_psdu_touched = false;
      staged.gfsk = GfskParams{};
      staged.gfsk_touched = false;
      return true;
    }
    case bridle::ParamId::SFD:
      if (!ieee802154_byte_param(profile, tlv, UINT8_MAX, value, code))
        return false;
      staged.sfd_touched = true;
      staged.sfd = value;
      return true;
    case bridle::ParamId::RX_MIN_PSDU:  // 0 reports every frame; the largest PHR length is the top
      if (!ieee802154_byte_param(profile, tlv, ieee802154::MAX_PSDU, value, code))
        return false;
      staged.min_psdu_touched = true;
      staged.min_psdu = value;
      return true;
    case bridle::ParamId::TX_POWER_DBM:
      if (!byte_value(tlv, value)) {
        code = ErrorCode::OUT_OF_RANGE;
        return false;
      }
      staged.power_touched = true;
      staged.power_dbm = static_cast<int8_t>(value);
      return true;
    case bridle::ParamId::BITRATE_BPS:
    case bridle::ParamId::FDEV_HZ:
    case bridle::ParamId::RX_BW_HZ:
    case bridle::ParamId::PULSE_SHAPE:
    case bridle::ParamId::SYNC_WORD:
    case bridle::ParamId::RX_CAPTURE_BYTES:
    case bridle::ParamId::PREAMBLE_DETECT_BITS:
    case bridle::ParamId::SYNC_TIMEOUT_US: {
      if (profile != bridle::PhyProfile::GFSK_RAW) {
        code = ErrorCode::UNSUPPORTED;  // a param of a profile the radio is not set to (spec §4)
        return false;
      }
      GfskParams wanted = staged.gfsk;
      if (!parse_gfsk_param_(radio, tlv, wanted) || !radios_.check_gfsk(radio, wanted, staged.applied)) {
        code = ErrorCode::OUT_OF_RANGE;
        return false;
      }
      staged.gfsk = wanted;  // the next TLV builds on what was asked; the chip rounds the whole set again
      staged.gfsk_touched = true;
      return true;
    }
    default:
      // Device-scope ids, the retired ids (spec §4: `antenna` and `fem_mode` are answered like any unknown id,
      // and conformance check C5 holds the firmware to it) and every unknown id.
      code = ErrorCode::UNSUPPORTED;
      return false;
  }
}

void Dispatcher::run_(uint8_t /*type*/, uint8_t seq, const codec::SetParams &body) {
  const bool device = body.radio == DEVICE_SCOPE;
  if (!device && body.radio >= radios_.radio_count()) {
    error_(seq, ErrorCode::NO_SUCH_RADIO, body.radio);
    return;
  }
  // Pass 1: judge every TLV, in order, against what the earlier ones would leave. Nothing changes here,
  // so a refusal leaves the radio as it was (spec §4); it runs outside any critical section (ADR 0005).
  StagedRadio staged;
  staged.gfsk = device ? GfskParams{} : radios_.config(body.radio).gfsk;
  size_t offset = 0;
  codec::Tlv tlv;
  bool first = true;
  while (body.params.next(offset, tlv)) {
    ErrorCode code = ErrorCode::UNSUPPORTED;
    const bool ok = device ? stage_device_param(tlv, staged.event_mask_touched, staged.event_mask, code)
                           : stage_radio_param_(body.radio, tlv, first, staged, code);
    if (!ok) {
      error_(seq, code, tlv.id);
      return;
    }
    first = false;
  }
  apply_staged_(seq, body, staged);
}

void Dispatcher::apply_staged_(uint8_t seq, const codec::SetParams &body, const StagedRadio &staged) {
  const bool device = body.radio == DEVICE_SCOPE;
  uint8_t applied[MAX_EVENT_BODY];
  ByteWriter ack(applied, sizeof(applied));
  ack.u8(seq);
  ack.u8(body.radio);
  int8_t applied_power = 0;
  {
    // The section holds the busy check and the setters only (they store intent and touch no SPI, ADR 0009);
    // the echo is encoded after it, whose length grows with the TLV count.
    const CriticalSection section(platform_);
    if (!device && radios_.state(body.radio) == RadioState::TX) {
      error_(seq, ErrorCode::RADIO_BUSY, 0);  // checked last, so a bad TLV is reported whatever the radio is doing
      return;
    }
    if (staged.event_mask_touched)
      radios_.set_event_mask(staged.event_mask);
    if (staged.profile_present)
      radios_.set_profile(body.radio, staged.profile);
    if (staged.sfd_touched)
      radios_.set_sfd(body.radio, staged.sfd);
    if (staged.min_psdu_touched)
      radios_.set_rx_min_psdu(body.radio, staged.min_psdu);
    if (staged.gfsk_touched)
      radios_.set_gfsk(body.radio, staged.applied);
    if (staged.power_touched)
      applied_power = radios_.set_tx_power(body.radio, staged.power_dbm);
    if (staged.fcs_touched)
      radios_.set_test_fcs_xor(body.radio, staged.fcs_xor);
  }
  // Echo every TLV as applied: a clamped power, the chip's receiver bandwidth, the masked event bits.
  size_t offset = 0;
  codec::Tlv tlv;
  while (body.params.next(offset, tlv)) {
    if (device) {
      codec::put_tlv(ack, tlv.id, &staged.event_mask, 1);
    } else if (tlv.id == static_cast<uint8_t>(bridle::ParamId::TX_POWER_DBM)) {
      const auto echoed = static_cast<uint8_t>(applied_power);
      codec::put_tlv(ack, tlv.id, &echoed, 1);
    } else if (tlv.id == static_cast<uint8_t>(bridle::ParamId::RX_BW_HZ)) {
      uint8_t bandwidth[sizeof(uint32_t)];
      ByteWriter value(bandwidth, sizeof(bandwidth));
      value.u32(staged.applied.modem.rx_bw_hz);  // the chip's nearest step, not the request (spec §4)
      codec::put_tlv(ack, tlv.id, bandwidth, sizeof(bandwidth));
    } else {
      codec::put_tlv(ack, tlv.id, tlv.value, tlv.len);
    }
  }
  if (ack.ok()) {
    const CriticalSection section(platform_);  // the queue is shared with the radio interrupts
    queue_.push_reply(static_cast<uint8_t>(MsgType::PARAMS_ACK), applied, ack.size());
  }
}

// === Radio commands ===

void Dispatcher::run_(uint8_t type, uint8_t seq, const codec::RadioOnly &body) {
  if (!check_radio_(seq, body.radio, 0))
    return;
  switch (static_cast<MsgType>(type)) {
    case MsgType::IDLE:
      ack_(seq);
      radios_.idle(body.radio);
      break;
    case MsgType::GET_RSSI: {
      if (!radios_.config(body.radio).configured()) {
        error_(seq, ErrorCode::NOT_CONFIGURED, 0);
        return;
      }
      const RadioState state = radios_.state(body.radio);
      // A command that waits (spec §2.2) has not taken effect: the radio is not yet where the host asked for.
      if (state == RadioState::TX || radios_.command_waiting(body.radio)) {
        error_(seq, ErrorCode::RADIO_BUSY, 0);
        return;
      }
      if (state != RadioState::RX && state != RadioState::SCAN && state != RadioState::RECEIVING) {
        error_(seq, ErrorCode::NOT_RECEIVING, 0);
        return;
      }
      radios_.request_rssi(body.radio, seq);  // answered once the radio has a reading, never from an earlier one
      break;
    }
    default:
      break;
  }
}

void Dispatcher::run_(uint8_t /*type*/, uint8_t seq, const codec::RxOn &body) {
  if (!check_radio_(seq, body.radio, 0))
    return;
  if (!radios_.config(body.radio).configured()) {
    error_(seq, ErrorCode::NOT_CONFIGURED, 0);
    return;
  }
  if (!frequency_ok_(body.radio, body.freq_hz)) {
    error_(seq, ErrorCode::OUT_OF_RANGE, bridle::field::rx_on::FREQ_HZ);
    return;
  }
  ack_(seq);  // before any retune the command defers, and before the events its effect may raise (spec §3)
  radios_.rx_on(body.radio, body.freq_hz, body.force());
}

void Dispatcher::run_(uint8_t /*type*/, uint8_t seq, const codec::RxScan &body) {
  if (!check_radio_(seq, body.radio, bridle::radio_caps::RX_SCAN))
    return;
  if (!radios_.config(body.radio).configured()) {
    error_(seq, ErrorCode::NOT_CONFIGURED, 0);
    return;
  }
  if (body.dwell_us < SCAN_DWELL_MIN_US) {
    error_(seq, ErrorCode::OUT_OF_RANGE, bridle::field::rx_scan::DWELL_US);
    return;
  }
  if (body.num_freqs < 1 || body.num_freqs > SCAN_FREQS_MAX) {
    error_(seq, ErrorCode::OUT_OF_RANGE, bridle::field::rx_scan::NUM_FREQS_HZ);
    return;
  }
  for (uint8_t i = 0; i < body.num_freqs; i++) {
    if (!frequency_ok_(body.radio, body.freq(i))) {
      error_(seq, ErrorCode::OUT_OF_RANGE, bridle::field::rx_scan::FREQS_HZ);
      return;
    }
  }
  ack_(seq);
  radios_.rx_scan(body.radio, body);
}

bool Dispatcher::strobe_ok_(uint8_t radio, const codec::Strobe &s) const {
  if (s.count < 1 || s.count > STROBE_COUNT_MAX || s.frame_len < 1 || s.frame_len > STROBE_TEMPLATE_MAX)
    return false;
  // The counter is written big-endian and must lie inside the template; a zero unit would divide by zero.
  if (s.counter_width < 1 || s.counter_width > STROBE_COUNTER_WIDTH_MAX ||
      static_cast<uint32_t>(s.counter_offset) + s.counter_width > s.frame_len || s.counter_unit_ns == 0)
    return false;
  // A strobe frame uses the profile's standard preamble; both spacings must leave room for its air time and the
  // radio's ramp-up, and the period also the least gap the radio states (spec §5), so a slot is never sent late for
  // want of time between two frames.
  const hal::RadioInfo &info = radios_.info(radio);
  const uint32_t airtime_us = ieee802154::tx_airtime_us(s.frame_len);
  const auto frame_ns = static_cast<uint64_t>(us_to_ns(airtime_us + info.ramp_up_us));
  const auto period_min_ns =
      static_cast<uint64_t>(us_to_ns(airtime_us + std::max<uint32_t>(info.ramp_up_us, info.strobe_min_gap_us)));
  return s.period_ns >= period_min_ns && s.main_gap_ns >= frame_ns &&
         static_cast<uint64_t>(s.count) * s.period_ns <= STROBE_TRAIN_MAX_NS;
}

bool Dispatcher::at_time_ok_(uint8_t radio, const codec::Tx &tx) const {
  const int32_t ahead_us = signed_diff_us(tx.t_main_start_us, platform_.now_us());
  if (ahead_us < AT_TIME_MIN_US || ahead_us > AT_TIME_MAX_US)
    return false;
  if (!tx.has_strobe())
    return true;
  // The first strobe frame starts at T_main - main_gap - (count - 1) * period (spec §5) and must be at
  // least the ramp-up away: a train that could not begin on time is refused, not sent mostly late.
  const codec::Strobe &s = tx.strobe;
  const int64_t first_ns = us_to_ns(ahead_us) - static_cast<int64_t>(s.main_gap_ns) -
                           (static_cast<int64_t>(s.count - 1) * static_cast<int64_t>(s.period_ns));
  return first_ns >= us_to_ns(radios_.info(radio).ramp_up_us);
}

bool Dispatcher::check_tx_values_(uint8_t seq, uint8_t radio, const codec::Tx &tx) {
  uint16_t bad_field = 0;
  if (!frequency_ok_(radio, tx.freq_hz)) {
    bad_field = bridle::field::tx::FREQ_HZ;
  } else if (tx.preamble_bytes > radios_.info(radio).max_preamble_bytes) {
    bad_field = bridle::field::tx::PREAMBLE_BYTES;
  } else if (tx.has_strobe() && !strobe_ok_(radio, tx.strobe)) {
    bad_field = bridle::field::tx::STROBE;
  } else if (tx.at_time() && !at_time_ok_(radio, tx)) {
    bad_field = bridle::field::tx::T_MAIN_START_US;
  } else if (tx.payload_len < 1) {
    bad_field = bridle::field::tx::LEN_PAYLOAD;
  }
  if (bad_field != 0) {
    error_(seq, ErrorCode::OUT_OF_RANGE, bad_field);
    return false;
  }
  if (tx.payload_len > radios_.info(radio).max_payload_bytes) {
    error_(seq, ErrorCode::PAYLOAD_TOO_LONG, 0);
    return false;
  }
  if (radios_.state(radio) == RadioState::TX) {
    error_(seq, ErrorCode::RADIO_BUSY, 0);
    return false;
  }
  return true;
}

void Dispatcher::run_(uint8_t /*type*/, uint8_t seq, const codec::Tx &body) {
  uint32_t needed = 0;
  if (body.has_strobe())
    needed |= bridle::radio_caps::STROBE;
  if (body.at_time())
    needed |= bridle::radio_caps::AT_TIME;
  if (body.cca())
    needed |= bridle::radio_caps::CCA;
  if (!check_radio_(seq, body.radio, needed))
    return;
  if (!radios_.config(body.radio).configured()) {
    error_(seq, ErrorCode::NOT_CONFIGURED, 0);
    return;
  }
  if (!check_tx_values_(seq, body.radio, body))
    return;
  radios_.tx(body.radio, seq, body);
}

}  // namespace kite::core
