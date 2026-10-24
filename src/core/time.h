#pragma once

/// @file time.h
/// @brief Wrap-safe arithmetic on the co-processor's `t_us` clock, and ns <-> µs rounding.
///
/// `t_us` is a 32-bit counter at 1 MHz that wraps after about 71.6 minutes (spec §2.2), so two
/// readings are compared by their difference, never by `<`. That is only meaningful for readings
/// less than 2^31 µs (about 35.8 minutes) apart, which every use in Kite satisfies.
/// @ingroup kite_core

#include <cstdint>

namespace kite::core {

/// A reading of the `t_us` clock, in µs; wraps at 2^32.
using TimeUs = uint32_t;

/// Nanoseconds per microsecond.
static constexpr int64_t NS_PER_US = 1000;

/// µs from @p from to @p to, for @p to at or after @p from; correct across the wrap.
constexpr uint32_t elapsed_us(TimeUs from, TimeUs to) { return to - from; }

/// @p a minus @p b as a signed span: negative when @p a is earlier. Correct across the wrap.
constexpr int32_t signed_diff_us(TimeUs a, TimeUs b) { return static_cast<int32_t>(a - b); }

/// True when @p a is strictly earlier than @p b.
constexpr bool is_before(TimeUs a, TimeUs b) { return signed_diff_us(a, b) < 0; }

/// True when @p a is @p b or later.
constexpr bool is_at_or_after(TimeUs a, TimeUs b) { return signed_diff_us(a, b) >= 0; }

/// @p t plus @p delta_us (which may be negative), wrapping.
constexpr TimeUs add_us(TimeUs t, int64_t delta_us) { return static_cast<TimeUs>(static_cast<int64_t>(t) + delta_us); }

/// @p a divided by @p b (positive), rounded toward negative infinity. C++ division truncates toward
/// zero, which would round negative values the wrong way.
constexpr int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/// @p ns in µs, rounded to the nearest (halves up), also for negative values. Strobe slot times
/// stay in ns until this final rounding so a period that is no whole number of µs does not drift over a
/// train of hundreds of frames.
constexpr int64_t ns_to_us_rounded(int64_t ns) { return floor_div(ns + (NS_PER_US / 2), NS_PER_US); }

/// @p us in ns.
constexpr int64_t us_to_ns(int64_t us) { return us * NS_PER_US; }

}  // namespace kite::core
