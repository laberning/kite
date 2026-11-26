#pragma once

/// @file bounded_wait.h
/// @brief A busy-wait for a condition with an upper bound on the `t_us` clock: the one primitive every port wait on
/// a register or a pin is built on, so that no wait can fail to end.
/// @ingroup kite_core

#include "core/time.h"

#include <cstdint>

namespace kite::core {

/// Waits until @p done() holds or @p limit_us have passed on the clock @p now_us(), polling both. The span is measured
/// as an elapsed time, so it is right across the wrap of the `t_us` clock; it is a template so that the host tests can
/// run it on a fake register and clock. The condition is looked at once more when the limit has passed, so a wait that
/// an interrupt held up beyond its limit, while the condition came true, still succeeds.
/// @return whether @p done() holds at the end. A port that gets `false` reports a fault (`on_radio_fault`, or a failed
/// hal::SpiBus::transfer()) and never waits again.
template<class Done, class Now> bool wait_for(Done done, uint32_t limit_us, Now now_us) {
  const uint32_t started_us = now_us();
  while (!done() && elapsed_us(started_us, now_us()) < limit_us) {
  }
  return done();
}

}  // namespace kite::core
