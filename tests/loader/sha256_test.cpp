/// @file sha256_test.cpp
/// @brief The loader's SHA-256 against the FIPS 180-4 / NIST test messages and the lengths around a block boundary.
/// @ingroup kite_tests

#include "loader/sha256.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using kite::loader::kSha256Bytes;
using kite::loader::Sha256;

std::string hex(const uint8_t *digest) {
  static const char DIGITS[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < kSha256Bytes; i++) {
    out.push_back(DIGITS[digest[i] >> 4]);
    out.push_back(DIGITS[digest[i] & 0x0F]);
  }
  return out;
}

std::string sha256_of(const std::vector<uint8_t> &message, size_t piece = 0) {
  Sha256 sha;
  if (piece == 0)
    piece = message.empty() ? 1 : message.size();
  for (size_t at = 0; at < message.size(); at += piece)
    sha.update(message.data() + at, std::min(piece, message.size() - at));
  uint8_t digest[kSha256Bytes];
  sha.finish(digest);
  return hex(digest);
}

std::vector<uint8_t> text(const std::string &s) { return std::vector<uint8_t>(s.begin(), s.end()); }

TEST(Sha256, EmptyMessage) {
  EXPECT_EQ(sha256_of({}), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(Sha256, Abc) {
  EXPECT_EQ(sha256_of(text("abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(Sha256, TwoBlockNistMessage) {
  EXPECT_EQ(sha256_of(text("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST(Sha256, AMillionAs) {
  EXPECT_EQ(sha256_of(std::vector<uint8_t>(1000000, 'a')),
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(Sha256, LengthsAroundABlockBoundaryAndTheLengthField) {
  // 55 bytes leave room for the padding start and the length in one block, 56 do not; 63, 64 and 65 straddle a block.
  const struct {
    size_t length;
    const char *digest;
  } cases[] = {
      {55, "463eb28e72f82e0a96c0a4cc53690c571281131f672aa229e0d45ae59b598b59"},
      {56, "da2ae4d6b36748f2a318f23e7ab1dfdf45acdc9d049bd80e59de82a60895f562"},
      {63, "29af2686fd53374a36b0846694cc342177e428d1647515f078784d69cdb9e488"},
      {64, "fdeab9acf3710362bd2658cdc9a29e8f9c757fcf9811603a8c447cd1d9151108"},
      {65, "4bfd2c8b6f1eec7a2afeb48b934ee4b2694182027e6d0fc075074f2fabb31781"},
      {119, "da18797ed7c3a777f0847f429724a2d8cd5138e6ed2895c3fa1a6d39d18f7ec6"},
      {120, "f52b23db1fbb6ded89ef42a23ce0c8922c45f25c50b568a93bf1c075420bbb7c"},
      {1000, "a8af099bf2e878609558dbf69d8f88f4a31040a8cf84b549a0cfa912f12ffc3f"},
  };
  for (const auto &c : cases) {
    std::vector<uint8_t> message(c.length);
    for (size_t i = 0; i < message.size(); i++)
      message[i] = static_cast<uint8_t>(i);
    EXPECT_EQ(sha256_of(message), c.digest) << c.length << " bytes";
  }
}

TEST(Sha256, TheDigestDoesNotDependOnHowTheMessageIsCut) {
  std::vector<uint8_t> message(1000);
  for (size_t i = 0; i < message.size(); i++)
    message[i] = static_cast<uint8_t>(i);
  const std::string whole = sha256_of(message);
  for (const size_t piece : {1U, 3U, 7U, 63U, 64U, 65U, 240U, 999U})
    EXPECT_EQ(sha256_of(message, piece), whole) << "pieces of " << piece;
}

}  // namespace
