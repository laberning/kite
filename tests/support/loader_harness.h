#pragma once

/// @file loader_harness.h
/// @brief Drive the loader's logic on a failing flash: build an image, send the update messages, read the replies.
/// @ingroup kite_tests

#include "bridle_protocol.h"
#include "core/codec/messages.h"
#include "loader/loader_core.h"
#include "loader/sha256.h"
#include "sim/sim_flash.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace kite::test {

/// The flash layout the loader tests use: a state page, then an application area of @ref APP_PAGES pages, at the
/// addresses of an nRF52840 board behind the loader.
struct TestLayout {
  static constexpr uint32_t STATE_ORIGIN = 0x2F000;                          ///< The state page.
  static constexpr uint32_t APP_ORIGIN = STATE_ORIGIN + loader::kPageBytes;  ///< The application.
  static constexpr uint32_t APP_PAGES = 4;                                   ///< Pages the application may take.
  static constexpr uint32_t APP_BYTES = APP_PAGES * loader::kPageBytes;      ///< Bytes the application may take.
  /// The layout as the loader takes it.
  static loader::FlashLayout layout() { return {STATE_ORIGIN, APP_ORIGIN, APP_BYTES}; }
};

/// The board the test loader is for.
inline constexpr const char *TEST_BOARD = "test-board";

/// A firmware image: the application and the header that describes it.
struct TestImage {
  std::vector<uint8_t> body;                  ///< The application.
  std::string board = TEST_BOARD;             ///< The board the header names.
  std::string version = "1.2.3";              ///< The firmware version the header names.
  uint8_t proto_major = 0;                    ///< `app_proto_major`.
  uint8_t proto_minor = bridle::PROTO_MINOR;  ///< `app_proto_minor`: the protocol the build speaks.

  /// An application of @p length bytes whose contents depend on @p seed.
  static TestImage of(size_t length, uint8_t seed = 1) {
    TestImage image;
    image.body.resize(length);
    for (size_t i = 0; i < length; i++)
      image.body[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
    return image;
  }

  /// SHA-256 of the application.
  std::vector<uint8_t> sha256() const {
    loader::Sha256 sha;
    sha.update(body.data(), body.size());
    std::vector<uint8_t> digest(loader::kSha256Bytes);
    sha.finish(digest.data());
    return digest;
  }

  /// The body of the `fw_begin` for this image, `image_header` of the spec.
  std::vector<uint8_t> header() const {
    std::vector<uint8_t> hash = sha256();
    uint8_t board_field[codec::FwBegin::FIELD_BYTES] = {};
    uint8_t version_field[codec::FwBegin::FIELD_BYTES] = {};
    std::memcpy(board_field, board.data(), std::min(board.size(), sizeof(board_field)));
    std::memcpy(version_field, version.data(), std::min(version.size(), sizeof(version_field)));
    codec::FwBegin begin;
    begin.header_version = 1;
    begin.app_proto_major = proto_major;
    begin.app_proto_minor = proto_minor;
    begin.body_bytes = static_cast<uint32_t>(body.size());
    begin.sha256 = hash.data();
    begin.board = board_field;
    begin.fw_version = version_field;
    std::vector<uint8_t> out(bridle::IMAGE_HEADER_BYTES);
    codec::ByteWriter w(out.data(), out.size());
    EXPECT_TRUE(codec::encode(begin, w));
    return out;
  }
};

/// What the loader answered.
struct Answer {
  bool replied = false;       ///< The message was a command and has an answer.
  uint8_t type = 0;           ///< Message type of the answer.
  std::vector<uint8_t> body;  ///< Its body.
  loader::LoaderCore::Action action = loader::LoaderCore::Action::NONE;  ///< What the owner does next.

