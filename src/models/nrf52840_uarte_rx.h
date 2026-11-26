#pragma once

/// @file nrf52840_uarte_rx.h
/// @brief How the nRF52840's UARTE1 receive path hands bytes to the main loop without ever stopping the receiver:
/// two EasyDMA buffers, a hardware count of the bytes that arrived, and the rules that turn the count into "bytes
/// already in RAM". The port reads the registers and calls this; the host tests drive it with a model of the UARTE.
///
/// Sources are the nRF52840 Product Specification, chapter "UARTE — Universal asynchronous receiver/transmitter with
/// EasyDMA" (events `RXDRDY`, `ENDRX`, `RXSTARTED`, the shortcut `ENDRX_STARTRX`, register `ERRORSRC`) and "PPI".
/// @ingroup kite_models

#include "core/byte_ring.h"
#include "core/time.h"

#include <cstddef>
#include <cstdint>

namespace kite::models::nrf52840 {

// === Sizes ===

/// Bytes in one EasyDMA receive buffer. A buffer fills in `UARTE_RX_CHUNK` character times (640 µs at 1 Mbaud),
/// which is how late the buffer handler may be.
static constexpr size_t UARTE_RX_CHUNK = 64;

/// Bytes the receive ring holds between the hand-over and the main loop: eight chunks, 5 ms of full-rate input.
static constexpr size_t UARTE_RX_RING = 512;

// === Which counted bytes are in RAM ===

/// @brief Turns the running count of received bytes into a count that is safe to read from RAM.
///
/// A byte is counted when its last bit arrives and is written to RAM less than one character time after that (the next
/// byte's count, a character time later, finds it written). The main loop samples the count whenever it runs; a sample
/// is safe once a full character time has passed since it was taken, because every byte it counts was then counted at
/// least that long ago. update() keeps one such sample waiting and releases it when it is old enough, so the released
/// count trails the live one by one to two sampling intervals, plus the character time.
class RxdrdySettle {
 public:
  /// A settle of @p settle_us µs: one character time of the link's baud rate.
  explicit constexpr RxdrdySettle(uint32_t settle_us) : settle_us_(settle_us) {}

  /// Starts at @p count, taken at @p now_us: nothing before it is ever released again.
  void reset(uint32_t count, core::TimeUs now_us) {
    safe_ = count;
    waiting_ = count;
    waiting_us_ = now_us;
  }

  /// Takes the live count @p count read at @p now_us. @return the count whose bytes are all in RAM: the waiting sample
  /// once it is at least the settle time old, else the one released before.
  uint32_t update(uint32_t count, core::TimeUs now_us) {
    if (core::elapsed_us(waiting_us_, now_us) >= settle_us_) {
      safe_ = waiting_;
      waiting_ = count;
      waiting_us_ = now_us;
    }
    return safe_;
  }

 private:
  uint32_t settle_us_;          ///< How old a sample must be before its bytes count as in RAM, in µs.
  uint32_t safe_{0};            ///< The released count.
  uint32_t waiting_{0};         ///< The sample that waits for its settle time.
  core::TimeUs waiting_us_{0};  ///< When @ref waiting_ was taken, on the `t_us` clock.
};

// === The two buffers and the ring ===

/// @brief The receive path's state: which of the two buffers the hardware fills, how much of it was handed over, and
/// the ring the main loop reads.
///
/// The hardware runs two buffers back to back (`ENDRX -> STARTRX` shortcut), so the byte count at the start of a
/// buffer is the count at the start of the one before plus UARTE_RX_CHUNK. The count the hardware keeps (`RXDRDY` into
/// a timer in counter mode) therefore says where in the buffer the hardware is: `count - base` bytes of it are
/// written. deliver_partial() hands over the ones that are settled and not yet handed over, in place, without stopping
/// the receiver; buffer_ended() hands over the rest of a full buffer and moves to the other one.
///
/// **Contexts.** deliver_partial() (main loop) and buffer_ended() (the UARTE interrupt) both push into the ring, so the
/// caller keeps them from running at once: the port masks the interrupt around deliver_partial(). read() is the ring's
/// consumer side and runs in the main loop.
///
/// **Losses.** A byte the receiver cannot keep is counted in lost(): bytes the ring had no room for, and bytes the
/// hardware counted that never reached a buffer (found when a buffer ends, see buffer_ended()).
class UarteRxStream {
 public:
  /// Starts on buffer 0 with the hardware count at @p count.
  void begin(uint32_t count) {
    filling_ = 0;
    delivered_ = 0;
    held_ = false;
    base_ = count;
    lost_ = 0;
  }

  /// The memory of buffer @p index (0 or 1): where the hardware's `RXD.PTR` points while it fills that buffer.
  uint8_t *buffer(size_t index) { return buffers_[index]; }
  /// Index of the buffer the hardware is filling.
  [[nodiscard]] size_t filling() const { return filling_; }
  /// Index of the buffer the hardware starts next: the one `RXD.PTR` is set to when `RXSTARTED` reports the fill began.
  [[nodiscard]] size_t next() const { return filling_ ^ 1U; }

