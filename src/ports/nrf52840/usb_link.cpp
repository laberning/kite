/// @file usb_link.cpp
/// @brief USB CDC-ACM link over the Adafruit core's `Serial`.
/// @ingroup kite_ports

#include "ports/nrf52840/usb_link.h"

#include <Adafruit_TinyUSB.h>  // Serial is the core's TinyUSB CDC port; naming the header makes PlatformIO link the library
#include <Arduino.h>

#include "device/usbd_pvt.h"  // usbd_edpt_busy(): is a transfer on an endpoint still waiting for the host
#include "tusb.h"             // the CDC control line state: DTR and RTS, and the configuration descriptor

#include <algorithm>

namespace kite::ports::nrf52840 {

namespace {

/// The USB root hub port TinyUSB's device stack runs on (the nRF52840 has one).
constexpr uint8_t USB_RHPORT = 0;

/// The address of the CDC data interface's bulk IN endpoint, found in the configuration descriptor the core
/// published; 0 when the descriptor has none. TinyUSB keeps the address private to its CDC class driver, and the
/// core allocates it when the descriptor is built, so the descriptor is the one place that names it.
/// The core's `Serial` is the only CDC data interface of a Kite build.
uint8_t cdc_data_in_endpoint() {
  const uint8_t *const desc = tud_descriptor_configuration_cb(0);
  if (desc == nullptr)
    return 0;
  const auto *const config = reinterpret_cast<const tusb_desc_configuration_t *>(desc);
  const uint16_t total = tu_le16toh(config->wTotalLength);
  bool in_data_interface = false;
  for (uint16_t pos = 0; pos + 2 <= total && desc[pos] != 0; pos = static_cast<uint16_t>(pos + desc[pos])) {
    const uint8_t type = desc[pos + 1];
    if (type == TUSB_DESC_INTERFACE && desc[pos] >= sizeof(tusb_desc_interface_t)) {
      in_data_interface =
          reinterpret_cast<const tusb_desc_interface_t *>(desc + pos)->bInterfaceClass == TUSB_CLASS_CDC_DATA;
    } else if (type == TUSB_DESC_ENDPOINT && in_data_interface && desc[pos] >= sizeof(tusb_desc_endpoint_t)) {
      const auto *const endpoint = reinterpret_cast<const tusb_desc_endpoint_t *>(desc + pos);
      if (tu_edpt_dir(endpoint->bEndpointAddress) == TUSB_DIR_IN && endpoint->bmAttributes.xfer == TUSB_XFER_BULK)
        return endpoint->bEndpointAddress;
    }
  }
  return 0;
}

}  // namespace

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
  if (!open_)
    return true;
  // The FIFO is read before the endpoint. Bytes leave the FIFO in tud_cdc_n_write_flush(), which reads them into
  // the endpoint buffer and only then starts the transfer that marks the endpoint busy (its claim beforehand sets
  // `claimed`, which usbd_edpt_busy() does not report). That step runs either in this task (write() calls
  // Serial.flush()), finished before tx_idle() runs, or in TinyUSB's device task when a transfer completes (the
  // completion clears busy and starts the next transfer, or the zero-length packet that ends one of a multiple of
  // 64 bytes). The device task runs at a higher FreeRTOS priority than the loop task and does not block between
  // those points, so the loop never sees the FIFO empty and the endpoint idle while bytes are between the two.
  if (Serial.availableForWrite() < static_cast<int>(CFG_TUD_CDC_TX_BUFSIZE))
    return false;
  static const uint8_t in_endpoint = cdc_data_in_endpoint();  // fixed once the core has enumerated the interface
  // No bulk IN endpoint in the descriptor (not expected in a Kite build): only the FIFO can be judged, so a reboot
  // may then cut off a transfer the host has not polled yet.
  return in_endpoint == 0 || !usbd_edpt_busy(USB_RHPORT, in_endpoint);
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
