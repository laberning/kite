/// @file sim_platform.cpp
/// @brief The simulated platform (see the header).
/// @ingroup kite_sim

#include "sim/sim_platform.h"

#include "core/time.h"

namespace kite::sim {

void SimPlatform::call_at(uint32_t at_us, hal::AlarmFn fn, void *context) {
  cancel_call();  // a new call replaces the previous one
  const int32_t ahead_us = core::signed_diff_us(at_us, now_us());
  // A time that has passed runs at once (at the current time), as PlatformHal::call_at promises.
  const uint64_t due = clock_.now_us() + static_cast<uint64_t>(ahead_us > 0 ? ahead_us : 0);
  alarm_ = clock_.at(due, [this, fn, context] {
    alarm_ = 0;
    fn(context);
  });
}

void SimPlatform::cancel_call() {
  if (alarm_ != 0)
    clock_.cancel(alarm_);
  alarm_ = 0;
}

void SimPlatform::reboot(bridle::ResetCause cause) {
  cancel_call();
  boot_us_ = clock_.now_us();
  reset_cause_ = cause;
  reset_requested_ = false;
  bootloader_requested_ = false;
  loader_requested_ = false;
}

bool SimPlatform::take_reset_request() {
  const bool requested = reset_requested_;
  reset_requested_ = false;
  return requested;
}

bool SimPlatform::take_loader_request() {
  const bool requested = loader_requested_;
  loader_requested_ = false;
  return requested;
}

bool SimPlatform::take_bootloader_request() {
  const bool requested = bootloader_requested_;
  bootloader_requested_ = false;
  return requested;
}

}  // namespace kite::sim
