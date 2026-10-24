#pragma once

/// @file host_link.h
/// @brief The host links (spec §2.1): deframing what the host sends on each, choosing the one host
/// link, answering the other with `error(link_in_use)`, and writing the event queue out with the
/// event counter assigned as each message is written.
/// @ingroup kite_core

#include "core/codec/frame.h"
#include "core/event_queue.h"
#include "core/stats.h"
#include "hal/link_hal.h"
#include "hal/platform_hal.h"

#include <cstddef>
#include <cstdint>

namespace kite::core {

/// @brief Receives the commands HostLinks takes from the host link.
class CommandHandler {
 public:
  virtual ~CommandHandler() = default;
  /// Handles one valid command frame. Called outside any critical section: the handler enters the
  /// sections it needs (ADR 0005) and keeps each short, so a command made of many steps does not hold
  /// the interrupts for the sum of them. Never blocks. @p message views into the deframer and is valid
  /// only during the call.
  virtual void handle_command(const codec::Message &message) = 0;
};

/// @brief Up to two byte-stream links (UART and USB CDC-ACM) and the rules that make one of them
/// the host link.
///
/// **Link selection** (spec §2.1): the first link on which a *valid* command arrives is the host
/// link until the next reset. A command on the other link is answered there with
/// `error(link_in_use)`, and no events go there. An invalid frame (bad COBS, CRC or length) is
/// dropped, counted in `Stats::link_err`, and selects no link.
///
/// **Event counter** (spec §2.2): each link counts the messages written to it, starting with the
/// unsolicited `ready` at 0 and wrapping 255 -> 0. The number is assigned when the message is
/// framed for writing, not when it was queued, so a message dropped from the queue leaves no gap.
///
/// **Reopened links.** A link that can tell when a host opens it (hal::LinkHal::take_opened(), a USB
/// port) stages the boot `ready` again, with event counter 0, whenever that happens before any host
/// link was chosen and nothing of the staged frame has been written: a `ready` written before the
/// host listened is lost without a trace, and nothing else is sent on a link before a host speaks, so
/// a host that opens the port after the boot, however late, finds the same first message as one that
/// was there from the start.
///
/// **Backpressure.** A command is taken from a link only while the event queue can hold its reply
/// (EventQueue::accepting_commands()) and, on the non-host link, while its `link_in_use` answer can
/// be staged. Otherwise the link's bytes wait in the link's own buffer, so a host that stops reading
/// stalls its own commands and never causes a reply to be lost. A link that accepts only part of a
/// frame keeps the rest staged and is offered it again on the next pass.
class HostLinks {
 public:
  /// Links a build can have: UART and USB.
  static constexpr size_t MAX_LINKS = 2;
  /// The value of host_link() before a link is chosen.
  static constexpr uint8_t NO_LINK = 0xFF;

  /// Serves links that write events from @p queue and count errors in @p stats; masks interrupts
  /// through @p platform around the queue and the command handler.
  HostLinks(EventQueue &queue, Stats &stats, hal::PlatformHal &platform)
      : queue_(queue), stats_(stats), platform_(platform) {}

  /// Adds a link. @return its index (0, then 1), or NO_LINK when MAX_LINKS are already added.
  uint8_t add_link(hal::LinkHal &link);

  /// Stages the unsolicited `ready` (event counter 0) on every link, as the first message after a
  /// boot (spec §2.1). Call it once per boot, before anything is written to a link. @p body is the
  /// encoded `ready` body.
  void send_boot_ready(const uint8_t *body, size_t len);

  /// Reads what the links have, deframes it, and passes each command from the host link to
  /// @p handler. Answers commands on the other link itself.
  void poll_rx(CommandHandler &handler);

  /// Writes staged bytes and, on the host link, takes the next queued events, as far as the links
  /// accept them.
  void pump_tx();

  /// True when nothing is left to write: the event queue and every link's staged frame are empty, and
  /// every link's transmitter has sent what it took.
  [[nodiscard]] bool drained() const;

  /// The index of the host link, or NO_LINK before the first valid command.
  [[nodiscard]] uint8_t host_link() const { return host_; }

 private:
  /// Bytes read from a link at once; small, since a frame is fed to the deframer a byte at a time anyway.
  static constexpr size_t IN_CHUNK = 64;

  /// One link with its deframer and its staged outgoing frame.
  struct Port {
    hal::LinkHal *link{nullptr};     ///< The byte stream.
    codec::Deframer deframer;        ///< Splits the incoming stream into frames.
    uint8_t in[IN_CHUNK]{};          ///< Bytes read from the link and not yet fed to the deframer.
    size_t in_len{0};                ///< Bytes in @ref in.
    size_t in_pos{0};                ///< Next byte of @ref in to feed.
    bool pending{false};             ///< A complete message waits in the deframer for the backpressure gate.
    uint8_t event_seq{0};            ///< Event counter of the next message written (spec §2.2).
    uint8_t out[codec::MAX_WIRE]{};  ///< The frame being written.
    size_t out_len{0};               ///< Bytes in @ref out; 0 when nothing is staged.
    size_t out_pos{0};               ///< Bytes of @ref out the link has accepted.
  };

  /// Frames a message with the port's next event counter into its staging buffer. The port has none staged.
  static void stage(Port &port, uint8_t msg_type, const uint8_t *body, size_t len);
  /// Offers the port's staged bytes to its link once.
  static void flush(Port &port);
  /// Acts on the message the port's deframer holds. @return false if it must wait (backpressure).
  bool dispatch_(size_t index, CommandHandler &handler);

  EventQueue &queue_;                      ///< Where events come from and replies wait.
  Stats &stats_;                           ///< Counts invalid frames.
  hal::PlatformHal &platform_;             ///< For the critical sections.
  Port ports_[MAX_LINKS];                  ///< The added links.
  size_t port_count_{0};                   ///< Links added.
  uint8_t host_{NO_LINK};                  ///< The host link, once chosen.
  uint8_t boot_ready_[codec::MAX_BODY]{};  ///< The body of the boot `ready`, for staging it again.
  size_t boot_ready_len_{0};               ///< Bytes in @ref boot_ready_; 0 before send_boot_ready().
};

}  // namespace kite::core
