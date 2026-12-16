#pragma once

/// @file uarte_link.h
/// @brief The Bridle UART binding (spec §2.1) on UARTE1: EasyDMA reception into two alternating buffers that is never
/// stopped and hands partial buffers over by a hardware byte count, DMA transmission, no flow control.
/// @ingroup kite_ports

#include "core/uart_timing.h"
#include "hal/link_hal.h"
#include "hal/platform_hal.h"
#include "models/nrf52840_uarte_rx.h"
#include "ports/nrf52840/gpio.h"
#include "ports/nrf52840/uarte_baud.h"

#include <cstddef>
#include <cstdint>

namespace kite::ports::nrf52840 {

/// @brief A LinkHal over UARTE1 at 1 000 000 baud, 8N1 (spec §2.1), or at the lower rate a build names
/// (`KITE_UART_BAUD`).
///
/// The Adafruit core's `Serial1` is not used: it takes an interrupt per byte and its ring buffer is
/// not sized for 100 bytes per millisecond. This class never lets the CPU see a byte on the way in, and never
/// stops the receiver: a byte the host sends is received whenever it comes.
///
/// **Reception.** EasyDMA fills one of two UARTE_RX_CHUNK-byte buffers while the other waits its turn. The shortcut
/// `ENDRX -> STARTRX` makes the receiver continue into the next buffer with no gap; the handler points `RXD.PTR` at the
/// free buffer when `RXSTARTED` says the current one began, and hands the rest of a buffer to the ring when `ENDRX`
/// says it is full. A buffer fills in `UARTE_RX_CHUNK` character times (640 µs at 1 Mbaud), which is how late the
/// handler may be (a lower rate gives more time). The handler runs at level 3, so a critical section (ADR 0005)
/// delays it, which the buffer time covers: the longest measured delay is 78 µs.
///
/// **Handing over a partial buffer.** A frame is shorter than a buffer, so read() does not wait for a buffer to fill. A
/// hardware counter (`TIMER1` in counter mode, fed through PPI by `RXDRDY`, which fires for every received byte) says
/// how many bytes have arrived; `PPI` also captures it at `ENDRX`, so the count at the start of every buffer is known
/// exactly. read() samples the count, and the bytes of the filling buffer that the count says were received a full
/// character time ago are in RAM (`RXDRDY` can precede the write to RAM by that long) and are pushed to the ring from
/// where they lie. The receiver is not stopped and its buffer pointer is not touched, so a byte that arrives while this
/// happens, at any instant, is received like any other. The model and the rules are in models::nrf52840::UarteRxStream
/// and models::nrf52840::RxdrdySettle; read() masks the UARTE1 interrupt around the hand-over, so it and the handler
/// never push at once. A byte reaches the host's parser one to two sampling intervals plus a character time after its
/// last bit, so a command is handled about 20 to 100 µs after its last byte at the main loop's usual pace.
///
/// **After an overrun the buffer is held.** The count of an overrun's lost byte runs ahead of the buffer, so the
/// partial hand-over stops until the filling buffer is full (UARTE_RX_CHUNK bytes): the commands in that buffer wait
/// for more input from the host. On a line that goes quiet they wait until it sends more or resets the co-processor,
/// one of which a host does after a missing reply (spec §7): a reset pulse restarts the firmware and clears the hold;
/// a host without a reset line repeats `hello` until it is answered, which fills the buffer. The hold is the price of
/// never reading a byte the hardware did not write (ADR 0015).
///
/// **Losses are counted.** A byte the receiver could not keep is never silent: the ring's overflow, the bytes the
/// counter saw that never reached a buffer (the receiver overran) and the UARTE's `ERRORSRC` flags (overrun, framing,
/// break) are counted (rx_lost(), rx_errors()), and take_rx_lost() reports them to HostLinks as a link error
/// (`stats.link_err`), so a frame merged or truncated by a lost byte shows up even when its CRC happens to pass.
///
/// **Baud rate.** The spec's default is 1 Mbaud. Any build (`make upload KITE_UART_BAUD=…`) may name
/// another rate the UARTE offers, for a host or a bench adapter that cannot run 1 Mbaud; the host must
/// then run the same rate or the link stays silent. It is a build-time choice, not a Bridle param: a
/// runtime change would cut the host off from the board with no way back (ADR 0008).
///
/// **Transmission.** write() copies into a TX_CAPACITY-byte buffer and starts one DMA transfer; it
/// returns 0 while the previous transfer runs (about 1 ms for 100 bytes).
///
/// **Idle means the stop bit has left.** The reboot drain (HostLinks::drained()) asks tx_idle() so that a reset
/// does not cut off the last reply. `ENDTX` is documented as "last TX byte transmitted", which does not promise
/// that the last byte's stop bit has left the pin, and the local nRF52840 headers give no stronger event:
/// `TXSTOPPED` is only "transmitter stopped". tx_idle() therefore waits TX_CHAR_US, one character time at the
/// build's baud rate (core::uart_char_time_us()), from the pass in which it first sees `ENDTX`. The wait applies
/// to the idle decision only: write() starts the next transfer at `ENDTX`, so a transfer is never delayed. This
/// is a design choice, not a hardware measurement.
///
/// **Lines.** The receive pin is an input with the pull-up on and the transmit pin idles high, so a
/// board with nothing wired to them sees no bytes.
///
/// **Idle gap before the first byte** (spec §2.2). begin() takes the transmit pin; write() accepts nothing until
/// core::tx_idle_gap_us() (two character times) has passed since, so the host's UART has seen the idle level before the
/// boot `ready` starts. HostLinks offers the staged frame again on every pass, so the gap only delays it.
class UarteLink final : public hal::LinkHal {
 public:
  /// The UART's baud rate: the spec's 1 Mbaud unless the build names another (see the class text, uarte_baud.h).
  static constexpr uint32_t BAUD = UART_BAUD;
  /// Bytes one write() can take; a write that does not fit is taken in parts.
  static constexpr size_t TX_CAPACITY = 160;
  /// How long tx_idle() waits after `ENDTX` for the last byte's stop bit to leave, in µs: one 8N1 character at BAUD
  /// (10 µs at 1 Mbaud, 87 µs at 115200). The `CONFIG` register written by begin() sets that frame format.
  static constexpr uint32_t TX_CHAR_US = core::uart_char_time_us(BAUD, core::UART_8N1);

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
  uint32_t take_rx_lost() override;
  /// True: the loader answers on UARTE1 with the same pins and baud rate as the application (ADR 0018).
  [[nodiscard]] bool serves_loader() const override { return true; }

