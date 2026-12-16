#pragma once

/// @file loader.h
/// @brief The loader on a link: reads commands from the host, answers them one at a time and says when the
/// application is to start.
/// @ingroup kite_loader

#include "core/codec/frame.h"
#include "hal/link_hal.h"
#include "loader_core.h"

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// @brief The loader's main loop body over one link.
///
/// It deframes what the link delivers, hands each message to LoaderCore and stages the reply, which leaves through the
/// link as it accepts bytes. The next command is taken only after the reply has left (a loader works on one command at
/// a time, and a host waits for the reply before it sends the next), so no input is dropped for want of room and a
/// held link cannot make the loader lose a reply. The message counter (spec §2.2) starts at 0 with the boot `ready`.
///
/// After a reply that asks for it, start_application_due() turns true once that reply has left and the link's
/// transmitter is idle; the owner then starts the application. Until then the loader takes no more commands.
class Loader {
 public:
  /// A loader that runs @p core over @p link.
  Loader(LoaderCore &core, hal::LinkHal &link) : core_(core), link_(link) {}

  /// Stages the unsolicited `ready` (message counter 0) that announces the boot. Call it once before poll().
  void start();

  /// One pass: offers staged bytes to the link and, when nothing is staged, takes commands from it.
  void poll();

  /// True once the reply that preceded the start of the application has left the link.
  [[nodiscard]] bool start_application_due() const { return start_pending_ && out_len_ == 0 && link_.tx_idle(); }

 private:
  /// Bytes read from the link at once.
  static constexpr size_t kInChunk = 64;

  /// Frames @p type with @p body and the next message counter into the staging buffer, which is empty.
  void stage_(uint8_t type, const uint8_t *body, size_t length);
  /// Offers the staged bytes to the link once.
  void flush_();
  /// Handles the message the deframer holds and stages its reply.
  void dispatch_();

  LoaderCore &core_;                         ///< The logic.
  hal::LinkHal &link_;                       ///< The host link.
  codec::Deframer deframer_;                 ///< Splits the incoming stream into messages.
  uint8_t in_[kInChunk] = {};                ///< Bytes read from the link and not yet fed to the deframer.
  size_t in_len_ = 0;                        ///< Bytes in @ref in_.
  size_t in_pos_ = 0;                        ///< Next byte of @ref in_ to feed.
  uint8_t out_[codec::MAX_LINK_FRAME] = {};  ///< The frame being written, its leading delimiter included.
  size_t out_len_ = 0;                       ///< Bytes in @ref out_; 0 when nothing is staged.
  size_t out_pos_ = 0;                       ///< Bytes of @ref out_ the link has taken.
  uint8_t counter_ = 0;                      ///< Message counter of the next message written (spec §2.2).
  bool start_pending_ = false;               ///< A reply was staged that is followed by the start of the application.
};

}  // namespace kite::loader
