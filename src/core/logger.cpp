/// @file logger.cpp
/// @brief Debug text (see the header).
/// @ingroup kite_core

#include "core/logger.h"

#include <cstdarg>
#include <cstdio>

namespace kite::core {

void Logger::log(bridle::LogLevel level, const char *format, ...) {
  if (!enabled(level, event_mask_))
    return;
  char text[LOG_TEXT_MAX + 1];
  va_list args;
  va_start(args, format);
  // The analyzer does not see va_start through the format attribute; args is initialised.
  // NOLINTNEXTLINE(clang-analyzer-valist.Uninitialized)
  const int n = vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  if (n <= 0)
    return;
  const size_t len = static_cast<size_t>(n) < LOG_TEXT_MAX ? static_cast<size_t>(n) : LOG_TEXT_MAX;
  uint8_t bytes[LOG_TEXT_MAX];
  for (size_t i = 0; i < len; i++)
    bytes[i] = static_cast<uint8_t>(text[i]);
  codec::Log fields;
  fields.level = static_cast<uint8_t>(level);
  fields.text = bytes;
  fields.text_len = static_cast<uint8_t>(len);
  queue_.event(bridle::MsgType::LOG, fields);
}

}  // namespace kite::core
