/// @file sim_device.cpp
/// @brief The simulated device (see the header).
/// @ingroup kite_sim

#include "sim/sim_device.h"

#include "loader/sha256.h"
#include "loader/start_rule.h"
#include "loader/state_record.h"
#include "models/nrf52840_802154.h"
#include "models/sx1262_gfsk.h"

#include <cstring>

namespace kite::sim {

namespace {

/// The `board` the simulated device reports, in the loader's `ready` as in the application's.
constexpr const char *BOARD_NAME = "sim";
/// The firmware version the simulated application reports before any update.
constexpr const char *SIM_APP_VERSION = "0.0.0-sim";
/// The version of the simulated loader.
constexpr const char *SIM_LOADER_VERSION = "0.0.0-sim-loader";
/// The longest the simulated loader takes to answer, in ms (`max_reply_ms`, spec §3.3): the simulator answers at once.
constexpr uint16_t LOADER_REPLY_MS = 1000;

/// The device capabilities of the simulated application: the nRF52840's, and `loader_entry`, because the simulated
/// device runs a loader in front of it (spec §3.3).
constexpr uint32_t DEVICE_CAPS = models::nrf52840::DEVICE_CAPS_BEHIND_LOADER;

/// Where the loader's state page sits on a board behind a loader.
constexpr uint32_t STATE_ORIGIN = 0x2F000;
/// Pages of application room in the simulated flash (the real board has more).
constexpr uint32_t APP_PAGES = 64;
/// The flash layout of the simulated board: the state page, then the application area.
constexpr loader::FlashLayout LAYOUT{STATE_ORIGIN, STATE_ORIGIN + loader::kPageBytes, APP_PAGES *loader::kPageBytes};

/// The bytes of the simulated application that the flash holds before any update: not a program, only what the hash
/// of the state record covers.
constexpr char SIM_APPLICATION[] = "kite-sim: the simulated application";

}  // namespace

SimDevice::SimDevice(bool loader_serves_uart) : flash_(STATE_ORIGIN, 1 + APP_PAGES) {
  links_[0].set_serves_loader(loader_serves_uart);
  provision_application_();
  clock_.set_after_event([this] {
    poll();
    if (stop_on_output_ && has_output())
      clock_.stop();
  });
  boot(bridle::ResetCause::POWER_ON);
}

void SimDevice::provision_application_() {
  constexpr size_t length = sizeof(SIM_APPLICATION) - 1;
  const auto *bytes = reinterpret_cast<const uint8_t *>(SIM_APPLICATION);
  loader::AppRecord record;
  record.body_bytes = length;
  record.proto_major = bridle::PROTO_MAJOR;
  record.proto_minor = bridle::PROTO_MINOR;
  record.version_len = static_cast<uint8_t>(std::strlen(SIM_APP_VERSION));
  std::memcpy(record.version, SIM_APP_VERSION, record.version_len);
  loader::Sha256 sha;
  sha.update(bytes, length);
  sha.finish(record.sha256);
  // Whole words, the rest left erased: the image is not a multiple of a word.
  uint8_t padded[(length + loader::kWordBytes - 1) / loader::kWordBytes * loader::kWordBytes];
  std::memset(padded, loader::kErasedByte, sizeof(padded));
  std::memcpy(padded, bytes, length);
  flash_.provision(LAYOUT.app_origin, padded, sizeof(padded));
  uint8_t state[loader::kRecordBytes];
  loader::encode_record(record, state);
  flash_.provision(LAYOUT.state_origin, state, sizeof(state));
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
  loader_.reset();
  loader_core_.reset();
  in_bootloader_ = false;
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
  loader::AppRecord record;
  const bool valid =
      loader::LoaderCore({SIM_LOADER_VERSION, BOARD_NAME, LOADER_REPLY_MS}, LAYOUT, flash_, cause).application(record);
  const bool wanted = loader_requested_;
  loader_requested_ = false;  // the loader reads the request and clears it, as it does the retained register
  if (loader::decide_start(wanted, valid) == loader::StartDecision::APPLICATION) {
    app_version_.assign(record.version, record.version_len);
    if (app_version_.empty())
      app_version_ = SIM_APP_VERSION;
    start_application_(cause);
  } else {
    start_loader_(cause);
  }
  poll();
}

void SimDevice::start_application_(bridle::ResetCause /*cause*/) {
  const core::DeviceInfo info{app_version_.c_str(), BOARD_NAME, models::nrf52840::CHIP, DEVICE_CAPS};
  core_ = std::make_unique<core::KiteCore>(info, platform_);
  core_->add_radio(radio_);
  core_->add_radio(gfsk_radio_);
  for (SimLink &link : links_)
    core_->add_link(link);
  core_->start();
}

void SimDevice::start_loader_(bridle::ResetCause cause) {
  loader_core_.emplace(loader::LoaderIdentity{SIM_LOADER_VERSION, BOARD_NAME, LOADER_REPLY_MS}, LAYOUT, flash_, cause);
  loader_ = std::make_unique<loader::Loader>(*loader_core_, links_[0]);
  loader_->start();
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
    if (loader_ != nullptr) {
      loader_->poll();
      if (loader_->start_application_due()) {
        boot(bridle::ResetCause::SOFT);  // the loader starts the application; its own reset cause is the chip's
        return;
      }
    }
    if (platform_.take_reset_request()) {
      boot(bridle::ResetCause::SOFT);
      return;  // boot() polled the new core
    }
    if (platform_.take_loader_request()) {
      loader_requested_ = true;  // kept across the reboot, like the retained register
      boot(bridle::ResetCause::SOFT);
      return;
    }
    if (platform_.take_bootloader_request()) {
      core_.reset();   // the bootloader speaks no Bridle
      radio_.reset();  // and nothing listens: the radios must not call into the core that is gone
      gfsk_radio_.reset();
      in_bootloader_ = true;
      platform_.reboot(bridle::ResetCause::SOFT);
      return;
    }
    if (progress() == before)
      return;
  }
}

}  // namespace kite::sim