  /// Bytes the receiver could not keep since begin(): ring overflow and bytes the UARTE counted but never stored.
  [[nodiscard]] uint32_t rx_lost() const { return rx_.lost(); }

  /// Of rx_lost(), the bytes the UARTE counted and never stored: every byte an overrun cost. Unlike the flag counts of
  /// rx_errors() this is a count of the loss itself, not of the passes that saw a flag. The bytes of the buffer being
  /// filled show when it is full.
  [[nodiscard]] uint32_t rx_overrun_bytes() const { return rx_.overrun_lost(); }

  /// How many times the UARTE flagged an overrun, a framing error or a break in `ERRORSRC` since begin(). A flag is
  /// read at the pace of read(), so several errors between two reads count once: a lower bound.
  struct RxErrors {
    uint32_t overrun{0};  ///< `ERRORSRC.OVERRUN`: a byte arrived while the previous one still lay in `RXD`.
    uint32_t framing{0};  ///< `ERRORSRC.FRAMING`: no valid stop bit.
    uint32_t brk{0};      ///< `ERRORSRC.BREAK`: the line stayed low for a whole character.
  };
  /// The error flags counted so far.
  [[nodiscard]] RxErrors rx_errors() const { return errors_; }

  /// The UARTE1 interrupt handler's body.
  static void on_interrupt();

 private:
  /// Handles the receiver's events; see the class text.
  void handle_interrupt_();
  /// Reads and clears `ERRORSRC` and counts the flags it held (main loop only). @return true if it held an overrun.
  bool count_errors_();
  /// The hardware byte count, latched and read back.
  static uint32_t read_count_();

  PinNumber rx_pin_;                    ///< The receive pin.
  PinNumber tx_pin_;                    ///< The transmit pin.
  hal::PlatformHal &clock_;             ///< The `t_us` clock, for the settle time of the count and the idle timing.
  models::nrf52840::UarteRxStream rx_;  ///< The buffers, which one is filling and the ring (see the class text).
  /// The count that is safe to read from RAM, from the samples read() takes (main loop only).
  models::nrf52840::RxdrdySettle settle_{core::uart_char_time_us(BAUD, core::UART_8N1)};
  RxErrors errors_;  ///< The `ERRORSRC` flags counted (main loop only).
  uint32_t lost_reported_{
      0};  ///< What take_rx_lost() has reported so far, of rx_lost() plus the flags (main loop only).
  core::TxIdleGate tx_gate_;          ///< Holds the first write back until the idle gap since begin() has passed.
  uint8_t tx_buffer_[TX_CAPACITY]{};  ///< The bytes of the transfer in flight.
  /// A transfer was started and tx_idle() has not yet seen its last stop bit leave; write() checks `ENDTX` instead, so
  /// a new transfer never waits for tx_idle() (main loop only).
  mutable bool tx_busy_{false};
  mutable bool endtx_seen_{false};     ///< tx_idle() has seen `ENDTX` of the transfer in flight (main loop only).
  mutable uint32_t endtx_seen_us_{0};  ///< When tx_idle() first saw that `ENDTX`, on the `t_us` clock (main loop only).
};

}  // namespace kite::ports::nrf52840
