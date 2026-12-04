/// @file state_record_test.cpp
/// @brief The state record: a complete record is read back; anything that is not all of one is not.
/// @ingroup kite_tests

#include "loader/start_rule.h"
#include "loader/state_record.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace kite::loader;

AppRecord sample() {
  AppRecord record;
  record.body_bytes = 98765;
  record.proto_major = 0;
  record.proto_minor = 11;
  const char version[] = "v0.11.0-3-gabc";
  record.version_len = sizeof(version) - 1;
  std::memcpy(record.version, version, record.version_len);
  for (size_t i = 0; i < kSha256Bytes; i++)
    record.sha256[i] = static_cast<uint8_t>(0xA0 + i);
  return record;
}

std::vector<uint8_t> encoded(const AppRecord &record) {
  std::vector<uint8_t> bytes(kRecordBytes);
  encode_record(record, bytes.data());
  return bytes;
}

TEST(StateRecord, ARecordIsReadBackAsWritten) {
  const AppRecord record = sample();
  AppRecord read;
  ASSERT_TRUE(decode_record(encoded(record).data(), read));
  EXPECT_EQ(read.body_bytes, record.body_bytes);
  EXPECT_EQ(read.proto_major, record.proto_major);
  EXPECT_EQ(read.proto_minor, record.proto_minor);
  ASSERT_EQ(read.version_len, record.version_len);
  EXPECT_EQ(std::memcmp(read.version, record.version, read.version_len), 0);
  EXPECT_EQ(std::memcmp(read.sha256, record.sha256, kSha256Bytes), 0);
}

/// The record of sample() as the tools that install an application write it (scripts/state_record.py, whose test
/// holds the same bytes): the layout of the flash form is a contract between the loader and those tools.
constexpr char kGoldenHex[] =
    "4b4c445201000000cd810100000b0e00a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3b4b5b6b7b8b9babbbcbdbebf"
    "76302e31312e302d332d67616263000000000000000000000000000000000000cd5300000d60dec0";

TEST(StateRecord, TheFlashFormIsTheOneTheInstallToolsWrite) {
  const std::vector<uint8_t> bytes = encoded(sample());
  std::string hex;
  for (const uint8_t byte : bytes) {
    char two[3];
    std::snprintf(two, sizeof(two), "%02x", byte);
    hex += two;
  }
  EXPECT_EQ(hex, kGoldenHex);
}

TEST(StateRecord, AFullLengthVersionIsKept) {
  AppRecord record = sample();
  record.version_len = AppRecord::kVersionBytes;
  std::memset(record.version, 'v', sizeof(record.version));
  AppRecord read;
  ASSERT_TRUE(decode_record(encoded(record).data(), read));
  EXPECT_EQ(read.version_len, AppRecord::kVersionBytes);
}

TEST(StateRecord, AnErasedPageIsNoRecord) {
  const std::vector<uint8_t> erased(kRecordBytes, kErasedByte);
  AppRecord read;
  EXPECT_FALSE(decode_record(erased.data(), read));
}

TEST(StateRecord, AnyChangedBitMakesItNoRecord) {
  const std::vector<uint8_t> good = encoded(sample());
  for (size_t byte = 0; byte < good.size(); byte++) {
    for (unsigned bit = 0; bit < 8; bit++) {
      std::vector<uint8_t> bad = good;
      bad[byte] ^= static_cast<uint8_t>(1U << bit);
      AppRecord read;
      EXPECT_FALSE(decode_record(bad.data(), read)) << "byte " << byte << " bit " << bit;
    }
  }
}

TEST(StateRecord, ARecordCutOffAtAnyWordIsNoRecord) {
  // The flash writes words in ascending order, so a write that stops leaves the words after the last one erased.
  const std::vector<uint8_t> good = encoded(sample());
  for (size_t written = 0; written < good.size(); written += kWordBytes) {
    std::vector<uint8_t> cut = good;
    std::fill(cut.begin() + static_cast<std::ptrdiff_t>(written), cut.end(), kErasedByte);
    AppRecord read;
    EXPECT_FALSE(decode_record(cut.data(), read)) << written << " bytes written";
  }
}

TEST(StartRule, TheApplicationStartsOnlyWhenItIsValidAndTheLoaderWasNotAskedFor) {
  EXPECT_EQ(decide_start(false, true), StartDecision::APPLICATION);
  EXPECT_EQ(decide_start(true, true), StartDecision::LOADER);
  EXPECT_EQ(decide_start(false, false), StartDecision::LOADER);
  EXPECT_EQ(decide_start(true, false), StartDecision::LOADER);
}

}  // namespace
