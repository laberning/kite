#pragma once

/// @file sha256.h
/// @brief SHA-256 (FIPS 180-4), small and without a heap, for the hash a firmware image states.
/// @ingroup kite_loader

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// Bytes of a SHA-256 digest.
static constexpr size_t kSha256Bytes = 32;

/// @brief An incremental SHA-256 computation.
///
/// Feed the message with update() in any pieces, then take the digest once with finish(). The state is about 100 bytes
/// and lives wherever the object does (the loader keeps it on its stack).
class Sha256 {
 public:
  /// Starts a computation over an empty message.
  Sha256() = default;

  /// Adds @p length bytes of the message.
  void update(const uint8_t *data, size_t length);

  /// Ends the message and writes its digest to @p digest (`kSha256Bytes`). The object is not used afterwards.
  void finish(uint8_t *digest);

 private:
  /// Bytes in one message block.
  static constexpr size_t kBlockBytes = 64;
  /// Words of the running hash value.
  static constexpr size_t kStateWords = 8;

  /// Runs the compression function over the full block in @ref block_.
  void compress_();

  uint32_t state_[kStateWords] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f,
                                  0x9b05688c, 0x1f83d9ab, 0x5be0cd19};  ///< The initial hash value, FIPS 180-4 §5.3.3.
  uint8_t block_[kBlockBytes] = {};                                     ///< The message bytes not compressed yet.
  size_t block_len_ = 0;                                                ///< Bytes in @ref block_, below `kBlockBytes`.
  uint64_t total_bytes_ = 0;  ///< Bytes of the message so far, for the length at the end.
};

}  // namespace kite::loader
