#pragma once

/// @file critical_section.h
/// @brief RAII wrapper for the platform's interrupt masking, so a command handler cannot leave it
/// masked on any return path.
/// @ingroup kite_core

#include "hal/platform_hal.h"

#include <cstdint>

namespace kite::core {

/// @brief Masks the radio and alarm interrupts for its lifetime (ADR 0005).
///
/// Every command handler and every main-loop write to shared core state runs inside one, and keeps
/// it short: a strobe slot leaves about 600 µs of slack in a 1000 µs period, and the budget per
/// section is 100 µs. Nothing inside may block or wait.
class CriticalSection {
 public:
  /// Enters the section on @p platform.
  explicit CriticalSection(hal::PlatformHal &platform) : platform_(platform), token_(platform.enter_critical()) {}
  CriticalSection(const CriticalSection &) = delete;
  CriticalSection &operator=(const CriticalSection &) = delete;
  /// Leaves the section, restoring the interrupt state it found.
  ~CriticalSection() { platform_.exit_critical(token_); }

 private:
  hal::PlatformHal &platform_;  ///< The platform whose interrupts are masked.
  uint32_t token_;              ///< State to restore on exit, from PlatformHal::enter_critical().
};

}  // namespace kite::core
