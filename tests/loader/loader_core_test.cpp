/// @file loader_core_test.cpp
/// @brief The loader's rules of spec §3.3 on a simulated flash: what it answers, in which order it checks, how an
/// update is stored and when an application counts as valid.
/// @ingroup kite_tests

#include "support/loader_harness.h"
#include "support/vectors.h"

#include <gtest/gtest.h>

namespace {

using namespace kite;
using bridle::ErrorCode;
using bridle::MsgType;
using test::Answer;
using test::LoaderHarness;
using test::TestImage;
using test::TestLayout;

constexpr uint8_t BEGIN = static_cast<uint8_t>(MsgType::FW_BEGIN);
constexpr uint8_t DATA = static_cast<uint8_t>(MsgType::FW_DATA);
constexpr uint8_t END = static_cast<uint8_t>(MsgType::FW_END);
constexpr uint8_t EXIT = static_cast<uint8_t>(MsgType::LOADER_EXIT);
constexpr uint8_t HELLO = static_cast<uint8_t>(MsgType::HELLO);

/// The `ready` the loader answers with, decoded: the info TLVs by id.
struct ReadyView {
  codec::Ready ready;
  bool app_valid = false;
  bool has_app_version = false;
  std::string app_version;
  int app_major = -1;
  int app_minor = -1;
  std::string version;
  std::string board;
  int cause = -1;
  int max_reply_ms = -1;
};

ReadyView read_ready(const Answer &answer) {
  ReadyView v;
  EXPECT_EQ(answer.type, static_cast<uint8_t>(MsgType::READY));
  EXPECT_TRUE(codec::decode(answer.body.data(), answer.body.size(), v.ready));
  size_t offset = 0;
  codec::Tlv tlv;
  while (v.ready.info.next(offset, tlv)) {
    const std::string text(reinterpret_cast<const char *>(tlv.value), tlv.len);
    switch (static_cast<bridle::InfoId>(tlv.id)) {
      case bridle::InfoId::FW_VERSION:
        v.version = text;
        break;
      case bridle::InfoId::BOARD:
        v.board = text;
        break;
      case bridle::InfoId::RESET_CAUSE:
        v.cause = tlv.value[0];
        break;
      case bridle::InfoId::APP_VALID:
        v.app_valid = tlv.value[0] == 1;
        break;
      case bridle::InfoId::APP_FW_VERSION:
        v.has_app_version = true;
        v.app_version = text;
        break;
      case bridle::InfoId::APP_PROTO:
        v.app_major = tlv.value[0];
        v.app_minor = tlv.value[1];
        break;
      case bridle::InfoId::MAX_REPLY_MS:
        v.max_reply_ms = tlv.value[0] | (tlv.value[1] << 8);
        break;
      default:
        ADD_FAILURE() << "a loader's ready carries info TLV 0x" << std::hex << int(tlv.id);
        break;
    }
  }
  return v;
}

// === ready ===

TEST(LoaderReady, IsTheLoadersOwnReadyWithNoMcuAndNoCaps) {
  LoaderHarness h(bridle::ResetCause::PIN);
  const Answer answer = h.send(HELLO);
  const ReadyView v = read_ready(answer);
  EXPECT_EQ(v.ready.proto_major, bridle::LOADER_PROTO_MAJOR);
  EXPECT_EQ(v.ready.proto_minor, bridle::LOADER_REVISION);
  EXPECT_EQ(v.ready.cmd_seq, h.last_seq());
  EXPECT_EQ(v.version, "0.1.0");
  EXPECT_EQ(v.board, test::TEST_BOARD);
  EXPECT_EQ(v.cause, static_cast<int>(bridle::ResetCause::PIN));
  EXPECT_EQ(v.max_reply_ms, 1000);
  EXPECT_FALSE(v.app_valid);
  EXPECT_FALSE(v.has_app_version);
  EXPECT_EQ(v.app_major, -1);
}

TEST(LoaderReady, WithoutAnApplicationItIsTheSpecVectorByteForByte) {
  // ready_loader_no_app: board itsybitsy-nrf52840, loader 0.1.0, reset cause pin, no application, reply limit 1000 ms.
  sim::SimFlash flash(TestLayout::STATE_ORIGIN, 1 + TestLayout::APP_PAGES);
  loader::LoaderCore core({"0.1.0", "itsybitsy-nrf52840", 1000}, TestLayout::layout(), flash, bridle::ResetCause::PIN);
  uint8_t body[codec::MAX_BODY];
  const size_t len = core.build_ready(0, body, sizeof(body));
  EXPECT_EQ(std::vector<uint8_t>(body, body + len), test::vector_body("ready_loader_no_app"));
}

TEST(LoaderReady, WithAnApplicationItIsTheSpecVectorByteForByte) {
  // ready_loader_with_app: the same loader after `enter_loader` (reset cause soft), reply limit 30000 ms, and the
  // application 0.2.0 speaking the protocol of the build.
  sim::SimFlash flash(TestLayout::STATE_ORIGIN, 1 + TestLayout::APP_PAGES);
  loader::LoaderCore setup({"0.1.0", "itsybitsy-nrf52840", 30000}, TestLayout::layout(), flash,
                           bridle::ResetCause::SOFT);
  TestImage image = TestImage::of(600);
  image.board = "itsybitsy-nrf52840";
  image.version = "0.2.0";
  // Store the application the way the loader does, through its own messages.
  test::LoaderHarness unused;  // (a second harness would own its flash; the update below is on `flash` directly)
  (void) unused;
  codec::Message message;
  auto send = [&](uint8_t type, const std::vector<uint8_t> &body, uint8_t seq) {
    message.msg_type = type;
    message.seq = seq;
    message.body = body.data();
    message.body_len = static_cast<uint8_t>(body.size());
    loader::LoaderCore::Reply reply;
    loader::LoaderCore::Action action;
    EXPECT_TRUE(setup.handle(message, reply, action));
    EXPECT_EQ(reply.type, static_cast<uint8_t>(MsgType::ACK)) << "message " << int(type);
  };
  send(BEGIN, image.header(), 1);
  for (size_t at = 0; at < image.body.size(); at += 240) {
    std::vector<uint8_t> body(4 + std::min<size_t>(240, image.body.size() - at));
    codec::ByteWriter w(body.data(), body.size());
    w.u32(static_cast<uint32_t>(at));
    w.bytes(image.body.data() + at, body.size() - 4);
    send(DATA, body, static_cast<uint8_t>(2 + at / 240));
  }
  send(END, {}, 9);
  uint8_t body[codec::MAX_BODY];
  const size_t len = setup.build_ready(29, body, sizeof(body));
  EXPECT_EQ(std::vector<uint8_t>(body, body + len), test::vector_body("ready_loader_with_app"));
}

// === What a loader answers ===

TEST(LoaderCommands, EveryCommandThatIsNotTheLoadersIsUnknownType) {
  LoaderHarness h;
  for (unsigned type = 0x01; type < static_cast<unsigned>(MsgType::READY); type++) {
    if (bridle::is_loader_command(static_cast<uint8_t>(type)))
      continue;
    const Answer answer = h.send(static_cast<uint8_t>(type), {});
    EXPECT_TRUE(answer.is_error(ErrorCode::UNKNOWN_TYPE)) << "type 0x" << std::hex << type;
    EXPECT_EQ(answer.error().cmd_seq, h.last_seq());
  }
}

TEST(LoaderCommands, EnterLoaderIsUnknownTypeInTheLoaderItself) {
  LoaderHarness h;
  EXPECT_TRUE(
      h.send(static_cast<uint8_t>(MsgType::ENTER_LOADER), {0x4C, 0x44, 0x52, 0x31}).is_error(ErrorCode::UNKNOWN_TYPE));
}

TEST(LoaderCommands, AMessageThatIsNotACommandIsIgnored) {
  LoaderHarness h;
  for (unsigned type = static_cast<unsigned>(MsgType::READY); type <= 0xFF; type++)
    EXPECT_FALSE(h.send(static_cast<uint8_t>(type), {}).replied) << "type 0x" << std::hex << type;
}

TEST(LoaderCommands, TrailingBytesAreMalformedInEveryMessage) {
  LoaderHarness h;
  const TestImage image = TestImage::of(12);
  std::vector<uint8_t> header = image.header();
  header.push_back(0);
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::MALFORMED));
  EXPECT_TRUE(h.send(HELLO, {0}).is_error(ErrorCode::MALFORMED));
  EXPECT_TRUE(h.send(END, {0}).is_error(ErrorCode::MALFORMED));
  EXPECT_TRUE(h.send(EXIT, {0}).is_error(ErrorCode::MALFORMED));
}

