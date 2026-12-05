#pragma once

/// @file usb_link.h
/// @brief The Bridle USB binding (spec §2.1): the core's USB CDC-ACM port as a non-blocking link.
/// @ingroup kite_ports

#include "hal/link_hal.h"

namespace kite::ports::nrf52840 {

/// @brief A LinkHal over the Adafruit core's `Serial`, the TinyUSB CDC-ACM port.
///
/// The line coding (baud rate, parity) a host sets is ignored, as spec §2.1 says. write() offers
/// the port no more than its transmit FIFO has room for, because the port's own write() waits for
/// room while a host is connected, and a host that stops reading (spec §11 C4, C8 do that on
/// purpose) would then hang the main loop. Without a host that has the port
/// open (DTR low) write() takes nothing and returns 0, so what the core has staged, the `ready` of a
/// boot first of all, waits for the host, and the events queue up as the core's drop rules say.
///
/// The host closing the port drops DTR and RTS together, which take_closed() reports (spec §2.1). DTR low with RTS
/// still high is a host that keeps the port open but has stopped reading (the conformance runner's hold, checks C4
/// and C8): write() takes nothing, and the claim stays.
///
/// The caller starts the port with `Serial.begin()` before the first read() or write(), and calls
/// read() every pass of the main loop, which is what follows DTR and RTS.
class UsbLink final : public hal::LinkHal {
 public:
  /// How long the host must have had the port open (DTR high) before write() takes a byte, in ms.
  static constexpr uint32_t OPEN_SETTLE_MS = 300;

  size_t read(uint8_t *buffer, size_t capacity) override;
  size_t write(const uint8_t *data, size_t length) override;
  /// True once each time a host has had the port open for OPEN_SETTLE_MS (DTR high that long without
  /// a break); the core then stages the boot `ready` again for a host that has not spoken yet.
  bool take_opened() override;
  /// True once each time a port that was open is closed (DTR and RTS both low); the core then releases the host link
  /// if this was it.
  bool take_closed() override;
  /// True when the host has taken every byte write() accepted: the port's transmit FIFO is empty and the CDC bulk
  /// IN endpoint has no transfer in flight. A transfer is in flight from the moment the stack hands the bytes to
  /// the USB hardware until the host has polled them (TinyUSB's `usbd_edpt_busy()`), and a reset in that time
  /// discards them, so an empty FIFO alone is not "sent". The build needs the FIFO size (`CFG_TUD_CDC_TX_BUFSIZE`).
  [[nodiscard]] bool tx_idle() const override;
  /// OPEN_SETTLE_MS: write() takes nothing until a host has had the port open that long.
  [[nodiscard]] uint32_t tx_withhold_max_ms() const override { return OPEN_SETTLE_MS; }
  /// False, as the default: the loader has no USB stack, so a host on this port that entered the loader would lose the
  /// board until a reset (ADR 0020).
  [[nodiscard]] bool serves_loader() const override { return false; }

 private:
  /// Follows DTR and RTS: the time DTR went high, whether the port counts as open, and the pending open and close
  /// events.
  void track_();

  bool dtr_high_{false};        ///< DTR is high.
  uint32_t dtr_since_ms_{0};    ///< `millis()` when DTR went high; meaningful while @ref dtr_high_.
  bool open_{false};            ///< DTR has been high for OPEN_SETTLE_MS: writes are accepted.
  bool opened_pending_{false};  ///< The port became open and take_opened() has not reported it.
  bool connected_{false};       ///< The port has been open since it was last closed: a close is reported once.
  bool closed_pending_{false};  ///< The port was closed (DTR and RTS low) and take_closed() has not reported it.
};

}  // namespace kite::ports::nrf52840
