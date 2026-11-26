#pragma once

/// @file fake_uarte.h
/// @brief A model of the UARTE1 receive path in time, for the host tests of models::nrf52840::UarteRxStream: bytes
/// that arrive at chosen instants, a hardware count of them, DMA writes that follow the count by a chosen delay,
/// `ENDRX` and `RXSTARTED` events with a chosen interrupt latency, and the main loop's passes at a chosen period.
/// @ingroup kite_tests

#include "core/time.h"
#include "models/nrf52840_uarte_rx.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace kite::test {

/// @brief The receive path as hardware and firmware run it, stepped one µs at a time.
///
/// What it models, from the product specification: every received byte raises `RXDRDY` (the count) when its last bit
/// arrives and is written to the buffer `write_delay_us` later; the buffer's last write raises `ENDRX` and the
/// hardware captures the count at that instant, then continues into the buffer `RXD.PTR` named (shortcut
/// `ENDRX -> STARTRX`) and raises `RXSTARTED`; the interrupt handler runs `interrupt_latency_us` after an event and
/// does what UarteLink::handle_interrupt_() does. The main loop calls what UarteLink::read() calls every
/// `loop_period_us`, at an offset of `loop_phase_us`. A byte the host sends is never dropped by the model, except one
/// the test marks with drop_next_byte(): counted by `RXDRDY` and never stored, as an overrun does.
class FakeUarte {
 public:
  /// The timing of one run.
  struct Timing {
    uint32_t char_us{10};              ///< One character time on the line (10 µs at 1 Mbaud).
    uint32_t write_delay_us{0};        ///< From a byte's `RXDRDY` to its write to RAM; strictly less than char_us (the
                                       ///< model's assumption, see UarteRxStream).
    uint32_t interrupt_latency_us{0};  ///< From an event to its handler running (a critical section adds to it).
    uint32_t loop_period_us{7};        ///< Between two passes of the main loop.
    uint32_t loop_phase_us{0};         ///< The time of the first pass.
    uint32_t main_stall_from_us{0};    ///< The main loop does not run from this time...
    uint32_t main_stall_until_us{0};   ///< ... until this one (equal: no stall).
  };

  /// A model with @p timing, the receiver started at time 0 on buffer 0.
  explicit FakeUarte(const Timing &timing) : timing_(timing), settle_(timing.char_us) {
    stream_.begin(0);
    settle_.reset(0, 0);
    rxstarted_due_ = timing_.interrupt_latency_us;  // the first STARTRX raised RXSTARTED at time 0
    rxstarted_pending_ = true;
  }

  /// The host sends @p bytes back to back, the first one's last bit arriving at @p first_arrival_us (the following
  /// ones a character time apart). Call in order of arrival.
  void send(const std::vector<uint8_t> &bytes, uint32_t first_arrival_us) {
    uint32_t t = first_arrival_us;
    for (const uint8_t b : bytes) {
      arrivals_.push_back({t, b, false});
      t += timing_.char_us;
    }
  }
  /// The byte sent next (the one at the back of the queue) is counted and never stored.
  void drop_last_queued_byte() { arrivals_.back().drop = true; }

  /// Steps to time @p until_us (exclusive), one µs at a time.
  void run_until(uint32_t until_us) {
    for (; now_ < until_us; now_++)
      step_();
  }

  /// One byte the main loop obtained and when.
  struct Delivered {
    uint8_t value;   ///< The byte.
    uint32_t at_us;  ///< The time of the pass that returned it.
  };
  /// Everything read() returned, in order.
  [[nodiscard]] const std::vector<Delivered> &delivered() const { return delivered_; }
  /// The values only.
  [[nodiscard]] std::vector<uint8_t> values() const {
    std::vector<uint8_t> out;
    for (const Delivered &d : delivered_)
      out.push_back(d.value);
    return out;
  }
  /// The unit under test.
  [[nodiscard]] const models::nrf52840::UarteRxStream &stream() const { return stream_; }
  /// True if a buffer ended before the handler of the `RXSTARTED` before it had set `RXD.PTR`: the run is invalid.
  [[nodiscard]] bool handler_too_late() const { return handler_too_late_; }
  /// The current time.
  [[nodiscard]] uint32_t now() const { return now_; }
  /// Bytes the hardware has counted.
  [[nodiscard]] uint32_t count() const { return count_; }
  /// How many times a main-loop pass found the overrun flag set (`ERRORSRC.OVERRUN` as UarteLink counts it: a lower
  /// bound of the overruns, since one flag stands for any number between two passes).
  [[nodiscard]] uint32_t overrun_flags() const { return overrun_flags_; }

 private:
  /// A byte the host sends: when its last bit arrives, its value, and whether the hardware loses it.
  struct Arrival {
    uint32_t at_us;  ///< Time of the last bit.
    uint8_t value;   ///< The byte.
    bool drop;       ///< Counted, never stored.
  };
  /// A byte on its way to RAM.
  struct Write {
    uint32_t at_us;  ///< When the DMA writes it.
    uint8_t value;   ///< The byte.
  };

