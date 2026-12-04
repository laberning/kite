#pragma once

/// @file fake_polled_uarte.h
/// @brief A model of the UARTE1 register seam of the loader's PolledReceiver in time: bytes that arrive back to back,
/// a hardware count, DMA writes with a delay, `ENDRX` with the count captured at it, the shortcut into the buffer
/// `RXD.PTR` names, `RXSTARTED`, and the loader's polls at a chosen period.
/// @ingroup kite_tests

#include "core/time.h"
#include "loader/polled_receiver.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace kite::test {

/// @brief The registers PolledReceiver uses, stepped one µs at a time, and the loop that polls them.
///
/// From the product specification: every received byte raises `RXDRDY` (the count) when its last bit arrives and is
/// written to the buffer `write_delay_us` later; the last write of a buffer raises `ENDRX`, the count is captured, and
/// the receiver continues into the buffer `RXD.PTR` held at that instant (shortcut `ENDRX -> STARTRX`) and raises
/// `RXSTARTED`. Events are flags, not counts: two `ENDRX` before one poll look like one, with the later capture. A byte
/// the host sends is kept unless the test marks it with drop_last_queued_byte() (counted and never stored, as an
/// overrun does). Unlike the interrupt model there is no handler latency: a poll is the handler.
class FakePolledUarte {
 public:
  /// The timing of one run.
  struct Timing {
    uint32_t char_us{10};        ///< One character time on the line (10 µs at 1 Mbaud).
    uint32_t write_delay_us{4};  ///< From a byte's `RXDRDY` to its write to RAM; below char_us.
    uint32_t poll_period_us{7};  ///< Between two polls of the loader's loop.
    uint32_t stall_from_us{0};   ///< The loop does not poll from this time...
    uint32_t stall_until_us{0};  ///< ... until this one (equal: no stall).
    uint32_t read_gap_us{0};     ///< The time the chip runs on between a poll's read of `ENDRX` and its read of
                                 ///< `RXSTARTED`: the CPU needs a few cycles per register read, and the two events of a
                                 ///< buffer switch are raised within one or two of them.
  };

  /// A model with @p timing; the receiver starts at time 0.
  explicit FakePolledUarte(const Timing &timing) : timing_(timing), rx_(regs_, timing.char_us) {
    regs_.owner = this;
    rx_.begin();
  }

  /// The host sends @p bytes back to back, the first one's last bit arriving at @p first_arrival_us.
  void send(const std::vector<uint8_t> &bytes, uint32_t first_arrival_us) {
    uint32_t t = first_arrival_us;
    for (const uint8_t b : bytes) {
      arrivals_.push_back({t, b, false});
      t += timing_.char_us;
    }
  }
  /// The byte queued last is counted and never stored.
  void drop_last_queued_byte() { arrivals_.back().drop = true; }

  /// Steps to time @p until_us (exclusive).
  void run_until(uint32_t until_us) {
    for (; now_ < until_us; now_++)
      step_();
  }

  /// Everything the polls returned, in order.
  [[nodiscard]] const std::vector<uint8_t> &received() const { return received_; }
  /// Bytes the receiver counted as lost.
  [[nodiscard]] uint32_t lost() const { return rx_.lost(); }
  /// The current time.
  [[nodiscard]] uint32_t now() const { return now_; }

 private:
  /// The register seam; every call reaches back into the model.
  struct Regs {
    FakePolledUarte *owner{nullptr};  ///< The model.
    /// Points the DMA at the first buffer and raises the first `RXSTARTED`.
    void start(uint8_t *first, size_t) {
      owner->dma_ = first;
      owner->ptr_ = first;
      owner->rxstarted_ = true;  // the first STARTRX
    }
    /// Writes `RXD.PTR` for the transfer the shortcut starts next.
    void set_next(uint8_t *buffer, size_t) { owner->ptr_ = buffer; }
    /// The hardware byte count.
    uint32_t read_count() { return owner->count_; }
    uint32_t now_us() { return owner->now_; }
    bool take_overrun() { return take(owner->overrun_); }
    bool take_endrx(uint32_t &count_at_end, size_t &amount) {
      const bool raised = take(owner->endrx_);
      owner->hardware_runs_on_(owner->timing_.read_gap_us);  // whichever flag is read second comes after this
      if (!raised)
        return false;
      count_at_end = owner->count_at_end_;
      amount = models::nrf52840::UARTE_RX_CHUNK;
      return true;
    }
    /// Takes `EVENTS_RXSTARTED`.
    bool take_rxstarted() {
      const bool raised = take(owner->rxstarted_);
      owner->hardware_runs_on_(owner->timing_.read_gap_us);  // ENDRX, or the rest of the poll, comes after this
      return raised;
    }
    /// Reads and clears @p flag.
    static bool take(bool &flag) {
      const bool was = flag;
      flag = false;
      return was;
    }
  };

