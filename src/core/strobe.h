#pragma once

/// @file strobe.h
/// @brief The strobe of spec §5: a timed burst of short frames ahead of the main frame, with a
/// countdown counter in each frame, issued one frame at a time.
/// @ingroup kite_core

#include "core/codec/messages.h"
#include "hal/platform_hal.h"
#include "hal/radio_hal.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace kite::core {

// === Limits of spec §5 ===

/// Most frames in a strobe.
static constexpr uint16_t STROBE_COUNT_MAX = 1024;
/// Longest strobe template, in bytes.
static constexpr uint8_t STROBE_TEMPLATE_MAX = 32;
/// Widest strobe counter, in bytes (the codec's counter is at most a `uint32_t`).
static constexpr uint8_t STROBE_COUNTER_WIDTH_MAX = 4;
/// Longest `count * period_ns`, in ns: 1.1 s.
static constexpr uint64_t STROBE_TRAIN_MAX_NS = 1100000000ULL;
/// Longest `tx` payload any profile allows: its length is one byte on the wire.
static constexpr size_t TX_PAYLOAD_MAX = 255;

/// @brief Sends a strobe followed by its main frame through a RadioHal, one frame per call.
///
/// **Schedule** (spec §5). With `T_main` the planned start of the main frame, strobe frame k of
/// `count` starts at `T_main - main_gap_ns - (count - 1 - k) * period_ns`. The times stay in
/// 64-bit ns, relative to `T_main`, until the last step rounds one of them to the 1 MHz clock, so
/// a period that is no whole number of µs does not drift over a train of hundreds of frames. Without a given `T_main`
/// it is the earliest time at which the first slot still meets the start-latency bound (spec §5: 1 ms).
///
/// **One frame at a time.** The radio holds one pending start, so the next frame is handed over
/// from the completion of the previous one (on_frame_done()), which the spec's period limit keeps
/// at least the ramp-up ahead of it. The first frame may lie up to 1.1 s ahead.
///
/// **Late slots.** A slot that cannot start at its planned time starts as early as the radio
/// allows, and is skipped when that is more than half a period late; the skips are counted
/// (late()). The counter comes from the start time actually asked for, so a late slot shows to the
/// receiver as a jump in the countdown. Skipping is computed, not looped, so a start after a long
/// delay costs the same as any other.
///
/// **What is sent when.** The clear-channel check goes with the first frame sent, whichever it is.
/// Strobe frames use the profile's default preamble and never return to receive by themselves;
/// the main frame carries the `tx`'s preamble and `then_rx`.
///
/// Owns copies of the template and the payload: the command's buffers do not outlive the call.
/// Not thread-safe; it runs under the core's critical section or in the radio's interrupt.
class Strobe {
 public:
  /// What on_frame_done() tells the caller.
  enum class Progress : uint8_t {
    SLOT_DONE,  ///< A strobe frame ended; the next frame is on its way.
    MAIN_DONE,  ///< The main frame ended; the strobe is over.
  };

  /// A strobe on @p hal, reading time from @p platform.
  Strobe(hal::RadioHal &hal, hal::PlatformHal &platform) : hal_(hal), platform_(platform) {}

  /// Starts a strobe and hands over its first frame.
  /// @param strobe the validated schedule (spec §5 limits hold).
  /// @param main the main frame: everything but `start_us`, which the strobe sets.
  /// @param t_main_start_us the `T_main` the host asked for (`at_time`), or nothing for the earliest.
  void start(const codec::Strobe &strobe, const hal::TxRequest &main, std::optional<uint32_t> t_main_start_us);

  /// True from start() until the main frame ended or cancel().
  [[nodiscard]] bool active() const { return phase_ != Phase::IDLE; }

  /// A frame handed to the radio ended. Must be called only while active().
  Progress on_frame_done();

  /// Forgets the rest of the strobe and the main frame (a busy channel, a fault, a reset).
  void cancel() { phase_ = Phase::IDLE; }

  /// Strobe frames that ended since start(); `tx_done.strobe_sent`.
  [[nodiscard]] uint16_t sent() const { return sent_; }
  /// Strobe slots skipped since start(); `tx_done.strobe_late`.
  [[nodiscard]] uint16_t late() const { return late_; }

 private:
  /// Which frame the radio has.
  enum class Phase : uint8_t {
    IDLE,  ///< Nothing in flight.
    SLOT,  ///< A strobe frame.
    MAIN,  ///< The main frame.
  };

  /// Hands the next strobe frame, or the main frame once the slots are used up, to the radio.
  void issue_next_();
  /// The nominal start of slot @p k in ns relative to `T_main` (negative: before it).
  [[nodiscard]] int64_t slot_rel_ns_(uint32_t k) const;
  /// Writes the countdown for a frame starting at @p start_us into the template.
  void patch_counter_(uint32_t start_us);

  hal::RadioHal &hal_;                       ///< Sends the frames.
  hal::PlatformHal &platform_;               ///< The clock.
  Phase phase_{Phase::IDLE};                 ///< What the radio has now.
  codec::Strobe plan_;                       ///< The schedule; its `frame` points at @ref template_.
  hal::TxRequest main_;                      ///< The main frame; its `psdu` points at @ref payload_.
  uint32_t t_main_start_us_{0};              ///< `T_main` on the `t_us` clock, µs.
  uint32_t next_slot_{0};                    ///< The slot to issue next, 0..count.
  bool cca_pending_{false};                  ///< The clear-channel check has not gone out with a frame yet.
  int8_t cca_threshold_dbm_{0};              ///< With @ref cca_pending_: the level at or above which nothing is sent.
  uint16_t sent_{0};                         ///< See sent().
  uint16_t late_{0};                         ///< See late().
  uint8_t template_[STROBE_TEMPLATE_MAX]{};  ///< The strobe frame, counter patched in place.
  uint8_t payload_[TX_PAYLOAD_MAX]{};        ///< The main frame's PSDU without FCS.
};

}  // namespace kite::core
