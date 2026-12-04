#pragma once

/// @file polled_receiver.h
/// @brief The loader's continuous UART reception, without an interrupt: two EasyDMA buffers that follow each other with
/// no gap, a hardware byte count, and a poll that does what the application's interrupt handler does.
/// @ingroup kite_loader

#include "models/nrf52840_uarte_rx.h"

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// @brief Receives for the loader exactly as the application's link does (`models::nrf52840::UarteRxStream`), with
/// read() standing in for the interrupt: the UARTE never stops, so no byte depends on how deep the chip's receive FIFO
/// is or on how soon the next transfer is started.
///
/// **The hardware part.** EasyDMA fills one of two buffers of `UARTE_RX_CHUNK` bytes (64: 640 µs at 1 Mbaud) while the
/// other waits. The shortcut `ENDRX -> STARTRX` continues into the next buffer in hardware, so a buffer that ends needs
/// no software at that instant. What software owes is `RXD.PTR` of the buffer after the next: it is double-buffered, so
/// it is written once `RXSTARTED` says the current buffer began, and it must be there before that buffer ends. A byte
/// counter (`RXDRDY` through PPI into a timer) says how many bytes arrived, and a capture at `ENDRX` fixes the count at
/// each buffer's end, so a poll hands a frame over without waiting for its buffer to fill.
///
/// **The poll.** read() does, in the order of the application's handler and read(): read the overrun flag, sample the
/// count, hand over the settled bytes of the filling buffer, note an `ENDRX` (hand over the rest, move to the other
/// buffer) and an `RXSTARTED` (name the free buffer for the next transfer). The deadline is a buffer's time: the poll
/// must run at least once in 640 µs while the host sends. The loader's loop polls every few µs, and what takes long
/// (a page erase, the hash) happens after a command and before its reply, when the host has stopped sending.
///
/// **What is counted.** A byte the receiver cannot keep is counted in lost() (UarteRxStream): the ring's overflow, and
/// the bytes the counter saw that never reached a buffer, which is what a poll that came later than a buffer's time
/// leaves behind. The frame's CRC refuses what such a loss hit and the host asks again (spec §7).
///
/// @tparam Regs the register seam, implemented by the UARTE1 and TIMER1 code of the port and by the model of the host
/// tests. It provides:
/// - `void start(uint8_t *first, size_t size)`: points `RXD.PTR`/`MAXCNT` at @p first, sets the shortcut and starts the
///   receiver;
/// - `void set_next(uint8_t *buffer, size_t size)`: writes `RXD.PTR`/`MAXCNT` for the transfer the shortcut starts
/// next;
/// - `uint32_t read_count()`: the byte counter, latched and read;
/// - `uint32_t now_us()`: the loader clock;
/// - `bool take_overrun()`: true when `ERRORSRC.OVERRUN` was set since the last call (clears it);
/// - `bool take_endrx(uint32_t &count_at_end, size_t &amount)`: true when `ENDRX` was raised since the last call
///   (clears it), with the count captured at it and `RXD.AMOUNT`;
/// - `bool take_rxstarted()`: true when `RXSTARTED` was raised since the last call (clears it).
template<class Regs> class PolledReceiver {
 public:
  /// A receiver on @p regs whose bytes count as in RAM @p settle_us after they were counted (one character time).
  PolledReceiver(Regs &regs, uint32_t settle_us) : regs_(regs), settle_(settle_us) {}

  /// Starts the receiver on buffer 0. The hardware counter runs already.
  void begin() {
    const uint32_t count = regs_.read_count();
    stream_.begin(count);
    settle_.reset(count, regs_.now_us());
    regs_.start(stream_.buffer(stream_.filling()), models::nrf52840::UARTE_RX_CHUNK);
  }

  /// One poll (see the class text). @return up to @p capacity received bytes, in order; 0 when none.
  size_t read(uint8_t *out, size_t capacity) {
    // The overrun flag first, then the count, then the time: as UarteLink::read() does, so a byte the count includes
    // has its flag seen no later than the pass that hands it over, and the sample is never labelled earlier than it is.
    const bool overrun = regs_.take_overrun();
    const uint32_t count = regs_.read_count();
    const uint32_t settled = settle_.update(count, regs_.now_us());
    // RXSTARTED is read before ENDRX. The chip raises the two together at a buffer switch (`ENDRX`, then the shortcut's
    // `STARTRX`, then `RXSTARTED`), and a poll can read the flags either side of that instant. Read in the other order,
    // a poll could miss ENDRX and still see RXSTARTED: the filling buffer would not have advanced, the free buffer
    // would be chosen from the old state and named for the transfer after the next, so the next switch would restart
    // the buffer just filled while the stream believed the other one was. Every frame after that is read from the wrong
    // buffer. Read this way, an RXSTARTED that is seen has its ENDRX raised before it, so the ENDRX read right after
    // finds it, and the buffer that ended is handed over and the filling buffer advanced before the free one is chosen.
    // The first RXSTARTED, of begin(), has no ENDRX before it.
    const bool started = regs_.take_rxstarted();
    uint32_t count_at_end = 0;
    size_t amount = 0;
    if (regs_.take_endrx(count_at_end, amount))
      stream_.buffer_ended(count_at_end, amount);
    if (started)
      regs_.set_next(stream_.buffer(stream_.next()), models::nrf52840::UARTE_RX_CHUNK);
    stream_.deliver_partial(settled, overrun);
    return stream_.read(out, capacity);
  }

  /// Bytes the receiver could not keep since begin() (UarteRxStream::lost()).
  [[nodiscard]] uint32_t lost() const { return stream_.lost(); }

 private:
  Regs &regs_;                              ///< The registers.
  models::nrf52840::UarteRxStream stream_;  ///< The buffers, the hand-over rules and the ring.
  models::nrf52840::RxdrdySettle settle_;   ///< Which counted bytes are in RAM.
};

}  // namespace kite::loader
