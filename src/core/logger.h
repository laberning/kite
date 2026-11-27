#pragma once

/// @file logger.h
/// @brief Debug text for the host (`log` events, spec §3.2): diagnostic only, compiled to a level,
/// gated by `event_mask` bit 3, and the first thing the event queue drops.
/// @ingroup kite_core

#include "bridle_protocol.h"
#include "core/event_queue.h"

#include <cstdint>

/// The most verbose level this build sends: 1 error, 2 warn, 3 info, 4 debug (`bridle::LogLevel`).
/// Release builds keep the default, so a host that enables `log` still receives only errors and
/// warnings (spec §3.2); development builds define it as 4.
#ifndef KITE_LOG_LEVEL
#define KITE_LOG_LEVEL 2
#endif

namespace kite::core {

/// Longest `log` text, in bytes, without a terminator.
static constexpr size_t LOG_TEXT_MAX = 80;

/// @brief Formats and queues `log` events. Nothing may depend on one being delivered.
class Logger {
 public:
  /// Logs into @p queue whenever bit 3 of @p event_mask is set (read at each call).
  Logger(EventQueue &queue, const uint8_t &event_mask) : queue_(queue), event_mask_(event_mask) {}

  /// True when a message of @p level is sent given @p mask: the build's level allows it and the
  /// host enabled `log`.
  static bool enabled(bridle::LogLevel level, uint8_t mask) {
    return static_cast<int>(level) <= KITE_LOG_LEVEL && (mask & bridle::event_mask::LOG) != 0;
  }

  /// Queues a `log` event with printf-formatted text, truncated to LOG_TEXT_MAX; does nothing when
  /// not enabled().
  void log(bridle::LogLevel level, const char *format, ...) __attribute__((format(printf, 3, 4)));

 private:
  EventQueue &queue_;          ///< Where the events go.
  const uint8_t &event_mask_;  ///< The device's `event_mask`.
};

}  // namespace kite::core
