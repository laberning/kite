#pragma once

/// @file uarte_link.h
/// @brief The Bridle UART binding (spec §2.1) on UARTE1: EasyDMA reception into two alternating
/// buffers with a flush when the line goes quiet, DMA transmission, no flow control.
/// @ingroup kite_ports

#include "core/byte_ring.h"
#include "hal/link_hal.h"
#include "hal/platform_hal.h"
#include "ports/nrf52840/gpio.h"

#include <cstddef>
#include <cstdint>

namespace kite::ports::nrf52840 {

/// @brief A LinkHal over UARTE1 at 1 000 000 baud, 8N1 (spec §2.1), or at the lower rate a build names
/// (`KITE_UART_BAUD`).
///
/// The Adafruit core's `Serial1` is not used: it takes an interrupt per byte and its ring buffer is
/// not sized for 100 bytes per millisecond. This class never lets the CPU see a byte on the way in.
///
/// **Reception.** EasyDMA fills one of two RX_CHUNK-byte buffers while the other waits to be
/// copied. The shortcut `ENDRX -> STARTRX` makes the receiver continue into the next buffer with no
/// gap; the handler points `RXD.PTR` at the free buffer when `RXSTARTED` says the current one began,
/// and copies a buffer into the ring when `ENDRX` says it is full. A buffer fills in
/// `RX_CHUNK * 10 µs` = 640 µs at 1 Mbaud, which is how late the handler may be (a lower rate gives more time).
///
/// **Flush.** DMA hands a buffer over only when it is full, so the tail of a command would wait
/// for the next 64 bytes. read() therefore watches `RXDRDY` (a byte arrived): when bytes have
/// arrived and none for FLUSH_IDLE_US, it stops the receiver (`STOPRX`), which writes the partial
/// buffer out and raises `RXTO` and `ENDRX`. The two events are handled in whichever order they come
/// (and the `ENDRX` may be absent when nothing was pending): `RXTO` restarts the receiver in the
/// other buffer, `ENDRX` copies the bytes of the buffer the flush began in. The few microseconds
/// between the stop and the restart are the only time the receiver is off, and a byte that begins then
/// is lost; the frame it belongs to fails its CRC and is counted as a link error (spec §2.2), and the
/// line is idle at that point by construction, so only a command that starts exactly then is at risk.
///
/// **Baud rate.** The spec's default is 1 Mbaud. Any build (`make upload KITE_UART_BAUD=…`) may name
/// another rate the UARTE offers, for a host or a bench adapter that cannot run 1 Mbaud; the host must
/// then run the same rate or the link stays silent. It is a build-time choice, not a Bridle param: a
/// runtime change would cut the host off from the board with no way back (ADR 0008).
///
/// **Transmission.** write() copies into a TX_CAPACITY-byte buffer and starts one DMA transfer; it
/// returns 0 while the previous transfer runs (about 1 ms for 100 bytes).
///
/// **Lines.** The receive pin is an input with the pull-up on and the transmit pin idles high, so a
/// board with nothing wired to them sees no bytes.
class UarteLink final : public hal::LinkHal {
 public:
  /// The UART's baud rate: the spec's 1 Mbaud unless the build names another (see the class text).
#ifdef KITE_UART_BAUD
  static constexpr uint32_t BAUD = KITE_UART_BAUD;
#else
  static constexpr uint32_t BAUD = 1000000;
#endif
  /// Bytes in one EasyDMA receive buffer.
  static constexpr size_t RX_CHUNK = 64;
  /// Bytes the receive ring holds between the handler and read(): eight chunks, 5 ms of full-rate input.
  static constexpr size_t RX_RING = 512;
  /// Bytes one write() can take; the longest wire frame (`codec::MAX_WIRE`) fits.
  static constexpr size_t TX_CAPACITY = 160;
  /// How long the line must be quiet, in µs, before read() flushes a partial buffer: 30 byte times (300 µs
  /// at 1 Mbaud). It scales with the rate so a slow adapter's pause inside a frame does not flush it.
  static constexpr uint32_t FLUSH_IDLE_US = 30U * 10U * 1000000U / BAUD;

  /// How long a flush may take before read() starts the receiver again by force, in µs. A flush
  /// ends within a byte time; this only guards against a receiver that stopped for another reason.
  static constexpr uint32_t STOP_TIMEOUT_US = 2000;

  /// A link on @p rx_pin and @p tx_pin (nRF pin numbers) that reads time from @p clock. Touches no
  /// hardware until begin().
  UarteLink(PinNumber rx_pin, PinNumber tx_pin, hal::PlatformHal &clock)
      : rx_pin_(rx_pin), tx_pin_(tx_pin), clock_(clock) {}

  /// Configures the pins and UARTE1, and starts receiving. Call once from `setup()`; the link is
  /// the object the UARTE1 handler reaches, so at most one exists.
  void begin();

  size_t read(uint8_t *buffer, size_t capacity) override;
  size_t write(const uint8_t *data, size_t length) override;
  [[nodiscard]] bool tx_idle() const override;

  /// Bytes the receive ring had to discard because read() was not called often enough.
  [[nodiscard]] uint32_t overruns() const { return ring_.dropped(); }

  /// The UARTE1 interrupt handler's body.
  static void on_interrupt();

 private:
  /// Handles the receiver's events; see the class text.
  void handle_interrupt_();
  /// Starts the receiver on the buffer `filling_` names, with the buffer-to-buffer shortcut on.
  void start_receiver_();
  /// Stops the receiver so the partial buffer is written out (see the class text).
  void request_flush_();
  /// Starts the receiver again after a flush, in the buffer the flush did not use.
  void resume_after_flush_();

  PinNumber rx_pin_;         ///< The receive pin.
  PinNumber tx_pin_;         ///< The transmit pin.
  hal::PlatformHal &clock_;  ///< The `t_us` clock, for the idle and flush timing.
  uint8_t rx_buffers_[2]
                     [RX_CHUNK]{};  ///< The EasyDMA receive buffers; DMA fills one while the handler empties the other.
  volatile uint8_t filling_{0};     ///< Index of the buffer the receiver is filling now.
  volatile bool stopping_{false};   ///< A flush was requested and its `RXTO` has not been seen.
  volatile bool flush_endrx_expected_{false};  ///< The `ENDRX` of the transfer a flush stopped has not been seen yet.
  volatile uint8_t flush_buffer_{0};  ///< The buffer that was filling when the flush began: where its bytes are.
  bool bytes_pending_{false};         ///< Bytes arrived since the last flush (main loop only).
  uint32_t last_byte_us_{0};          ///< When read() last saw a byte arrive, on the `t_us` clock (main loop only).
  uint32_t stop_us_{0};               ///< When the flush in progress began, on the `t_us` clock (main loop only).
  core::ByteRing<RX_RING> ring_;      ///< Received bytes from the handler to read().
  uint8_t tx_buffer_[TX_CAPACITY]{};  ///< The bytes of the transfer in flight.
  bool tx_busy_{false};               ///< A transfer was started and its end not yet seen (main loop only).
};

}  // namespace kite::ports::nrf52840