  /// Hands over the bytes of the filling buffer that the settled count @p settled_count says are in RAM and that were
  /// not handed over yet. A count that is behind the buffer's start (the buffer ended and the interrupt has moved on)
  /// or runs past its end (the interrupt has not yet run) hands over nothing beyond what the buffer holds.
  ///
  /// @p overrun_flagged says the UARTE flagged an overrun (`ERRORSRC.OVERRUN`) since the last call, read before the
  /// count was sampled. A byte may then have been counted and never stored, which puts the count ahead of the buffer by
  /// one from that byte on, and handing over by that count would read a slot the hardware never wrote. So partial
  /// hand-over stops until the filling buffer ends; buffer_ended() finds the difference from the count at the end and
  /// puts the base right, and partial hand-over resumes with the next buffer. The bytes are not lost, but they wait
  /// until UARTE_RX_CHUNK bytes have filled the buffer: on a line that goes quiet after the overrun, until the host
  /// sends more. A command that lies in that buffer is therefore answered only once the host has sent enough input to
  /// fill it (at most UARTE_RX_CHUNK minus the bytes already there) or resets the co-processor, which restarts the
  /// firmware and clears the hold (begin()). A host does one of the two after a missing reply (spec §7, ADR 0015).
  void deliver_partial(uint32_t settled_count, bool overrun_flagged) {
    if (overrun_flagged)
      held_ = true;
    if (held_)
      return;
    const int32_t in_buffer = static_cast<int32_t>(settled_count - base_);
    if (in_buffer <= 0)
      return;
    const size_t upto =
        in_buffer > static_cast<int32_t>(UARTE_RX_CHUNK) ? UARTE_RX_CHUNK : static_cast<size_t>(in_buffer);
    hand_over_(upto);
  }

  /// The filling buffer ended (`ENDRX`): hands over what is left of it and moves to the other buffer.
  /// @param count_at_end the hardware count captured at the `ENDRX` event itself (a PPI capture), not read in the
  ///        interrupt, which may run a buffer's time later.
  /// @param amount `RXD.AMOUNT`: the bytes the hardware wrote to the buffer, normally UARTE_RX_CHUNK.
  ///
  /// The `ENDRX` event comes when the buffer's last byte is in RAM, and every byte of the buffer was counted before
  /// it, so the count at `ENDRX` is at least the first buffer byte's count plus UARTE_RX_CHUNK. A larger count is bytes
  /// the hardware counted and did not store (the receiver overran); they are counted lost. The next buffer's base is
  /// the count at `ENDRX` itself, so a later partial hand-over never reads bytes the hardware did not write, and a base
  /// that was set too high is put right at the next `ENDRX`. A byte that was in flight at `ENDRX` (counted, and written
  /// into the next buffer) would read as lost too, if a write took a whole character time, which the settle rule
  /// excludes; it would raise the next buffer's base by one, so in that buffer the newest byte is handed over only when
  /// the next one arrives or the buffer ends, and the `ENDRX` after it sets the base right again.
  void buffer_ended(uint32_t count_at_end, size_t amount) {
    hand_over_(amount < UARTE_RX_CHUNK ? amount : UARTE_RX_CHUNK);
    const uint32_t ideal_next_base = base_ + static_cast<uint32_t>(UARTE_RX_CHUNK);
    const int32_t surplus = static_cast<int32_t>(count_at_end - ideal_next_base);
    lost_ += surplus > 0 ? static_cast<uint32_t>(surplus) : 0U;
    base_ = count_at_end;
    delivered_ = 0;
    held_ = false;
    filling_ ^= 1U;
  }

  /// Bytes the receiver could not keep since begin(): ring overflow and counted-but-never-stored bytes. Wraps at 2^32.
  [[nodiscard]] uint32_t lost() const { return lost_ + ring_.dropped(); }

  /// Of lost(), the bytes the hardware counted and never stored: every byte an overrun cost, exactly, where the
  /// `ERRORSRC` flag only says that one or more happened since it was last read. A byte is found when the buffer it
  /// belonged to ends, so the bytes of the buffer being filled show once it is full. Wraps at 2^32.
  [[nodiscard]] uint32_t overrun_lost() const { return lost_; }

  /// Takes up to @p capacity received bytes. Main loop only. @return how many; 0 when none.
  size_t read(uint8_t *out, size_t capacity) { return ring_.pop(out, capacity); }

 private:
  /// Pushes the bytes of the filling buffer from @ref delivered_ up to @p upto, if there are any.
  void hand_over_(size_t upto) {
    if (upto > delivered_) {
      ring_.push(buffers_[filling_] + delivered_, upto - delivered_);
      delivered_ = upto;
    }
  }

  uint8_t buffers_[2]
                  [UARTE_RX_CHUNK]{};   ///< The EasyDMA buffers: the hardware fills one, the other waits to be filled.
  size_t filling_{0};                   ///< Index of the buffer the hardware is filling.
  size_t delivered_{0};                 ///< Bytes of the filling buffer already pushed to the ring.
  uint32_t base_{0};                    ///< The hardware count when the filling buffer's first byte arrived.
  bool held_{false};                    ///< An overrun was flagged and the filling buffer has not ended.
  uint32_t lost_{0};                    ///< Bytes counted but never stored; the ring's drops are added by lost().
  core::ByteRing<UARTE_RX_RING> ring_;  ///< Received bytes from the hand-over to read().
};

}  // namespace kite::models::nrf52840