// === fw_begin ===

TEST(LoaderBegin, AnAcceptedHeaderIsAckedAndAnUpdateIsBegun) {
  LoaderHarness h;
  EXPECT_TRUE(h.begin(TestImage::of(100)).is_ack(h.last_seq()));
}

TEST(LoaderBegin, AWrongMagicOrALengthOtherThanTheHeaderIsMalformed) {
  LoaderHarness h;
  std::vector<uint8_t> header = TestImage::of(100).header();
  header[0] ^= 0xFF;
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::MALFORMED));
  header = TestImage::of(100).header();
  header.pop_back();
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::MALFORMED));
  EXPECT_TRUE(h.send(BEGIN, {}).is_error(ErrorCode::MALFORMED));
}

TEST(LoaderBegin, AHeaderVersionOtherThanOneIsBadImage) {
  LoaderHarness h;
  std::vector<uint8_t> header = TestImage::of(100).header();
  header[4] = 2;  // header_version, right behind the magic
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::BAD_IMAGE));
  header[4] = 0;
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::BAD_IMAGE));
}

TEST(LoaderBegin, ALengthOfZeroOrOneThatDoesNotFitIsBadImage) {
  LoaderHarness h;
  TestImage image = TestImage::of(100);
  std::vector<uint8_t> header = image.header();
  const size_t body_bytes_at = 7;  // magic (4), header_version, app_proto_major, app_proto_minor
  header[body_bytes_at] = header[body_bytes_at + 1] = header[body_bytes_at + 2] = header[body_bytes_at + 3] = 0;
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::BAD_IMAGE));
  const uint32_t too_long = TestLayout::APP_BYTES + 1;
  std::memcpy(&header[body_bytes_at], &too_long, 4);  // the host is little endian
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::BAD_IMAGE));
}

