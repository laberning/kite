#pragma once

/// @file loader_core.h
/// @brief The loader's protocol and update logic: what it answers, and how it stores, checks and validates an
/// application. No hardware, no clock, no link: it runs on the board and in the simulator alike.
/// @ingroup kite_loader
///
/// **What the loader serves** (spec §3.3): `hello`, `fw_begin`, `fw_data`, `fw_end` and `loader_exit`. Every other
/// command is `error(unknown_type)` and every message that is not a command is ignored. A command is checked in the
/// order of spec §2.2: the known type, the body layout (a loader refuses trailing bytes), then the values.
///
/// **The one rule that makes an interrupted update safe.** The application is valid exactly when the state page holds
/// a complete record (state_record.h). `fw_begin` erases that page before it touches anything else, `fw_end` writes the
/// record after the hash of what was stored matched, and nothing else writes the page. So whenever the power fails,
/// the page says "valid" only for an application that was stored in full and checked, and says nothing else: an
/// update that was cut off leaves the loader with no valid application, which a host sees in the `ready` it sends at
/// the next boot and answers by starting again at `fw_begin`.
///
/// **Flash use.** The application area is erased a page at a time just before the first chunk that reaches the page,
/// so `fw_begin` stays quick (it erases at most the state page) and no chunk waits for more than one page. Words are
/// written once between erases: bytes that do not fill a word wait in RAM for the next chunk (or, at `fw_end`, for the
/// padding), and a chunk that repeats the last one is acknowledged without being written.

#include "core/codec/frame.h"
#include "bridle_protocol.h"
#include "flash.h"
#include "state_record.h"

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// What the loader reports about itself in `ready`.
struct LoaderIdentity {
  const char *version{""};   ///< `fw_version` of the loader (ASCII, at most 32 bytes).
  const char *board{""};     ///< `board` the loader is for; an image states the same name (ASCII, at most 32 bytes).
  uint16_t max_reply_ms{0};  ///< `max_reply_ms`: the longest any command takes, 1 to 30000 (spec §3.3).
};

/// Codes of `flash_fail`'s `detail` (spec §3.3 leaves them to the port).
enum class FlashFailStage : uint16_t {
  ERASE_STATE = 1,        ///< Erasing the state page for `fw_begin`.
  ERASE_APPLICATION = 2,  ///< Erasing an application page for a chunk.
  WRITE_APPLICATION = 3,  ///< Writing the application's words.
  WRITE_RECORD = 4,       ///< Writing the state record at `fw_end`.
};

/// @brief The loader's logic over a Flash.
///
/// One object per boot of the loader; the update in progress is its only state besides the flash. Not thread-safe
/// and never blocking beyond the flash operations it calls.
class LoaderCore {
 public:
  /// What the owner does after a command.
  enum class Action : uint8_t {
    NONE,               ///< Nothing.
    START_APPLICATION,  ///< The `ack` of the reply goes out, then the application starts (`fw_end`, `loader_exit`).
  };

  /// The reply to one command: a message type and its encoded body.
  struct Reply {
    uint8_t type{0};                     ///< `bridle::MsgType` of the reply.
    uint8_t body[codec::MAX_BODY] = {};  ///< The encoded body.
    size_t len{0};                       ///< Bytes used in @ref body.
  };

  /// A loader that reports @p identity, keeps its data in @p layout on @p flash and says it started because of @p
  /// cause.
  /// @p layout must be valid(); the owner checks that once.
  LoaderCore(const LoaderIdentity &identity, const FlashLayout &layout, Flash &flash, bridle::ResetCause cause)
      : identity_(identity), layout_(layout), flash_(flash), cause_(cause) {}

  /// True when the application is valid: the state page holds a complete record and the SHA-256 of the application area
  /// as it reads now, over the record's length, is the record's. This is the hash of the whole stored image, taken
  /// at every call (about 0.15 s for a 100 KB image at 64 MHz, at most about a second for the longest the layout
  /// allows), so a boot, a `ready` and `loader_exit` all see the application as it is in flash.
  [[nodiscard]] bool application_valid() const;

