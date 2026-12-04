#pragma once

/// @file state_record.h
/// @brief The record in the loader's state page that says which application is valid.
/// @ingroup kite_loader
///
/// The state page is erased when no application is valid. A valid application is a record written in one piece, after
/// the application was stored and its hash checked, so every interruption of an update leaves either an erased page or
/// a record that is incomplete. The record is accepted only when all of it is there: its magic, its checksum over every
/// field and a commit word that is the very last word written. A write that was cut off, a partly erased page and
/// bytes that were never a record all fail one of the three. The page also holds nothing else: the application's own
/// bytes are in the application area and the hash in the record is what vouches for them.

#include "flash.h"
#include "sha256.h"

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// What the record says about the application that is valid.
struct AppRecord {
  /// Longest firmware version the record keeps (spec §4 allows 32 bytes of ASCII).
  static constexpr size_t kVersionBytes = 32;

  uint32_t body_bytes{0};             ///< Length of the application, from the image header.
  uint8_t proto_major{0};             ///< `proto_major` the application reports (image header).
  uint8_t proto_minor{0};             ///< `proto_minor` the application reports (image header).
  uint8_t version_len{0};             ///< Bytes of @ref version in use, at most `kVersionBytes`.
  char version[kVersionBytes] = {};   ///< The application's firmware version, ASCII, not terminated.
  uint8_t sha256[kSha256Bytes] = {};  ///< SHA-256 of the application, checked when it was stored.
};

/// Bytes the record takes in the state page: a whole number of words.
static constexpr size_t kRecordBytes = 88;

/// Writes @p record into @p out (`kRecordBytes`) in its flash form, commit word last.
void encode_record(const AppRecord &record, uint8_t *out);

/// Reads the record at @p page. @return false unless it is complete: magic, checksum and commit word all there.
/// @p record is only meaningful when this returns true.
bool decode_record(const uint8_t *page, AppRecord &record);

}  // namespace kite::loader