TEST(LoaderBegin, ALengthOfExactlyTheRoomFits) {
  LoaderHarness h;
  const TestImage image = TestImage::of(TestLayout::APP_BYTES);
  EXPECT_TRUE(h.update(image, 240).is_ack(h.last_seq()));
  EXPECT_TRUE(h.application_is(image));
}

TEST(LoaderBegin, ABoardOtherThanTheLoadersIsWrongBoard) {
  LoaderHarness h;
  TestImage image = TestImage::of(100);
  image.board = "other-board";
  EXPECT_TRUE(h.begin(image).is_error(ErrorCode::WRONG_BOARD));
  image.board = "test-boar";  // a prefix of the name is not the name
  EXPECT_TRUE(h.begin(image).is_error(ErrorCode::WRONG_BOARD));
  image.board = "test-board-";
  EXPECT_TRUE(h.begin(image).is_error(ErrorCode::WRONG_BOARD));
}

TEST(LoaderBegin, TheChecksRunInTheOrderLayoutHeaderBoard) {
  LoaderHarness h;
  TestImage image = TestImage::of(100);
  image.board = "other-board";
  std::vector<uint8_t> header = image.header();
  header[4] = 2;  // both a bad header and a wrong board: the header is judged first
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::BAD_IMAGE));
  header.push_back(0);  // and a layout failure comes before both
  EXPECT_TRUE(h.send(BEGIN, header).is_error(ErrorCode::MALFORMED));
}