  /// True for an `ack` of @p seq.
  [[nodiscard]] bool is_ack(uint8_t seq) const {
    return replied && type == static_cast<uint8_t>(bridle::MsgType::ACK) && body.size() == 1 && body[0] == seq;
  }
  /// The decoded `error`, or a default one with code 0 when the answer is none.
  [[nodiscard]] codec::Error error() const {
    codec::Error e;
    if (!replied || type != static_cast<uint8_t>(bridle::MsgType::ERROR) || !codec::decode(body.data(), body.size(), e))
      return {};
    return e;
  }
  /// True when the answer is `error(code)`.
  [[nodiscard]] bool is_error(bridle::ErrorCode code) const {
    return replied && type == static_cast<uint8_t>(bridle::MsgType::ERROR) &&
           error().code == static_cast<uint8_t>(code);
  }
};

/// @brief A loader on a SimFlash, driven one message at a time.
class LoaderHarness {
 public:
  /// A loader of the test board over an erased flash, started because of @p cause.
  explicit LoaderHarness(bridle::ResetCause cause = bridle::ResetCause::POWER_ON);

  /// The loader starts again on the same flash, as after a reset or a power loss.
  void restart(bridle::ResetCause cause) {
    flash.power_up();
    core.emplace(identity(), TestLayout::layout(), flash, cause);
    seq_ = 0;
  }

  /// The identity of the test loader.
  static loader::LoaderIdentity identity() { return {"0.1.0", TEST_BOARD, 1000}; }

  /// Sends one message of @p type with @p body and the next sequence number.
  Answer send(uint8_t type, const std::vector<uint8_t> &body = {}) {
    seq_ = static_cast<uint8_t>(seq_ + 1 == 0 ? 1 : seq_ + 1);
    return send_with_seq(type, seq_, body);
  }
  /// Sends one message with the sequence number @p seq.
  Answer send_with_seq(uint8_t type, uint8_t seq, const std::vector<uint8_t> &body) {
    codec::Message message;
    message.msg_type = type;
    message.seq = seq;
    message.body = body.data();
    message.body_len = static_cast<uint8_t>(body.size());
    loader::LoaderCore::Reply reply;
    Answer answer;
    answer.replied = core->handle(message, reply, answer.action);
    answer.type = reply.type;
    answer.body.assign(reply.body, reply.body + reply.len);
    return answer;
  }
  /// The sequence number of the last message sent.
  [[nodiscard]] uint8_t last_seq() const { return seq_; }

  /// `fw_begin` with the header of @p image.
  Answer begin(const TestImage &image) { return send(static_cast<uint8_t>(bridle::MsgType::FW_BEGIN), image.header()); }
  /// `fw_data` of @p length bytes of @p image from @p offset.
  Answer data(const TestImage &image, size_t offset, size_t length) {
    std::vector<uint8_t> body(4 + length);
    codec::ByteWriter w(body.data(), body.size());
    w.u32(static_cast<uint32_t>(offset));
    w.bytes(image.body.data() + offset, length);
    return send(static_cast<uint8_t>(bridle::MsgType::FW_DATA), body);
  }
  /// `fw_end`.
  Answer end() { return send(static_cast<uint8_t>(bridle::MsgType::FW_END)); }
  /// `loader_exit`.
  Answer exit() { return send(static_cast<uint8_t>(bridle::MsgType::LOADER_EXIT)); }

  /// A whole update of @p image in chunks of @p chunk bytes. @return the answer that was not an `ack`, or the answer
  /// to `fw_end` when every message was acknowledged.
  Answer update(const TestImage &image, size_t chunk = bridle::FW_DATA_MAX_BYTES) {
    Answer answer = begin(image);
    if (!answer.is_ack(last_seq()))
      return answer;
    for (size_t offset = 0; offset < image.body.size(); offset += chunk) {
      answer = data(image, offset, std::min(chunk, image.body.size() - offset));
      if (!answer.is_ack(last_seq()))
        return answer;
    }
    return end();
  }

  /// True when the application area holds @p image from its start.
  [[nodiscard]] bool application_is(const TestImage &image) const {
    return std::memcmp(flash.read(TestLayout::APP_ORIGIN), image.body.data(), image.body.size()) == 0;
  }

  sim::SimFlash flash;                     ///< The flash; tests inject faults here.
  std::optional<loader::LoaderCore> core;  ///< The loader's logic, rebuilt by restart().

 private:
  uint8_t seq_ = 0;  ///< Sequence number of the last message sent.
};

inline LoaderHarness::LoaderHarness(bridle::ResetCause cause)
    : flash(TestLayout::STATE_ORIGIN, 1 + TestLayout::APP_PAGES) {
  restart(cause);
}

}  // namespace kite::test
