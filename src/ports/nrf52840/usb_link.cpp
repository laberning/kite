/// @file usb_link.cpp
/// @brief USB CDC-ACM link over the Adafruit core's `Serial`.
/// @ingroup kite_ports

#include "ports/nrf52840/usb_link.h"

#include <Adafruit_TinyUSB.h>  // Serial is the core's TinyUSB CDC port; naming the header makes PlatformIO link the library
#include <Arduino.h>

#include "tusb.h"  // the CDC control line state: DTR and RTS

#include <algorithm>

namespace kite::ports::nrf52840 {

void UsbLink::track_() {
  // A bus that is gone (unplugged, not configured) counts as both lines low.
  const uint8_t lines = tud_ready() ? tud_cdc_get_line_state() : 0;
  if (lines == 0 && connected_) {
    // DTR and RTS both low: the host closed the port (spec §2.1). DTR low alone is a host that has stopped reading.
    connected_ = false;
    closed_pending_ = true;
  }
  if ((lines & CDC_CONTROL_LINE_STATE_DTR) == 0) {
    dtr_high_ = false;
    open_ = false;
    return;
  }
  if (!dtr_high_) {
    dtr_high_ = true;
    dtr_since_ms_ = millis();
  }
  if (!open_ && millis() - dtr_since_ms_ >= OPEN_SETTLE_MS) {
    open_ = true;
    opened_pending_ = true;
    connected_ = true;
  }
}

bool UsbLink::take_opened() {
  track_();
  const bool opened = opened_pending_;
  opened_pending_ = false;
  return opened;
}

bool UsbLink::take_closed() {
  track_();
  const bool closed = closed_pending_;
  closed_pending_ = false;
  return closed;
}

bool UsbLink::tx_idle() const {
#ifndef CFG_TUD_CDC_TX_BUFSIZE
#error "tx_idle() needs the size of the TinyUSB CDC transmit FIFO (CFG_TUD_CDC_TX_BUFSIZE)"
#endif
  return !open_ || Serial.availableForWrite() >= static_cast<int>(CFG_TUD_CDC_TX_BUFSIZE);
}

size_t UsbLink::read(uint8_t *buffer, size_t capacity) {
  track_();
  const int waiting = Serial.available();
  if (waiting <= 0 || capacity == 0)
    return 0;
  return Serial.read(buffer, std::min(static_cast<size_t>(waiting), capacity));
}

size_t UsbLink::write(const uint8_t *data, size_t length) {
  // Nothing is accepted until a host has had the port open (DTR) for OPEN_SETTLE_MS: bytes written
  // before that are lost without a trace, and the core keeps them staged (and offers them again when
  // the port is opened, see take_opened()). The wait matters because a host's open() is not finished
  // when DTR rises: pyserial, for one, discards its input buffer as the last step of opening the port.
  track_();
  if (!open_)
    return 0;
  const int room = Serial.availableForWrite();
  if (room <= 0 || length == 0)
    return 0;
  const size_t written = Serial.write(data, std::min(static_cast<size_t>(room), length));
  Serial.flush();  // start the transfer now: a short message would otherwise wait for a full packet
  return written;
}

}  // namespace kite::ports::nrf52840
