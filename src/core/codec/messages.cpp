/// @file messages.cpp
/// @brief Decode and encode of every Bridle message body. Each pair mirrors one `.ksy` type field
/// by field; the spec vectors pin both directions byte for byte.
/// @ingroup kite_codec

#include "core/codec/messages.h"

namespace kite::codec {

/// The fixed magic of `enter_bootloader` (`.ksy` `contents: [0xad, 0x10, 0x07, 0xb0]`), read as a
/// little-endian u32.
static constexpr uint32_t BOOTLOADER_MAGIC = 0xB00710AD;
/// The fixed magic of `enter_loader` (`.ksy` `contents: [0x4c, 0x44, 0x52, 0x31]`, "LDR1"), read as a little-endian
/// u32.
static constexpr uint32_t LOADER_MAGIC = 0x3152444C;
/// The fixed magic of a firmware image header (`.ksy` `contents: [0x42, 0x52, 0x49, 0x4d]`, "BRIM"), read as a
/// little-endian u32.
static constexpr uint32_t IMAGE_MAGIC = 0x4D495242;
/// Size of one element of the u32 arrays kept as views (rx_scan frequencies, stats counters).
static constexpr size_t U32_SIZE = 4;

// === TLV lists ===

bool TlvList::next(size_t &offset, Tlv &out) const {
  // Header first (id, len), then the value it announces; either may run past the list.
  if (offset + 2 > len)
    return false;
  out.id = data[offset];
  out.len = data[offset + 1];
  if (offset + 2 + out.len > len)
    return false;
  out.value = data + offset + 2;
  offset += 2 + out.len;
  return true;
}

bool TlvList::valid() const {
  // next() stops at the end or at the first TLV that overruns; only the former lands on len.
  size_t offset = 0;
  Tlv tlv;
  while (next(offset, tlv)) {
  }
  return offset == len;
}

void put_tlv(ByteWriter &w, uint8_t id, const uint8_t *value, uint8_t len) {
  w.u8(id);
  w.u8(len);
  w.bytes(value, len);
}

/// The rest of the body as a TLV list; false unless the TLVs fill it exactly.
static bool read_tlvs(ByteReader &r, TlvList &out) {
  out.len = r.remaining();
  out.data = r.bytes(out.len);
  return r.ok() && out.valid();
}

/// Writes a TLV list verbatim; the caller built it with put_tlv() or took it from a decoded body.
static void write_tlvs(const TlvList &list, ByteWriter &w) { w.bytes(list.data, list.len); }

bool decode(const uint8_t *value, size_t len, RadioDescriptor &out) {
  ByteReader r(value, len);
  out.radio = r.u8();
  out.chip = r.u16();
  out.profiles = r.u16();
  out.band_min_hz = r.u32();
  out.band_max_hz = r.u32();
  out.tx_power_min_dbm = r.s8();
  out.tx_power_max_dbm = r.s8();
  out.max_payload_bytes = r.u8();
  out.max_preamble_bytes = r.u16();
  out.strobe_jitter_us = r.u16();
  out.caps = r.u32();
  out.strobe_min_gap_us = r.u16();
  // done() already implies the size; the explicit check keeps the constant tied to the layout.
  return r.done() && len == msg::RADIO_DESCRIPTOR_BYTES;
}

bool encode(const RadioDescriptor &in, ByteWriter &w) {
  w.u8(in.radio);
  w.u16(in.chip);
  w.u16(in.profiles);
  w.u32(in.band_min_hz);
  w.u32(in.band_max_hz);
  w.s8(in.tx_power_min_dbm);
  w.s8(in.tx_power_max_dbm);
  w.u8(in.max_payload_bytes);
  w.u16(in.max_preamble_bytes);
  w.u16(in.strobe_jitter_us);
  w.u32(in.caps);
  w.u16(in.strobe_min_gap_us);
  return w.ok();
}

// === Views ===

uint32_t RxScan::freq(uint8_t i) const {
  ByteReader r(freqs + (U32_SIZE * i), U32_SIZE);
  return r.u32();
}

uint32_t Stats::counter(uint8_t i) const {
  ByteReader r(counters + (U32_SIZE * i), U32_SIZE);
  return r.u32();
}

/// A u8 length, then that many bytes.
static const uint8_t *read_counted(ByteReader &r, uint8_t &len) {
  len = r.u8();
  return r.bytes(len);
}

/// Writes a u8 length, then that many bytes; the inverse of read_counted().
static void write_counted(ByteWriter &w, const uint8_t *data, uint8_t len) {
  w.u8(len);
  w.bytes(data, len);
}

// === Host -> co-processor ===

bool decode(const uint8_t * /*body*/, size_t len, EmptyBody & /*out*/) { return len == 0; }
bool encode(const EmptyBody & /*in*/, ByteWriter &w) { return w.ok(); }

bool decode(const uint8_t *body, size_t len, RadioOnly &out) {
  ByteReader r(body, len);
  out.radio = r.u8();
  return r.done();
}
bool encode(const RadioOnly &in, ByteWriter &w) {
  w.u8(in.radio);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, SetParams &out) {
  ByteReader r(body, len);
  out.radio = r.u8();
  return read_tlvs(r, out.params);
}
bool encode(const SetParams &in, ByteWriter &w) {
  w.u8(in.radio);
  write_tlvs(in.params, w);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, RxOn &out) {
  ByteReader r(body, len);
  out.radio = r.u8();
  out.freq_hz = r.u32();
  out.flags = r.u8();
  return r.done();
}
bool encode(const RxOn &in, ByteWriter &w) {
  w.u8(in.radio);
  w.u32(in.freq_hz);
  w.u8(in.flags);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, Tx &out) {
  // The optional blocks come in flag order: at_time, cca, strobe; the payload always last.
  ByteReader r(body, len);
  out.radio = r.u8();
  out.freq_hz = r.u32();
  out.flags = r.u8();
  out.preamble_bytes = r.u16();
  if (out.at_time())
    out.t_main_start_us = r.u32();
  if (out.cca())
    out.cca_threshold_dbm = r.s8();
  if (out.has_strobe()) {
    Strobe &s = out.strobe;
    s.count = r.u16();
    s.period_ns = r.u32();
    s.main_gap_ns = r.u32();
    s.counter_offset = r.u8();
    s.counter_width = r.u8();
    s.counter_unit_ns = r.u32();
    s.counter_adjust = r.s16();
    s.frame = read_counted(r, s.frame_len);
  }
  out.payload = read_counted(r, out.payload_len);
  return r.done();
}
bool encode(const Tx &in, ByteWriter &w) {
  w.u8(in.radio);
  w.u32(in.freq_hz);
  w.u8(in.flags);
  w.u16(in.preamble_bytes);
  if (in.at_time())
    w.u32(in.t_main_start_us);
  if (in.cca())
    w.s8(in.cca_threshold_dbm);
  if (in.has_strobe()) {
    const Strobe &s = in.strobe;
    w.u16(s.count);
    w.u32(s.period_ns);
    w.u32(s.main_gap_ns);
    w.u8(s.counter_offset);
    w.u8(s.counter_width);
    w.u32(s.counter_unit_ns);
    w.s16(s.counter_adjust);
    write_counted(w, s.frame, s.frame_len);
  }
  write_counted(w, in.payload, in.payload_len);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, RxScan &out) {
  ByteReader r(body, len);
  out.radio = r.u8();
  out.dwell_us = r.u16();
  out.hold_us = r.u16();
  out.num_freqs = r.u8();
  out.freqs = r.bytes(U32_SIZE * out.num_freqs);
  return r.done();
}
bool encode(const RxScan &in, ByteWriter &w) {
  w.u8(in.radio);
  w.u16(in.dwell_us);
  w.u16(in.hold_us);
  w.u8(in.num_freqs);
  w.bytes(in.freqs, U32_SIZE * in.num_freqs);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, GetStats &out) {
  ByteReader r(body, len);
  out.flags = r.u8();
  return r.done();
}
bool encode(const GetStats &in, ByteWriter &w) {
  w.u8(in.flags);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, EnterBootloader & /*out*/) {
  ByteReader r(body, len);
  return r.u32() == BOOTLOADER_MAGIC && r.done();
}
bool encode(const EnterBootloader & /*in*/, ByteWriter &w) {
  w.u32(BOOTLOADER_MAGIC);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, EnterLoader & /*out*/) {
  ByteReader r(body, len);
  return r.u32() == LOADER_MAGIC && r.done();
}
bool encode(const EnterLoader & /*in*/, ByteWriter &w) {
  w.u32(LOADER_MAGIC);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, FwBegin &out) {
  ByteReader r(body, len);
  const bool magic = r.u32() == IMAGE_MAGIC;
  out.header_version = r.u8();
  out.app_proto_major = r.u8();
  out.app_proto_minor = r.u8();
  out.body_bytes = r.u32();
  out.sha256 = r.bytes(FwBegin::SHA256_BYTES);
  out.board = r.bytes(FwBegin::FIELD_BYTES);
  out.fw_version = r.bytes(FwBegin::FIELD_BYTES);
  out.signature = r.bytes(FwBegin::SIGNATURE_BYTES);  // reserved for a signature: kept, the loader ignores it
  return magic && r.done();
}
bool encode(const FwBegin &in, ByteWriter &w) {
  w.u32(IMAGE_MAGIC);
  w.u8(in.header_version);
  w.u8(in.app_proto_major);
  w.u8(in.app_proto_minor);
  w.u32(in.body_bytes);
  w.bytes(in.sha256, FwBegin::SHA256_BYTES);
  w.bytes(in.board, FwBegin::FIELD_BYTES);
  w.bytes(in.fw_version, FwBegin::FIELD_BYTES);
  if (in.signature != nullptr) {
    w.bytes(in.signature, FwBegin::SIGNATURE_BYTES);
  } else {
    for (size_t i = 0; i < FwBegin::SIGNATURE_BYTES; i++)
      w.u8(0);
  }
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, FwData &out) {
  ByteReader r(body, len);
  out.offset = r.u32();
  // The data fills the rest of the body (`.ksy` `size-eos`).
  out.data_len = r.remaining();
  out.data = r.bytes(out.data_len);
  return r.done();
}
bool encode(const FwData &in, ByteWriter &w) {
  w.u32(in.offset);
  w.bytes(in.data, in.data_len);
  return w.ok();
}

// === Co-processor -> host ===

bool decode(const uint8_t *body, size_t len, Ready &out) {
  ByteReader r(body, len);
  out.cmd_seq = r.u8();
  out.proto_major = r.u8();
  out.proto_minor = r.u8();
  // A loader's `ready` has no `mcu` and no `caps` (spec §3.3).
  if (!out.from_loader()) {
    out.mcu = r.u16();
    out.caps = r.u32();
  }
  return read_tlvs(r, out.info);
}
bool encode(const Ready &in, ByteWriter &w) {
  w.u8(in.cmd_seq);
  w.u8(in.proto_major);
  w.u8(in.proto_minor);
  if (!in.from_loader()) {
    w.u16(in.mcu);
    w.u32(in.caps);
  }
  write_tlvs(in.info, w);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, Ack &out) {
  ByteReader r(body, len);
  out.cmd_seq = r.u8();
  return r.done();
}
bool encode(const Ack &in, ByteWriter &w) {
  w.u8(in.cmd_seq);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, ParamsAck &out) {
  ByteReader r(body, len);
  out.cmd_seq = r.u8();
  out.radio = r.u8();
  return read_tlvs(r, out.applied);
}
bool encode(const ParamsAck &in, ByteWriter &w) {
  w.u8(in.cmd_seq);
  w.u8(in.radio);
  write_tlvs(in.applied, w);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, FrameEvent &out) {
  ByteReader r(body, len);
  out.radio = r.u8();
  out.t_us = r.u32();
  out.freq_hz = r.u32();
  out.code = r.u8();
  return r.done();
}
bool encode(const FrameEvent &in, ByteWriter &w) {
  w.u8(in.radio);
  w.u32(in.t_us);
  w.u32(in.freq_hz);
  w.u8(in.code);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, RxFrame &out) {
  ByteReader r(body, len);
  out.radio = r.u8();
  out.t_sync_us = r.u32();
  out.freq_hz = r.u32();
  out.rssi_dbm = r.s8();
  out.lqi = r.u8();
  out.fcs = r.u8();
  out.payload = read_counted(r, out.payload_len);
  return r.done();
}
bool encode(const RxFrame &in, ByteWriter &w) {
  w.u8(in.radio);
  w.u32(in.t_sync_us);
  w.u32(in.freq_hz);
  w.s8(in.rssi_dbm);
  w.u8(in.lqi);
  w.u8(in.fcs);
  write_counted(w, in.payload, in.payload_len);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, TxDone &out) {
  ByteReader r(body, len);
  out.cmd_seq = r.u8();
  out.radio = r.u8();
  out.t_main_start_us = r.u32();
  out.t_main_end_us = r.u32();
  out.strobe_sent = r.u16();
  out.strobe_late = r.u16();
  return r.done();
}
bool encode(const TxDone &in, ByteWriter &w) {
  w.u8(in.cmd_seq);
  w.u8(in.radio);
  w.u32(in.t_main_start_us);
  w.u32(in.t_main_end_us);
  w.u16(in.strobe_sent);
  w.u16(in.strobe_late);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, Rssi &out) {
  ByteReader r(body, len);
  out.cmd_seq = r.u8();
  out.radio = r.u8();
  out.rssi_dbm = r.s8();
  return r.done();
}
bool encode(const Rssi &in, ByteWriter &w) {
  w.u8(in.cmd_seq);
  w.u8(in.radio);
  w.s8(in.rssi_dbm);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, Stats &out) {
  ByteReader r(body, len);
  out.cmd_seq = r.u8();
  // The counter list has no count field: whatever follows cmd_seq must be whole u32s.
  if (r.remaining() % U32_SIZE != 0)
    return false;
  out.num_counters = static_cast<uint8_t>(r.remaining() / U32_SIZE);
  out.counters = r.bytes(r.remaining());
  return r.done();
}
bool encode(const Stats &in, ByteWriter &w) {
  w.u8(in.cmd_seq);
  w.bytes(in.counters, U32_SIZE * in.num_counters);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, Error &out) {
  ByteReader r(body, len);
  out.cmd_seq = r.u8();
  out.code = r.u8();
  out.detail = r.u16();
  if (out.code == static_cast<uint8_t>(msg::ErrorCode::OUT_OF_ORDER))
    out.expected_offset = r.u32();
  return r.done();
}
bool encode(const Error &in, ByteWriter &w) {
  w.u8(in.cmd_seq);
  w.u8(in.code);
  w.u16(in.detail);
  if (in.code == static_cast<uint8_t>(msg::ErrorCode::OUT_OF_ORDER))
    w.u32(in.expected_offset);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, Log &out) {
  ByteReader r(body, len);
  out.level = r.u8();
  // The text fills the rest of the body (`.ksy` `size-eos`); a body is <= 251 bytes, so it fits u8.
  out.text_len = static_cast<uint8_t>(r.remaining());
  out.text = r.bytes(out.text_len);
  return r.done();
}
bool encode(const Log &in, ByteWriter &w) {
  w.u8(in.level);
  w.bytes(in.text, in.text_len);
  return w.ok();
}

bool decode(const uint8_t *body, size_t len, RxOverflow &out) {
  ByteReader r(body, len);
  out.dropped = r.u16();
  return r.done();
}
bool encode(const RxOverflow &in, ByteWriter &w) {
  w.u16(in.dropped);
  return w.ok();
}

}  // namespace kite::codec
