#pragma once

/// @file link_hal.h
/// @brief A host link as a non-blocking byte stream: the UART and the USB CDC-ACM port both are one.
/// @ingroup kite_hal

#include <cstddef>
#include <cstdint>

namespace kite::hal {

/// @brief A reliable, in-order byte stream to the host (spec §2.1).
///
/// Both calls return at once. The core never waits on a link, because the checks that stop the
/// host from reading (spec §11 C4, C8) must not stall the firmware.
class LinkHal {
 public:
  virtual ~LinkHal() = default;

  /// Copies the bytes buffered so far into @p buffer, at most @p capacity. @return how many; 0 when none.
  virtual size_t read(uint8_t *buffer, size_t capacity) = 0;

  /// Accepts up to @p length bytes for sending. @return how many it took, possibly fewer or 0
  /// when the host is not draining; the caller offers the rest again later.
  virtual size_t write(const uint8_t *data, size_t length) = 0;

  /// True once each time a host has just opened the link, for links that can tell (a USB port knows
  /// when a terminal opens it). The core then offers a host that has not spoken yet the boot `ready`
  /// again, because one written before the host was listening is lost without a trace. The default
  /// never reports it: a UART has no such moment.
  virtual bool take_opened() { return false; }

  /// True once each time the host has just closed the link, for links that can tell (a USB port sees DTR and RTS
  /// drop). The core then releases the host link if this was it, and idles the radios at once (spec §2.1).
  /// The default never reports it: a UART has no such signal.
  virtual bool take_closed() { return false; }

  /// True when the loader (spec §3.3) serves this link, so an `enter_loader` that arrives on it may reboot into a
  /// loader the host can still reach. The `ready` states it as `loader_link` for the link it goes out on, and the
  /// dispatcher refuses `enter_loader` on a link that answers false. The default is false: a link serves the loader
  /// only when its port says so, and a host on a link the loader cannot reach is never left without its board.
  [[nodiscard]] virtual bool serves_loader() const { return false; }

  /// True when every byte write() took has left the link: the transmitter holds nothing. A reboot waits
  /// for it so the reply of the command that caused it is on the wire, not only in a DMA buffer or a
  /// USB FIFO. The default is true, for a link whose write() hands the bytes over finally.
  [[nodiscard]] virtual bool tx_idle() const { return true; }

  /// How many times since the last call the link's receiver could not keep what the host sent: a byte it dropped for
  /// want of room, one the hardware counted and never stored, or an error the hardware flagged (overrun, framing,
  /// break). HostLinks counts a non-zero answer as one link error (`Stats::link_err`): a lost byte can leave a frame
  /// that still passes its CRC, so the loss is counted where it happens, not only where a frame fails. The default is
  /// 0: a link whose receiver loses nothing it can detect (a USB port's bytes are delivered by the bus protocol).
  virtual uint32_t take_rx_lost() { return 0; }

  /// The longest, in ms, that a working link may refuse every byte of write() after the core has staged them, for a
  /// link that holds bytes back on purpose (a USB port waits out the host's open, UsbLink::OPEN_SETTLE_MS). A
  /// reboot waits this long, plus its own drain time, before it gives up on the replies (see
  /// core::reboot_drain_bound_ms()), so it never cuts off a reply the link would still have sent. The default is
  /// 0: a link that accepts bytes as soon as it has room.
  [[nodiscard]] virtual uint32_t tx_withhold_max_ms() const { return 0; }
};

}  // namespace kite::hal
