#pragma once

/// @file sim_radio.h
/// @brief The simulated nRF52840 802.15.4 radio: RadioHal on a SimAir, with the model's ramp-up,
/// the SFD filter, the hardware FCS check, RSSI and clear-channel energy read from the air.
/// @ingroup kite_sim

#include "core/profile_802154.h"
#include "sim/sim_radio_base.h"

#include <cstdint>

namespace kite::sim {

/// @brief The 802.15.4 radio of the simulated device.
///
/// It advertises `models::nrf52840::radio_info()`, the descriptor of the hardware, and takes its
/// timing from it (`ramp_up_us`), so the core sees the same radio as on the chip.
///
/// **Receiving.** After receive() the radio listens once `ramp_up_us` has passed. It locks onto a
/// frame when it has listened on the frame's frequency for `RX_SYNC_LEAD_US` before the SFD ended,
/// has the frame's SFD,
/// and is not already locked; that is `on_frame_start`. It delivers the frame at its end with the
/// FCS checked by the "hardware" (CoreEvents::on_frame_end), unless the frame was truncated (the
/// PHR announced more than was sent: the chip never sees the end and the core's timeout aborts).
/// A frame that another overlapped arrives with its bytes garbled.
///
/// **Transmitting** is SimRadioBase's: the channel is checked at `start_us - ramp_up_us`, and the
/// frame goes out with the FCS the chip appends.
class SimRadio final : public SimRadioBase {
 public:
  /// A radio on @p air whose events run on @p clock, identified on the air as @p air_id (0 or more).
  SimRadio(SimClock &clock, SimAir &air, int air_id);

  // === hal::RadioHal ===
  void set_profile(bridle::PhyProfile profile) override;
  void set_sfd(uint8_t sfd) override { sfd_ = sfd; }
  /// Any nonzero @p mask makes the next frame go out with a wrong FCS (a bad FCS is all a check needs).
  void set_test_fcs_xor(uint16_t mask) override { fcs_xor_ = mask; }

  /// Returns the radio to its state after power-up: idle, the standard SFD, 0 dBm, nothing pending.
  void reset() override;

  // === SimAir::Receiver ===
  void on_air_sync(const SimAir::Frame &frame) override;
  void on_air_end(const SimAir::Frame &frame, bool collided) override;

 private:
  int8_t apply_tx_power_(int requested_dbm) override;
  void begin_tx_(const std::shared_ptr<const PendingTx> &tx) override;

  uint8_t sfd_{core::ieee802154::DEFAULT_SFD};  ///< The SFD it looks for and sends; the 802.15.4 default until set.
  uint16_t fcs_xor_{0};                         ///< The mask of the next frame's FCS (set_test_fcs_xor()); 0 = none.
};

}  // namespace kite::sim