  /// A byte the host sends.
  struct Arrival {
    uint32_t at_us;  ///< Time of its last bit.
    uint8_t value;   ///< The byte.
    bool drop;       ///< Counted, never stored.
  };
  /// A byte on its way to RAM.
  struct Write {
    uint32_t at_us;  ///< When the DMA writes it.
    uint8_t value;   ///< The byte.
  };

  /// Advances the model by one µs: the hardware, then a poll if one is due.
  void step_() {
    hardware_();
    const bool stalled = now_ >= timing_.stall_from_us && now_ < timing_.stall_until_us;
    if (!stalled && now_ % timing_.poll_period_us == 0) {
      uint8_t out[64];
      for (size_t n; (n = rx_.read(out, sizeof(out))) != 0;)
        received_.insert(received_.end(), out, out + n);
    }
  }

  /// Lets the hardware run @p us µs further while a poll is in the middle of its register reads.
  void hardware_runs_on_(uint32_t us) {
    for (uint32_t i = 0; i < us; i++) {
      now_++;
      hardware_();
    }
  }

  /// The hardware's work at time now_: arrivals, then DMA writes with their events. Runs once per instant.
  void hardware_() {
    if (hardware_done_ && now_ <= hardware_at_)
      return;
    hardware_done_ = true;
    hardware_at_ = now_;
    while (!arrivals_.empty() && arrivals_.front().at_us == now_) {
      count_++;
      if (arrivals_.front().drop)
        overrun_ = true;
      else
        writes_.push_back({now_ + timing_.write_delay_us, arrivals_.front().value});
      arrivals_.pop_front();
    }
    while (!writes_.empty() && writes_.front().at_us <= now_) {
      dma_[dma_pos_++] = writes_.front().value;
      writes_.pop_front();
      if (dma_pos_ == models::nrf52840::UARTE_RX_CHUNK) {
        count_at_end_ = count_;  // captured by PPI at ENDRX
        endrx_ = true;
        dma_ = ptr_;  // STARTRX takes the pointer as it is now, whether or not it was renewed
        dma_pos_ = 0;
        rxstarted_ = true;
      }
    }
  }

  Timing timing_;                    ///< This run's timing.
  Regs regs_;                        ///< The seam handed to the receiver.
  loader::PolledReceiver<Regs> rx_;  ///< The unit under test.
  bool hardware_done_{false};        ///< hardware_() has run at least once.
  uint32_t hardware_at_{0};          ///< The instant it last ran at.
  uint32_t now_{0};                  ///< The model's time, in µs.
  uint32_t count_{0};                ///< The hardware byte count.
  uint32_t count_at_end_{0};         ///< The count captured at the last `ENDRX`.
  std::deque<Arrival> arrivals_;     ///< Bytes the host has yet to send.
  std::deque<Write> writes_;         ///< Bytes counted and waiting for the DMA write.
  uint8_t *dma_{nullptr};            ///< The buffer the DMA writes into.
  uint8_t *ptr_{nullptr};            ///< `RXD.PTR`.
  size_t dma_pos_{0};                ///< Bytes written to the DMA buffer.
  bool overrun_{false};              ///< `ERRORSRC.OVERRUN`.
  bool endrx_{false};                ///< `EVENTS_ENDRX`.
  bool rxstarted_{false};            ///< `EVENTS_RXSTARTED`.
  std::vector<uint8_t> received_;    ///< What the polls returned.
};

}  // namespace kite::test
