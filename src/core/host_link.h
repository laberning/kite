#pragma once

/// @file host_link.h
/// @brief The host links (spec §2.1): deframing what the host sends on each, choosing, releasing and handing
/// over the one host link, answering the other with `error(link_in_use)`, and writing the event queue out with
/// the message counter assigned as each message is written.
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
  /// only during the call. @p loader_served says whether the loader serves the link the command came on
  /// (hal::LinkHal::serves_loader()): what the `ready` that answers a `hello` states as `loader_link`, and
  /// whether `enter_loader` may reboot (ADR 0020).
  virtual void handle_command(const codec::Message &message, bool loader_served) = 0;
  /// True when the handler can take the next command now. A command that cannot be answered at once (a `get_rssi`
  /// that waits for its reading) makes it false until it is answered, so no later reply overtakes it (spec §2.2).
  [[nodiscard]] virtual bool ready_for_command() const = 0;
  /// The host link was released (@p takeover false: its USB port closed) or taken over by another link's `hello`
  /// (@p takeover true). Takes the protocol state back to a boot's, as Dispatcher::reset_protocol_state()
  /// describes. Called outside any critical section, before the `hello` of a takeover is handled.
  virtual void reset_protocol_state(bool takeover) = 0;
};

/// @brief Builds the `ready` of a boot, for each link on its own (spec §4 `loader_link`).
class ReadySource {
 public:
  virtual ~ReadySource() = default;
  /// Encodes the `ready` body for @p cmd_seq (0 for the unsolicited boot `ready`) into @p out, as it goes out on a link
  /// whose loader is served or not (@p loader_served, hal::LinkHal::serves_loader()).
  /// @return the body length; 0 if it does not fit.
  virtual size_t build_ready(uint8_t cmd_seq, bool loader_served, uint8_t *out, size_t capacity) = 0;
};

/// @brief Up to two byte-stream links (UART and USB CDC-ACM) and the rules that make one of them
/// the host link.
///
/// **Link selection** (spec §2.1): after a reset the first link on which a *valid* command arrives is the host
/// link. A command on the other link is answered there with `error(link_in_use)`, and no events go there. An
/// invalid link frame (bad COBS, CRC or length) is dropped, counted in `Stats::link_err`, and selects no link. A link
/// that reports input it lost (hal::LinkHal::take_rx_lost()) adds one to `Stats::link_err` for each report.
///
/// **Release, expiry and takeover** (spec §2.1). When the host closes the port of the host link
/// (hal::LinkHal::take_closed(), a USB port) the claim is released at once and the radios go idle. Any host
/// link also expires after CLAIM_EXPIRY_MS without a valid command on it; an expired link stays the host link
/// and keeps working until another link takes over. Only a valid `hello` takes a released or expired claim,
/// on any link after a release and on the other link after an expiry; every other command there still gets
/// `link_in_use`. A takeover resets the protocol state through CommandHandler::reset_protocol_state() and
/// restarts the new link's message counter at 0 with the `ready` that answers the `hello`. Expiry is judged on the
/// platform's `uptime_ms()` in every poll_rx() pass, so it is noticed however long the host has been silent.
///
/// **Event counter** (spec §2.2): each link counts the messages written to it, starting with the
/// unsolicited `ready` at 0 and wrapping 255 -> 0. The number is assigned when the message is
/// framed for writing, not when it was queued, so a message dropped from the queue leaves no gap.
///
/// **Reopened links.** A link that can tell when a host opens it (hal::LinkHal::take_opened(), a USB
/// port) stages the boot `ready` again, with message counter 0, whenever that happens before any host
/// link was chosen and nothing of the staged frame has been written: a `ready` written before the
/// host listened is lost without a trace, and nothing else is sent on a link before a host speaks, so
/// a host that opens the port after the boot, however late, finds the same first message as one that
/// was there from the start.
///
/// **Backpressure.** A command is taken from a link only while the event queue can hold its reply
/// (EventQueue::accepting_commands()), the handler is ready for one (CommandHandler::ready_for_command()) and, on the
/// non-host link, while its `link_in_use` answer can be staged. Otherwise the link's bytes wait in the link's own
/// buffer, so a host that stops reading stalls its own commands and never causes a reply to be lost. A link that
/// accepts only part of a frame keeps the rest staged and is offered it again on the next pass.
class HostLinks {
 public:
  /// Links a build can have: UART and USB.
  static constexpr size_t MAX_LINKS = 2;
  /// The value of host_link() before a link is chosen.
  static constexpr uint8_t NO_LINK = 0xFF;
  /// How long a host link may go without a valid command before another link's `hello` can take the claim
  /// (spec §2.1), in ms.
  static constexpr uint32_t CLAIM_EXPIRY_MS = 60000;