  /// The record of the valid application (see application_valid()), when there is one.
  [[nodiscard]] bool application(AppRecord &record) const;

  /// Encodes the loader's `ready` body for @p cmd_seq (0 for the boot `ready`) into @p out. @return its length, or 0
  /// when it does not fit @p capacity.
  size_t build_ready(uint8_t cmd_seq, uint8_t *out, size_t capacity) const;

  /// Handles one message of the host. @return true when @p reply holds the answer; false for a message that is not a
  /// command, which a loader ignores. @p action tells what the owner does once the reply has left.
  bool handle(const codec::Message &message, Reply &reply, Action &action);

 private:
  /// The update in progress (spec §3.3: whether one is begun, its header and the next offset expected).
  struct Update {
    bool active{false};      ///< `fw_begin` was accepted and the update is neither over nor failed.
    uint32_t body_bytes{0};  ///< Length of the application, from the header.
    uint8_t proto_major{0};  ///< From the header.
    uint8_t proto_minor{0};  ///< From the header.
    uint8_t version_len{0};  ///< Bytes of @ref version in use.
    char version[AppRecord::kVersionBytes] = {};  ///< The image's firmware version.
    uint8_t sha256[kSha256Bytes] = {};            ///< The hash the stored application must have.
    uint32_t next_offset{
        0};                ///< The offset of the next chunk expected; every byte before it is in flash or in @ref tail.
    bool has_last{false};  ///< A chunk was acknowledged: @ref last_offset and @ref last_len hold it.
    uint32_t last_offset{0};        ///< Offset of the last acknowledged chunk.
    size_t last_len{0};             ///< Length of the last acknowledged chunk.
    uint32_t erased_end{0};         ///< Application bytes from the start that were erased, a multiple of `kPageBytes`.
    uint8_t tail[kWordBytes] = {};  ///< The bytes behind the last whole word, waiting for the rest of it.
    size_t tail_len{0};             ///< Bytes in @ref tail, below `kWordBytes`.
  };

  /// Sets @p reply to an `ack` of @p seq.
  static void ack_(uint8_t seq, Reply &reply);
  /// Sets @p reply to an `error` of @p seq.
  static void error_(uint8_t seq, bridle::ErrorCode code, uint16_t detail, Reply &reply);
  /// Sets @p reply to `error(out_of_order)` naming @p expected_offset.
  static void out_of_order_(uint8_t seq, uint32_t expected_offset, Reply &reply);
  /// Sets @p reply to `error(flash_fail)` for @p stage.
  static void flash_fail_(uint8_t seq, FlashFailStage stage, Reply &reply);

  /// `fw_begin`.
  void begin_(const codec::Message &message, Reply &reply);
  /// `fw_data`.
  void data_(const codec::Message &message, Reply &reply);
  /// `fw_end`.
  void end_(const codec::Message &message, Reply &reply, Action &action);
  /// `loader_exit`.
  void exit_(const codec::Message &message, Reply &reply, Action &action);

  /// Erases the application pages up to @p end (bytes from the start of the application) that were not erased yet.
  /// @return false when the flash refused one.
  bool erase_through_(uint32_t end);
  /// Writes whole words that begin at byte @p offset of the application, erasing the pages they reach first.
  /// @return the stage that failed, or nothing.
  bool store_words_(uint32_t offset, const uint8_t *words, size_t length, FlashFailStage &failed);
  /// SHA-256 of the first @p length bytes of the application area as they read now, into @p digest.
  void hash_application_(uint32_t length, uint8_t *digest) const;
  /// True when every byte of the state page reads erased.
  [[nodiscard]] bool state_page_erased_() const;

  LoaderIdentity identity_;   ///< What `ready` says.
  FlashLayout layout_;        ///< Where the data lives.
  Flash &flash_;              ///< The flash.
  bridle::ResetCause cause_;  ///< Why the loader started, for `ready`.
  Update update_;             ///< The update in progress, if any.
};

}  // namespace kite::loader