  /// Advances the model by one µs: arrivals, DMA writes, the interrupt, the main loop's pass.
  void step_() {
    // Hardware: arrivals, then writes, then (at the same instant) the interrupt and the main loop, in that order of
    // priority. The order between the interrupt and the main loop is what a test sweeps with the phases.
    while (!arrivals_.empty() && arrivals_.front().at_us == now_) {
      count_++;
      if (arrivals_.front().drop)
        overrun_flag_ = true;  // ERRORSRC.OVERRUN is set with the byte that is lost
      else
        writes_.push_back({now_ + timing_.write_delay_us, arrivals_.front().value});
      arrivals_.pop_front();
    }
    while (!writes_.empty() && writes_.front().at_us <= now_) {
      dma_write_(writes_.front().value);
      writes_.pop_front();
    }
    if (endrx_pending_ && now_ >= endrx_due_) {
      stream_.buffer_ended(count_at_end_, models::nrf52840::UARTE_RX_CHUNK);
      endrx_pending_ = false;
    }
    if (rxstarted_pending_ && now_ >= rxstarted_due_) {
      dma_next_ = static_cast<int>(stream_.next());
      rxstarted_pending_ = false;
    }
    const bool stalled = now_ >= timing_.main_stall_from_us && now_ < timing_.main_stall_until_us;
    if (!stalled && now_ >= timing_.loop_phase_us && (now_ - timing_.loop_phase_us) % timing_.loop_period_us == 0)
      main_pass_();
  }

  /// The DMA writes @p value into the buffer it is filling, and ends the buffer when it is full.
  void dma_write_(uint8_t value) {
    stream_.buffer(static_cast<size_t>(dma_buffer_))[dma_pos_++] = value;
    if (dma_pos_ == models::nrf52840::UARTE_RX_CHUNK) {
      // ENDRX: the count is captured now; STARTRX continues into the buffer RXD.PTR names. The handler must have set
      // it by now (a buffer's time is 64 characters).
      count_at_end_ = count_;
      endrx_pending_ = true;
      endrx_due_ = now_ + timing_.interrupt_latency_us;
      if (dma_next_ < 0) {
        handler_too_late_ = true;  // the test chose a latency beyond a buffer's time
        dma_next_ = dma_buffer_ ^ 1;
      }
      dma_buffer_ = dma_next_;
      dma_next_ = -1;
      dma_pos_ = 0;
      rxstarted_pending_ = true;
      rxstarted_due_ = now_ + timing_.interrupt_latency_us;
    }
  }

  /// What UarteLink::read() does, on the model.
  void main_pass_() {
    // The error flags are read before the settled count is used: a flag for a byte that count includes is set by then.
    const bool overrun = overrun_flag_;
    overrun_flag_ = false;
    overrun_flags_ += overrun ? 1U : 0U;
    const uint32_t settled = settle_.update(count_, now_);
    stream_.deliver_partial(settled, overrun);
    uint8_t out[64];
    for (size_t n; (n = stream_.read(out, sizeof(out))) != 0;) {
      for (size_t i = 0; i < n; i++)
        delivered_.push_back({out[i], now_});
    }
  }

  Timing timing_;                           ///< This run's timing.
  models::nrf52840::UarteRxStream stream_;  ///< The unit under test.
  models::nrf52840::RxdrdySettle settle_;   ///< The settle rule under test.
  uint32_t now_{0};                         ///< The model's time, in µs.
  uint32_t count_{0};                       ///< The hardware byte count (`RXDRDY` events).
  std::deque<Arrival> arrivals_;            ///< Bytes the host has yet to send.
  std::deque<Write> writes_;                ///< Bytes counted and waiting for the DMA write.
  int dma_buffer_{0};                       ///< The buffer the DMA writes into.
  int dma_next_{-1};           ///< The buffer `RXD.PTR` names for the next transfer; -1 until `RXSTARTED` is handled.
  size_t dma_pos_{0};          ///< Bytes written to the DMA buffer.
  bool overrun_flag_{false};   ///< `ERRORSRC.OVERRUN` is set and the main loop has not read it yet.
  uint32_t overrun_flags_{0};  ///< Passes that found the flag set (see overrun_flags()).
  bool handler_too_late_{false};      ///< See handler_too_late().
  bool endrx_pending_{false};         ///< `ENDRX` is waiting for its handler.
  uint32_t endrx_due_{0};             ///< When the handler of `ENDRX` runs.
  uint32_t count_at_end_{0};          ///< The count captured at `ENDRX`.
  bool rxstarted_pending_{false};     ///< `RXSTARTED` is waiting for its handler.
  uint32_t rxstarted_due_{0};         ///< When the handler of `RXSTARTED` runs.
  std::vector<Delivered> delivered_;  ///< What the main loop obtained.
};

}  // namespace kite::test
