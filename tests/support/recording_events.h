#pragma once

/// @file recording_events.h
/// @brief A hal::CoreEvents that records every event a radio port reports, with a hook that runs inside
/// the frame-end callback so a test can see what the port had done by then.
/// @ingroup kite_tests

#include "hal/core_events.h"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace kite::test {

/// @brief The core's side as a recorder.
class RecordingEvents : public hal::CoreEvents {
 public:
  /// One received frame, copied.
  struct Received {
    uint32_t t_us;               ///< Sync word end.
    uint32_t freq_hz;            ///< Frequency.
    std::vector<uint8_t> bytes;  ///< The frame's bytes.
    int8_t rssi_dbm;             ///< Level.
    bridle::FcsState fcs;        ///< FCS state.
    uint32_t end_us;             ///< The end signal's time, when @ref has_end.
    bool has_end;                ///< The port timestamped the end.
  };

  void on_preamble(uint8_t, uint32_t t_us) override { preambles.push_back(t_us); }
  void on_frame_start(uint8_t, uint32_t t_us, uint32_t end_deadline_us, uint8_t psdu_len) override {
    starts.emplace_back(t_us, end_deadline_us);
    start_lengths.push_back(psdu_len);
  }
  void on_frame_end(uint8_t, const hal::RxFrame &f) override {
    ends.push_back(
        {f.t_sync_us, f.freq_hz, std::vector<uint8_t>(f.psdu, f.psdu + f.len), f.rssi_dbm, f.fcs, f.end_us, f.has_end});
    if (during_frame_end)
      during_frame_end();
  }
  void on_frame_lost(uint8_t, uint32_t t_us) override { lost.push_back(t_us); }
  void on_rx_abort(uint8_t, uint32_t, uint8_t) override {}
  void on_tx_frame_done(uint8_t, uint32_t start_us, uint32_t end_us) override { done.emplace_back(start_us, end_us); }
  void on_tx_busy(uint8_t, int8_t energy_dbm) override { busy.push_back(energy_dbm); }
  void on_rssi(uint8_t, int8_t dbm) override { readings.push_back(dbm); }
  void on_radio_fault(uint8_t, uint16_t code) override { faults.push_back(code); }

  std::vector<uint32_t> preambles;                    ///< on_preamble times.
  std::vector<std::pair<uint32_t, uint32_t>> starts;  ///< on_frame_start: sync end, end deadline.
  std::vector<uint8_t> start_lengths;                 ///< on_frame_start: the PHR length passed.
  std::vector<uint32_t> lost;                         ///< on_frame_lost times.
  std::vector<Received> ends;                         ///< Frames delivered.
  std::vector<std::pair<uint32_t, uint32_t>> done;    ///< on_tx_frame_done: start, end.
  std::vector<int8_t> busy;                           ///< on_tx_busy levels.
  std::vector<int8_t> readings;                       ///< on_rssi levels.
  std::vector<uint16_t> faults;                       ///< on_radio_fault codes.
  std::function<void()> during_frame_end;             ///< Runs inside on_frame_end, after it was recorded.
};

}  // namespace kite::test
