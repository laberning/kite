/// @file state_record.cpp
/// @brief The state record (see the header).
/// @ingroup kite_loader

#include "state_record.h"

#include "core/codec/byte_io.h"
#include "core/codec/crc16.h"

namespace kite::loader {

namespace {

/// First word of a record: "KLDR", so a page of anything else is not taken for one.
constexpr uint32_t kMagic = 0x52444C4B;
/// The version of the record's layout, so a later loader can tell an older one. A page of another version is no record.
constexpr uint32_t kLayoutVersion = 1;
/// The last word a record gets. It differs from the erased value, and nothing writes it before every other word is
/// there, so a record without it was not finished.
constexpr uint32_t kCommit = 0xC0DE600D;
/// Bytes of the record the checksum covers: everything before the checksum word.
constexpr size_t kCheckedBytes = kRecordBytes - 8;
static_assert(kRecordBytes % kWordBytes == 0, "the record is written in words");

}  // namespace

void encode_record(const AppRecord &record, uint8_t *out) {
  codec::ByteWriter w(out, kRecordBytes);
  w.u32(kMagic);
  w.u32(kLayoutVersion);
  w.u32(record.body_bytes);
  w.u8(record.proto_major);
  w.u8(record.proto_minor);
  w.u8(record.version_len);
  w.u8(0);  // keeps the next field word aligned
  w.bytes(record.sha256, kSha256Bytes);
  uint8_t padded[AppRecord::kVersionBytes] = {};
  for (size_t i = 0; i < record.version_len && i < AppRecord::kVersionBytes; i++)
    padded[i] = static_cast<uint8_t>(record.version[i]);
  w.bytes(padded, sizeof(padded));
  w.u32(codec::crc16_kermit(out, kCheckedBytes));
  w.u32(kCommit);
}

bool decode_record(const uint8_t *page, AppRecord &record) {
  codec::ByteReader r(page, kRecordBytes);
  if (r.u32() != kMagic || r.u32() != kLayoutVersion)
    return false;
  AppRecord parsed;
  parsed.body_bytes = r.u32();
  parsed.proto_major = r.u8();
  parsed.proto_minor = r.u8();
  parsed.version_len = r.u8();
  r.u8();
  const uint8_t *hash = r.bytes(kSha256Bytes);
  const uint8_t *version = r.bytes(AppRecord::kVersionBytes);
  const uint32_t checksum = r.u32();
  const uint32_t commit = r.u32();
  if (!r.done() || commit != kCommit || checksum != codec::crc16_kermit(page, kCheckedBytes) ||
      parsed.version_len > AppRecord::kVersionBytes)
    return false;
  for (size_t i = 0; i < kSha256Bytes; i++)
    parsed.sha256[i] = hash[i];
  for (size_t i = 0; i < parsed.version_len; i++)
    parsed.version[i] = static_cast<char>(version[i]);
  record = parsed;
  return true;
}

}  // namespace kite::loader
