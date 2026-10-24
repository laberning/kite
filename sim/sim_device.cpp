/// @file sim_device.cpp
/// @brief The simulated device (see the header).
/// @ingroup kite_sim

#include "sim/sim_device.h"

#include "models/nrf52840_802154.h"
#include "models/sx1262_gfsk.h"

namespace kite::sim {

namespace {

/// What the simulated device reports in `ready`: the capabilities and chip id of the nRF52840 model,
/// and a firmware version that names the simulator.
const core::DeviceInfo DEVICE_INFO{"0.0.0-sim", "sim", models::nrf52840::CHIP_ID, models::nrf52840::DEVICE_CAPS};

}  // namespace

SimDevice::SimDevice() {
  clock_.set_after_event([this] {
    poll();
    if (stop_on_output_ && has_output())
      clock_.stop();
  });
  boot(bridle::ResetCause::POWER_ON);
}

bool SimDevice::has_output() const {
  for (const SimLink &link : links_) {
    if (link.has_output())
      return true;
  }
  return false;
}

void SimDevice::boot(bridle::ResetCause cause) {
  boots_++;
  core_.reset();  // its timers and radio hooks go before the platform forgets its alarm
  platform_.reboot(cause);
  for (SimLink &link : links_) {
    if (cause == bridle::ResetCause::SOFT) {
      link.reboot();  // the ack that came first has been written and is on its way to the host
    } else {
      link.reset();
    }
  }
  radio_.reset();
  gfsk_radio_.reset();
  core_ = std::make_unique<core::KiteCore>(DEVICE_INFO, platform_);
  core_->add_radio(radio_);
  core_->add_radio(gfsk_radio_);
  for (SimLink &link : links_)
    core_->add_link(link);
  core_->start();
  poll();
}

uint64_t SimDevice::progress() const {
  uint64_t total = 0;
  for (const SimLink &link : links_)
    total += link.bytes_written() + (link.unread() == 0 ? 0 : 1) + link.unread() * 1000003ULL;
  return total;
}

void SimDevice::poll() {
  // A pass that changes nothing ends the loop; the cap only guards against a core that never settles.
  constexpr int MAX_PASSES = 4096;
  for (int pass = 0; pass < MAX_PASSES; pass++) {
    const uint64_t before = progress();
    if (core_ != nullptr)
      core_->poll();
    if (platform_.take_reset_request()) {
      boot(bridle::ResetCause::SOFT);
      return;  // boot() polled the new core
    }
    if (platform_.take_bootloader_request()) {
      core_.reset();   // the bootloader speaks no Bridle
      radio_.reset();  // and nothing listens: the radios must not call into the core that is gone
      gfsk_radio_.reset();
      platform_.reboot(bridle::ResetCause::SOFT);
      return;
    }
    if (progress() == before)
      return;
  }
}

}  // namespace kite::sim