TEST(LoaderBegin, ARefusedHeaderChangesNothing) {
  LoaderHarness h;
  const TestImage old_image = TestImage::of(500, 3);
  ASSERT_TRUE(h.update(old_image).is_ack(h.last_seq()));
  const uint32_t erases = h.flash.erase_count();
  TestImage other = TestImage::of(500, 4);
  other.board = "other-board";
  EXPECT_TRUE(h.begin(other).is_error(ErrorCode::WRONG_BOARD));
  EXPECT_TRUE(h.core->application_valid());
  EXPECT_EQ(h.flash.erase_count(), erases);
  EXPECT_TRUE(h.exit().is_ack(h.last_seq()));
}

TEST(LoaderBegin, AnAcceptedHeaderInvalidatesTheStoredApplicationBeforeAnythingIsWritten) {
  LoaderHarness h;
  const TestImage old_image = TestImage::of(500, 3);
  ASSERT_TRUE(h.update(old_image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.core->application_valid());
  ASSERT_TRUE(h.begin(TestImage::of(500, 4)).is_ack(h.last_seq()));
  EXPECT_FALSE(h.core->application_valid());
  EXPECT_TRUE(h.application_is(old_image)) << "no application page is erased before the first chunk";
  EXPECT_TRUE(h.exit().is_error(ErrorCode::NO_APP));
  EXPECT_FALSE(read_ready(h.send(HELLO)).app_valid);
}

TEST(LoaderBegin, ASecondBeginStartsTheUpdateOver) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 240, 240).is_ack(h.last_seq()));
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));  // again, from offset 0
  const Answer late = h.data(image, 480, 240);
  EXPECT_TRUE(late.is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_EQ(late.error().expected_offset, 0U);
  EXPECT_TRUE(h.update(image).is_ack(h.last_seq()));
  EXPECT_TRUE(h.application_is(image));
}

// === fw_data ===

TEST(LoaderData, AChunkAtTheNextOffsetIsAcked) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  EXPECT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  EXPECT_TRUE(h.data(image, 240, 100).is_ack(h.last_seq()));
}

