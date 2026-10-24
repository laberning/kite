#pragma once

/// @file byte_ring.h
/// @brief A fixed-size byte FIFO for one producer and one consumer that never block each other: an
/// interrupt fills it and the main loop drains it.
/// @ingroup kite_core

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace kite::core {

/// @brief A lock-free single-producer, single-consumer byte ring of @p Capacity bytes.
///
/// Exactly one context calls push() (an interrupt handler on the nRF52840) and exactly one calls
/// pop() (the main loop); neither waits for the other and neither masks interrupts. The producer
/// owns the write index and the consumer the read index; each publishes its own with release order
/// and reads the other's with acquire order, so the bytes are in place before the index that
/// announces them. Indices count bytes forever and wrap at 2^32, which the power-of-two capacity
/// makes harmless.
///
/// **When full**, push() takes what fits and counts the rest in dropped(): the producer cannot wait,
/// and an overrun is the consumer's fault to report (the UART link counts it as a link error).
///
/// @tparam Capacity ring size in bytes; a power of two, at most 2^31.
template<size_t Capacity> class ByteRing {
  static_assert(Capacity != 0 && (Capacity & (Capacity - 1)) == 0, "the capacity must be a power of two");
  static_assert(Capacity <= (size_t{1} << 31), "indices must stay unambiguous across the 2^32 wrap");

 public:
  /// Appends up to @p length bytes. Producer only. @return how many were stored; the rest are
  /// counted in dropped().
  size_t push(const uint8_t *data, size_t length) {
    const uint32_t write = write_.load(std::memory_order_relaxed);
    const uint32_t read = read_.load(std::memory_order_acquire);
    const size_t free_bytes = Capacity - static_cast<size_t>(write - read);
    const size_t take = length < free_bytes ? length : free_bytes;
    for (size_t i = 0; i < take; i++)
      storage_[(write + i) & MASK] = data[i];
    write_.store(write + static_cast<uint32_t>(take), std::memory_order_release);
    if (take < length)
      dropped_.fetch_add(static_cast<uint32_t>(length - take), std::memory_order_relaxed);
    return take;
  }

  /// Removes up to @p capacity bytes into @p out. Consumer only. @return how many; 0 when empty.
  size_t pop(uint8_t *out, size_t capacity) {
    const uint32_t read = read_.load(std::memory_order_relaxed);
    const uint32_t write = write_.load(std::memory_order_acquire);
    const size_t available = static_cast<size_t>(write - read);
    const size_t take = capacity < available ? capacity : available;
    for (size_t i = 0; i < take; i++)
      out[i] = storage_[(read + i) & MASK];
    read_.store(read + static_cast<uint32_t>(take), std::memory_order_release);
    return take;
  }

  /// Bytes waiting. Exact from the consumer; from the producer it can only be too high.
  [[nodiscard]] size_t size() const {
    return static_cast<size_t>(write_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire));
  }

  /// Bytes push() had to discard because the ring was full, since construction. Wraps at 2^32.
  [[nodiscard]] uint32_t dropped() const { return dropped_.load(std::memory_order_relaxed); }

 private:
  static constexpr uint32_t MASK = static_cast<uint32_t>(Capacity - 1);  ///< Index to slot.

  uint8_t storage_[Capacity]{};       ///< The bytes; slot `index & MASK`.
  std::atomic<uint32_t> write_{0};    ///< Bytes ever pushed; written by the producer only.
  std::atomic<uint32_t> read_{0};     ///< Bytes ever popped; written by the consumer only.
  std::atomic<uint32_t> dropped_{0};  ///< Bytes discarded while full; written by the producer only.
};

}  // namespace kite::core