  /// Serves links that write events from @p queue and count errors in @p stats; masks interrupts
  /// through @p platform around the queue and the command handler.
  HostLinks(EventQueue &queue, Stats &stats, hal::PlatformHal &platform)
      : queue_(queue), stats_(stats), platform_(platform) {}

  /// Adds a link. @return its index (0, then 1), or NO_LINK when MAX_LINKS are already added.
  uint8_t add_link(hal::LinkHal &link);

  /// Stages the unsolicited `ready` (message counter 0) on every link, as the first message after a
  /// boot (spec §2.1). Each link gets the `ready` @p source builds for it, because the `ready` describes the link it
  /// goes out on (spec §3.3). Call it once per boot, before anything is written to a link.
  void send_boot_ready(ReadySource &source);

  /// Reads what the links have, deframes it, and passes each command from the host link to
  /// @p handler. Answers commands on the other link itself.
  void poll_rx(CommandHandler &handler);

  /// Writes staged bytes and, on the host link, takes the next queued events, as far as the links
  /// accept them.
  void pump_tx();

  /// True when nothing is left to write: the event queue and every link's staged frame are empty, and
  /// every link's transmitter has sent what it took.
  [[nodiscard]] bool drained() const;
  /// The largest hal::LinkHal::tx_withhold_max_ms() of the links: how long the staged bytes may legitimately wait
  /// before a link takes them. Feeds Dispatcher::service_reboot().
  [[nodiscard]] uint32_t tx_withhold_max_ms() const;

  /// True when the host link is silent for at least CLAIM_EXPIRY_MS: only a `hello` on another link takes it.
  [[nodiscard]] bool host_expired() const { return expired_; }

  /// The index of the host link, or NO_LINK before the first valid command and after a release.
  [[nodiscard]] uint8_t host_link() const { return host_; }

 private:
  /// Bytes read from a link at once; small, since a frame is fed to the deframer a byte at a time anyway.
  static constexpr size_t IN_CHUNK = 64;

  /// One link with its deframer and its staged outgoing frame.
  struct Port {
    hal::LinkHal *link{nullptr};            ///< The byte stream.
    codec::Deframer deframer;               ///< Splits the incoming stream into frames.
    uint8_t in[IN_CHUNK]{};                 ///< Bytes read from the link and not yet fed to the deframer.
    size_t in_len{0};                       ///< Bytes in @ref in.
    size_t in_pos{0};                       ///< Next byte of @ref in to feed.
    bool pending{false};                    ///< A complete message waits in the deframer for the backpressure gate.
    uint8_t event_seq{0};                   ///< Event counter of the next message written (spec §2.2).
    uint8_t out[codec::MAX_LINK_FRAME]{};   ///< The frame being written, its leading delimiter included.
    size_t out_len{0};                      ///< Bytes in @ref out; 0 when nothing is staged.
    size_t out_pos{0};                      ///< Bytes of @ref out the link has accepted.
    uint8_t boot_ready[codec::MAX_BODY]{};  ///< The body of this link's boot `ready`, for staging it again.
    size_t boot_ready_len{0};               ///< Bytes in @ref boot_ready; 0 before send_boot_ready().
  };

  /// Frames a message with the port's next message counter into its staging buffer. The port has none staged.
  static void stage(Port &port, uint8_t msg_type, const uint8_t *body, size_t len);
  /// Offers the port's staged bytes to its link once.
  static void flush(Port &port);
  /// Acts on the message the port's deframer holds. @return false if it must wait (backpressure).
  bool dispatch_(size_t index, CommandHandler &handler);
  /// Answers the command held on the non-host port @p index with `error(link_in_use)`. @return false if the answer
  /// cannot be staged yet.
  bool refuse_(size_t index);
  /// Releases the host link @p index whose host closed it: the radios idle, the claim free for a `hello`.
  void release_(size_t index, CommandHandler &handler);
  /// Takes what each link reports besides bytes: a host that closed its port (the host link is released) and input
  /// the link lost (counted in `Stats::link_err`).
  void take_link_events_(CommandHandler &handler);
  /// Notes the silence of the host link: sets @ref expired_ once it lasts CLAIM_EXPIRY_MS.
  void check_expiry_();

  EventQueue &queue_;            ///< Where events come from and replies wait.
  Stats &stats_;                 ///< Counts invalid link frames and lost input.
  hal::PlatformHal &platform_;   ///< For the critical sections.
  Port ports_[MAX_LINKS];        ///< The added links.
  size_t port_count_{0};         ///< Links added.
  uint8_t host_{NO_LINK};        ///< The host link, once chosen.
  bool released_{false};         ///< The host link was released: only a `hello` takes the claim.
  bool expired_{false};          ///< The host link has been silent for CLAIM_EXPIRY_MS.
  uint32_t last_command_ms_{0};  ///< `uptime_ms()` when the host link last sent a valid command.
};

}  // namespace kite::core