TEST(LoaderData, AChunkOfZeroOrTooManyBytesIsOutOfRangeNamingTheDataField) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  const Answer empty = h.send(DATA, {0, 0, 0, 0});
  EXPECT_TRUE(empty.is_error(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(empty.error().detail, bridle::field::fw_data::DATA);
  std::vector<uint8_t> big(4 + bridle::FW_DATA_MAX_BYTES + 1, 0xAB);
  big[0] = big[1] = big[2] = big[3] = 0;
  const Answer too_big = h.send(DATA, big);
  EXPECT_TRUE(too_big.is_error(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(too_big.error().detail, bridle::field::fw_data::DATA);
}

TEST(LoaderData, TheLengthIsCheckedBeforeTheOffsetAndBeforeWhetherAnUpdateIsBegun) {
  LoaderHarness h;  // no update begun, and a chunk at offset 7 that is empty
  EXPECT_TRUE(h.send(DATA, {7, 0, 0, 0}).is_error(ErrorCode::OUT_OF_RANGE));
}

TEST(LoaderData, AChunkShorterThanItsOffsetFieldIsMalformed) {
  LoaderHarness h;
  EXPECT_TRUE(h.send(DATA, {0, 0, 0}).is_error(ErrorCode::MALFORMED));
}

TEST(LoaderData, AChunkWhenNoUpdateIsBegunIsOutOfOrderExpectingZero) {
  LoaderHarness h;
  const Answer answer = h.data(TestImage::of(100), 0, 10);
  EXPECT_TRUE(answer.is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_EQ(answer.error().expected_offset, 0U);
}

TEST(LoaderData, AChunkAtAnotherOffsetIsOutOfOrderNamingTheOffsetExpectedAndChangesNothing) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  Answer gap = h.data(image, 480, 240);  // skips ahead
  EXPECT_TRUE(gap.is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_EQ(gap.error().expected_offset, 240U);
  EXPECT_EQ(gap.error().detail, 0);
  gap = h.data(image, 100, 100);  // goes back
  EXPECT_TRUE(gap.is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_EQ(gap.error().expected_offset, 240U);
  EXPECT_TRUE(h.data(image, 240, 240).is_ack(h.last_seq())) << "the update goes on";
}

TEST(LoaderData, AChunkThatRepeatsTheLastOneIsAckedAgainAndNotWrittenTwice) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 240, 240).is_ack(h.last_seq()));
  const uint32_t operations = h.flash.operations();
  EXPECT_TRUE(h.data(image, 240, 240).is_ack(h.last_seq()));
  EXPECT_EQ(h.flash.operations(), operations) << "the repeat touched the flash";
  EXPECT_TRUE(h.data(image, 480, 240).is_ack(h.last_seq()));
  EXPECT_TRUE(h.data(image, 720, 240).is_ack(h.last_seq()));
  EXPECT_TRUE(h.data(image, 960, 40).is_ack(h.last_seq()));
  EXPECT_TRUE(h.end().is_ack(h.last_seq()));
  EXPECT_EQ(h.flash.rewritten_words(), 0U);
  EXPECT_TRUE(h.application_is(image));
}

TEST(LoaderData, ARepeatMustHaveTheSameOffsetAndTheSameLength) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  EXPECT_TRUE(h.data(image, 0, 100).is_error(ErrorCode::OUT_OF_ORDER)) << "a shorter piece of the last chunk is not it";
}

TEST(LoaderData, AChunkPastTheEndOfTheApplicationIsOutOfRangeNamingTheDataField) {
  LoaderHarness h;
  const TestImage image = TestImage::of(300);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  const TestImage longer = TestImage::of(400);
  const Answer past = h.data(longer, 240, 100);  // 60 bytes are left
  EXPECT_TRUE(past.is_error(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(past.error().detail, bridle::field::fw_data::DATA);
  EXPECT_TRUE(h.data(image, 240, 60).is_ack(h.last_seq())) << "the refused chunk changed nothing";
}

TEST(LoaderData, ChunksOfEveryAwkwardSizeLeaveTheApplicationIntact) {
  // Lengths that are no multiple of a word leave bytes waiting for the next chunk, and one last partial word at the
  // end.
  for (const size_t chunk : {1U, 2U, 3U, 5U, 7U, 13U, 64U, 239U, 240U}) {
    for (const size_t length : {1U, 4U, 5U, 11U, 4095U, 4096U, 4097U, 9001U}) {
      LoaderHarness h;
      const TestImage image = TestImage::of(length);
      ASSERT_TRUE(h.update(image, chunk).is_ack(h.last_seq())) << "chunks of " << chunk << ", " << length << " bytes";
      EXPECT_TRUE(h.application_is(image)) << "chunks of " << chunk << ", " << length << " bytes";
      EXPECT_EQ(h.flash.rewritten_words(), 0U);
    }
  }
}

TEST(LoaderData, TheBytesAfterTheEndOfTheApplicationInItsLastWordAreLeftErased) {
  LoaderHarness h;
  const TestImage image = TestImage::of(10);
  ASSERT_TRUE(h.update(image).is_ack(h.last_seq()));
  EXPECT_EQ(h.flash.read(TestLayout::APP_ORIGIN)[10], loader::kErasedByte);
  EXPECT_EQ(h.flash.read(TestLayout::APP_ORIGIN)[11], loader::kErasedByte);
}

TEST(LoaderData, EachApplicationPageIsErasedOnceJustBeforeItIsFirstWritten) {
  LoaderHarness h;
  const TestImage image = TestImage::of(2 * loader::kPageBytes + 10);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  EXPECT_EQ(h.flash.erase_count(), 0U) << "fw_begin on an erased state page erases nothing";
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  EXPECT_EQ(h.flash.erase_count(), 1U);
  for (size_t at = 240; at < image.body.size(); at += 240)
    ASSERT_TRUE(h.data(image, at, std::min<size_t>(240, image.body.size() - at)).is_ack(h.last_seq()));
  EXPECT_EQ(h.flash.erase_count(), 3U);
}

// === fw_end and loader_exit ===

TEST(LoaderEnd, WithNoUpdateBegunItIsOutOfOrderExpectingZero) {
  LoaderHarness h;
  const Answer answer = h.end();
  EXPECT_TRUE(answer.is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_EQ(answer.error().expected_offset, 0U);
}

TEST(LoaderEnd, BeforeTheWholeApplicationWasSentItIsOutOfOrderNamingTheOffsetExpected) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  const Answer answer = h.end();
  EXPECT_TRUE(answer.is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_EQ(answer.error().expected_offset, 240U);
  EXPECT_FALSE(h.core->application_valid());
  EXPECT_TRUE(h.data(image, 240, 240).is_ack(h.last_seq())) << "the update goes on";
}

TEST(LoaderEnd, AMatchingHashMarksTheApplicationValidAcksAndAsksForItsStart) {
  LoaderHarness h;
  TestImage image = TestImage::of(1000);
  image.version = "9.8.7-test";
  image.proto_major = 0;
  image.proto_minor = 12;
  const Answer end = h.update(image);
  EXPECT_TRUE(end.is_ack(h.last_seq()));
  EXPECT_EQ(end.action, loader::LoaderCore::Action::START_APPLICATION);
  loader::AppRecord record;
  ASSERT_TRUE(h.core->application(record));
  EXPECT_EQ(record.body_bytes, 1000U);
  EXPECT_EQ(std::string(record.version, record.version_len), "9.8.7-test");
  const ReadyView v = read_ready(h.send(HELLO));
  EXPECT_TRUE(v.app_valid);
  EXPECT_EQ(v.app_version, "9.8.7-test");
  EXPECT_EQ(v.app_major, 0);
  EXPECT_EQ(v.app_minor, 12);
}

TEST(LoaderEnd, AWrongHashIsBadHashAndLeavesNoValidApplication) {
  LoaderHarness h;
  const TestImage good = TestImage::of(500, 3);
  ASSERT_TRUE(h.update(good).is_ack(h.last_seq()));  // an application is stored: the bad update replaces it
  TestImage image = TestImage::of(500, 5);
  std::vector<uint8_t> header = image.header();
  header[12] ^= 0xFF;  // a byte of the hash (it starts at 11)
  ASSERT_TRUE(h.send(BEGIN, header).is_ack(h.last_seq()));
  for (size_t at = 0; at < 500; at += 240)
    ASSERT_TRUE(h.data(image, at, std::min<size_t>(240, 500 - at)).is_ack(h.last_seq()));
  const Answer end = h.end();
  EXPECT_TRUE(end.is_error(ErrorCode::BAD_HASH));
  EXPECT_EQ(end.action, loader::LoaderCore::Action::NONE);
  EXPECT_FALSE(h.core->application_valid());
  EXPECT_TRUE(h.exit().is_error(ErrorCode::NO_APP));
  const Answer again = h.end();  // the update is over
  EXPECT_TRUE(again.is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_EQ(again.error().expected_offset, 0U);
  EXPECT_FALSE(read_ready(h.send(HELLO)).has_app_version);
  EXPECT_TRUE(h.update(image).is_error(ErrorCode::BAD_IMAGE) == false);  // a complete update restores an application
  EXPECT_TRUE(h.core->application_valid());
}

TEST(LoaderExit, WithAValidApplicationItAcksAndAsksForItsStart) {
  LoaderHarness h;
  ASSERT_TRUE(h.update(TestImage::of(100)).is_ack(h.last_seq()));
  const Answer answer = h.exit();
  EXPECT_TRUE(answer.is_ack(h.last_seq()));
  EXPECT_EQ(answer.action, loader::LoaderCore::Action::START_APPLICATION);
}

TEST(LoaderExit, WithoutOneItIsNoAppAndTheLoaderStays) {
  LoaderHarness h;
  const Answer answer = h.exit();
  EXPECT_TRUE(answer.is_error(ErrorCode::NO_APP));
  EXPECT_EQ(answer.action, loader::LoaderCore::Action::NONE);
}

TEST(LoaderExit, TheStateSurvivesARestart) {
  LoaderHarness h;
  ASSERT_TRUE(h.update(TestImage::of(100)).is_ack(h.last_seq()));
  h.restart(bridle::ResetCause::PIN);
  EXPECT_TRUE(h.core->application_valid());
  EXPECT_TRUE(read_ready(h.send(HELLO)).app_valid);
}

// === Flash faults ===

TEST(LoaderFlashFail, AFailedChunkWriteEndsTheUpdateAndLeavesNoValidApplication) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  h.flash.clear_fault();
  // Operations from here: 0 is the erase of the first page, 1 and 2 the writes of the first two chunks.
  h.flash.inject_fault(2, sim::SimFlash::FaultKind::FAIL, sim::SimFlash::FaultPoint::HALF);
  ASSERT_TRUE(h.data(image, 0, 240).is_ack(h.last_seq()));
  const Answer failed = h.data(image, 240, 240);
  EXPECT_TRUE(failed.is_error(ErrorCode::FLASH_FAIL));
  EXPECT_FALSE(h.core->application_valid());
  EXPECT_TRUE(h.data(image, 480, 240).is_error(ErrorCode::OUT_OF_ORDER)) << "the update is over";
  EXPECT_TRUE(h.update(image).is_ack(h.last_seq())) << "a new update works";
}

TEST(LoaderFlashFail, AFailedEraseOfThePageForTheFirstChunkIsAFlashFail) {
  LoaderHarness h;
  const TestImage image = TestImage::of(1000);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  h.flash.clear_fault();
  h.flash.inject_fault(0, sim::SimFlash::FaultKind::FAIL, sim::SimFlash::FaultPoint::NOTHING);
  const Answer failed = h.data(image, 0, 240);
  EXPECT_TRUE(failed.is_error(ErrorCode::FLASH_FAIL));
  EXPECT_EQ(failed.error().detail, static_cast<uint16_t>(loader::FlashFailStage::ERASE_APPLICATION));
}

TEST(LoaderFlashFail, AFailedEraseOfTheStatePageForBeginIsAFlashFailAndTheUpdateIsNotBegun) {
  LoaderHarness h;
  const TestImage old_image = TestImage::of(500, 3);
  ASSERT_TRUE(h.update(old_image).is_ack(h.last_seq()));
  h.flash.clear_fault();
  h.flash.inject_fault(0, sim::SimFlash::FaultKind::FAIL, sim::SimFlash::FaultPoint::HALF);
  const Answer failed = h.begin(TestImage::of(500, 4));
  EXPECT_TRUE(failed.is_error(ErrorCode::FLASH_FAIL));
  EXPECT_EQ(failed.error().detail, static_cast<uint16_t>(loader::FlashFailStage::ERASE_STATE));
  EXPECT_TRUE(h.data(TestImage::of(500, 4), 0, 10).is_error(ErrorCode::OUT_OF_ORDER));
  EXPECT_FALSE(h.core->application_valid()) << "the erase that failed left no valid record";
}

TEST(LoaderFlashFail, AFailedRecordWriteIsAFlashFailAndTheApplicationStaysInvalid) {
  LoaderHarness h;
  const TestImage image = TestImage::of(100);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  ASSERT_TRUE(h.data(image, 0, 100).is_ack(h.last_seq()));
  h.flash.clear_fault();
  h.flash.inject_fault(0, sim::SimFlash::FaultKind::FAIL, sim::SimFlash::FaultPoint::ALL_BUT_LAST);  // the record
  const Answer failed = h.end();
  EXPECT_TRUE(failed.is_error(ErrorCode::FLASH_FAIL));
  EXPECT_EQ(failed.error().detail, static_cast<uint16_t>(loader::FlashFailStage::WRITE_RECORD));
  EXPECT_FALSE(h.core->application_valid());
}

}  // namespace
