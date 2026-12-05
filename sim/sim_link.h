#pragma once

/// @file sim_link.h
/// @brief A simulated host link: a byte stream in each direction, with a bounded outbound buffer
/// and a switch that stops the host from draining it.
/// @ingroup kite_sim

#include "hal/link_hal.h"
#include "sim/sim_clock.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace kite::sim {

/// @brief LinkHal for the host, timestamped.
///
/// Inbound: inject() puts the host's bytes where the core's read() finds them.
/// Outbound: while the host drains, every byte the core writes reaches it at that moment and is
/// stamped with that time. With set_hold(true) the host stops draining: the bytes queue in a buffer
/// of `capacity` bytes, write() accepts only what fits and then nothing, and the core must cope
/// (spec §11 C4 and C8 rely on exactly this). set_hold(false) delivers what queued, stamped with
/// the time of the release.
///
/// A link can stand for a USB port: close_port() and open_port() are the host dropping and raising DTR
/// (spec §11.1 `link_close` / `link_open`). While the port is closed write() accepts nothing, and the core is told
/// of each close and open through take_closed() and take_opened(). A link used as a UART never has them called.
class SimLink final : public hal::LinkHal {
 public:
  /// Bytes the host received, all written in the same µs.
  struct Chunk {
    uint64_t t_us{0};            ///< When the host received them, on the SimClock.
    std::vector<uint8_t> bytes;  ///< The bytes, in order.
  };

  /// Default size of the outbound buffer while the host is not draining, in bytes.
  static constexpr size_t DEFAULT_CAPACITY = 1024;

  /// A link on @p clock whose outbound buffer holds @p capacity bytes.
  explicit SimLink(SimClock &clock, size_t capacity = DEFAULT_CAPACITY) : clock_(clock), capacity_(capacity) {}

  size_t read(uint8_t *buffer, size_t capacity) override;
  size_t write(const uint8_t *data, size_t length) override;
  bool take_opened() override;
  bool take_closed() override;
  [[nodiscard]] bool tx_idle() const override { return clock_.now_us() >= tx_free_us_; }
  [[nodiscard]] bool serves_loader() const override { return serves_loader_; }

  /// Sets whether the loader serves this link (hal::LinkHal::serves_loader()): the UART of the board yes, its USB port
  /// no.
  void set_serves_loader(bool serves) { serves_loader_ = serves; }

  /// Makes the transmitter busy for @p us after each write (the bytes themselves still reach the host at once),
  /// like a DMA transfer that takes its wire time; 0, the default, is a transmitter that is never busy.
  void set_tx_time_us(uint64_t us) { tx_time_us_ = us; }

  /// The host closes the port (DTR low): the core is told once, and write() accepts nothing until open_port().
  void close_port();
  /// The host opens the port again (DTR high): the core is told once.
  void open_port();
  /// True while the host has the port closed.
  [[nodiscard]] bool port_closed() const { return port_closed_; }

  /// Queues @p bytes for the core to read.
  void inject(const std::vector<uint8_t> &bytes) { inbound_.insert(inbound_.end(), bytes.begin(), bytes.end()); }

  /// Stops (@p held) or resumes the host draining the outbound buffer. Stopping keeps the
  /// capacity the link was built with, unless @p capacity gives another, in bytes.
  void set_hold(bool held);
  /// Sets the size of the outbound buffer used while held, in bytes.
  void set_capacity(size_t capacity) { capacity_ = capacity; }
  /// True while the host is not draining.
  [[nodiscard]] bool held() const { return held_; }
  /// Bytes waiting in the outbound buffer, which are only ever present while held.
  [[nodiscard]] size_t buffered() const { return held_bytes_.size(); }

  /// Bytes the host wrote that the core has not read yet.
  [[nodiscard]] size_t unread() const { return inbound_.size(); }
  /// Bytes the core has written to this link since it was built, taken or not: a count that only
  /// grows, so a change shows the core wrote something.
  [[nodiscard]] uint64_t bytes_written() const { return bytes_written_; }
  /// True when the host has received bytes that take_output() has not returned.
  [[nodiscard]] bool has_output() const { return !output_.empty(); }
  /// Everything the host received since the last call, oldest first; the link forgets it.
  std::vector<Chunk> take_output();

  /// Drops all bytes in both directions and releases the hold (the device lost power or was reset by pin).
  void reset();
  /// A reboot the device chose itself (`soft_reset`): drops what the host had sent and what was held back,
  /// but keeps the bytes already written to the host, such as the `ack` of the command that caused it.
  void reboot();

 private:
  /// Appends @p bytes to the output as received at the current time, joining a chunk of the same µs.
  void deliver_(const uint8_t *bytes, size_t length);

  SimClock &clock_;                  ///< For the timestamps.
  size_t capacity_;                  ///< Outbound buffer size while held, bytes.
  bool held_{false};                 ///< The host does not drain.
  std::deque<uint8_t> inbound_;      ///< Host to core bytes not yet read.
  std::vector<uint8_t> held_bytes_;  ///< Core to host bytes waiting for the release.
  std::vector<Chunk> output_;        ///< Core to host bytes delivered and not yet taken.
  uint64_t bytes_written_{0};        ///< Bytes write() accepted, for bytes_written().
  uint64_t tx_time_us_{0};           ///< How long a write keeps the transmitter busy, µs.
  uint64_t tx_free_us_{0};           ///< When the transmitter is idle again, on the SimClock.
  bool serves_loader_{false};        ///< What serves_loader() answers.
  bool port_closed_{false};          ///< The host closed the port (see close_port()).
  bool opened_pending_{false};       ///< open_port() was called and take_opened() has not reported it.
  bool closed_pending_{false};       ///< close_port() was called and take_closed() has not reported it.
};

}  // namespace kite::sim
