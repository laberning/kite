/// @file loader_boot_test.cpp
/// @brief The boot decision of a board over the flash an update leaves: the application starts when the loader holds it
/// whole and it is a program for the chip, and in every other case the loader stays and takes the next update.
/// @ingroup kite_tests

#include "loader/app_image.h"
#include "loader/layout.h"
#include "loader/start_rule.h"
#include "support/loader_harness.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <iterator>

namespace {

using namespace kite;
using loader::StartDecision;
using test::LoaderHarness;
using test::TestImage;

/// The layout the harness's flash stands for: the application starts at the S140 7.3.0 address.
constexpr loader::Layout kLayout = loader::kS140V7;
static_assert(test::TestLayout::APP_ORIGIN == kLayout.app_origin,
              "the harness flash sits where the layout puts the app");

/// An application image of @p length bytes whose first words are a vector table: the stack at the end of RAM and a
/// reset handler @p handler_offset bytes into the application with the Thumb bit set.
TestImage application(size_t length, uint32_t handler_offset) {
  TestImage image = TestImage::of(length, 3);
  const uint32_t words[2] = {loader::kRamEnd, kLayout.app_origin + handler_offset + 1};
  std::memcpy(image.body.data(), words, sizeof(words));
  return image;
}

/// What a boot of the loader decides over the flash of @p harness, asked as the board does: the state page for the
/// record, the application's first words for the header, @p requested for the retained request.
StartDecision boot(LoaderHarness &harness, bool requested) {
  const loader::ApplicationHeader header = loader::header_of(harness.flash.read(kLayout.app_origin));
  return loader::decide_boot(requested, harness.core->application_valid(), loader::is_startable(header, kLayout));
}

TEST(LoaderBoot, AnErasedBoardStaysInTheLoader) {
  LoaderHarness harness;
  EXPECT_EQ(boot(harness, false), StartDecision::LOADER);
}

TEST(LoaderBoot, AnApplicationThatWasUpdatedWholeStartsAtTheNextBoot) {
  LoaderHarness harness;
  const TestImage image = application(3000, 0x100);
  ASSERT_TRUE(harness.update(image).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  EXPECT_EQ(boot(harness, false), StartDecision::APPLICATION);
}

TEST(LoaderBoot, TheRequestOfEnterLoaderKeepsTheLoaderEvenWithAValidApplication) {
  LoaderHarness harness;
  ASSERT_TRUE(harness.update(application(3000, 0x100)).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::SOFT);
  EXPECT_EQ(boot(harness, true), StartDecision::LOADER);
  EXPECT_EQ(boot(harness, false), StartDecision::APPLICATION) << "the request is served once";
}

TEST(LoaderBoot, AnApplicationThatChangedSinceItsRecordWasWrittenIsNeverStarted) {
  LoaderHarness harness;
  ASSERT_TRUE(harness.update(application(3 * loader::kPageBytes, 0x100)).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  ASSERT_EQ(boot(harness, false), StartDecision::APPLICATION);
  ASSERT_TRUE(harness.flash.erase_page(kLayout.app_origin + 2 * loader::kPageBytes));  // a page of the image is lost
  EXPECT_FALSE(harness.core->application_valid());
  EXPECT_EQ(boot(harness, false), StartDecision::LOADER);
}

TEST(LoaderBoot, AnApplicationWrittenWithoutARecordOverAnOldOneIsNeverStarted) {
  LoaderHarness harness;
  ASSERT_TRUE(harness.update(application(1000, 0x100)).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  // A UF2 of an application alone replaces the area and leaves the state page as it was.
  ASSERT_TRUE(harness.flash.erase_page(kLayout.app_origin));
  const TestImage other = application(1000, 0x180);
  ASSERT_TRUE(harness.flash.write_words(kLayout.app_origin, other.body.data(), 1000));
  EXPECT_EQ(boot(harness, false), StartDecision::LOADER);
}

TEST(LoaderBoot, ALoaderThatHoldsABrokenApplicationSaysSoAndRefusesToStartIt) {
  LoaderHarness harness;
  ASSERT_TRUE(harness.update(application(3 * loader::kPageBytes, 0x100)).is_ack(harness.last_seq()));
  ASSERT_TRUE(harness.flash.erase_page(kLayout.app_origin + loader::kPageBytes));
  harness.restart(bridle::ResetCause::POWER_ON);
  uint8_t body[codec::MAX_BODY];
  const size_t length = harness.core->build_ready(0, body, sizeof(body));
  const std::vector<uint8_t> ready(body, body + length);
  const uint8_t app_valid_tlv[] = {static_cast<uint8_t>(bridle::InfoId::APP_VALID), 1, 0};
  EXPECT_NE(std::search(ready.begin(), ready.end(), std::begin(app_valid_tlv), std::end(app_valid_tlv)), ready.end());
  EXPECT_TRUE(harness.exit().is_error(bridle::ErrorCode::NO_APP));
}

TEST(LoaderBoot, TheHashIsTakenOverTheRealSizeOfTheImageUpToTheWholeArea) {
  LoaderHarness harness;
  const TestImage full = application(test::TestLayout::APP_BYTES, 0x100);  // every byte of the area
  ASSERT_TRUE(harness.update(full).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  EXPECT_EQ(boot(harness, false), StartDecision::APPLICATION);
  const TestImage odd = application(2 * loader::kPageBytes + 3, 0x100);  // a length that fills no word
  ASSERT_TRUE(harness.update(odd).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  EXPECT_EQ(boot(harness, false), StartDecision::APPLICATION);
}

TEST(LoaderBoot, ARecordThatNamesMoreThanTheAreaOrNothingIsNeverValid) {
  for (const uint32_t body_bytes : {0u, test::TestLayout::APP_BYTES + 4}) {
    LoaderHarness harness;
    loader::AppRecord record;
    record.body_bytes = body_bytes;
    uint8_t bytes[loader::kRecordBytes];
    loader::encode_record(record, bytes);
    ASSERT_TRUE(harness.flash.write_words(test::TestLayout::STATE_ORIGIN, bytes, sizeof(bytes)));
    EXPECT_FALSE(harness.core->application_valid()) << body_bytes;
  }
}

TEST(LoaderBoot, AnImageWhoseHashMatchesButWhoseVectorTableIsNoProgramIsNeverStarted) {
  LoaderHarness harness;
  TestImage image = TestImage::of(3000, 9);
  const uint32_t words[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};  // the loader checks the hash of the bytes, not what they mean
  std::memcpy(image.body.data(), words, sizeof(words));
  ASSERT_TRUE(harness.update(image).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  ASSERT_TRUE(harness.core->application_valid());
  EXPECT_EQ(boot(harness, false), StartDecision::LOADER);
}

TEST(LoaderBoot, ABoardThatIsStuckWithSuchAnImageTakesTheNextUpdate) {
  LoaderHarness harness;
  TestImage bad = TestImage::of(3000, 9);
  std::memset(bad.body.data(), 0, 8);
  ASSERT_TRUE(harness.update(bad).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  ASSERT_EQ(boot(harness, false), StartDecision::LOADER);
  const TestImage good = application(3000, 0x100);
  EXPECT_TRUE(harness.update(good).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);
  EXPECT_EQ(boot(harness, false), StartDecision::APPLICATION);
}

TEST(LoaderBoot, AnUpdateThatWasBegunAndNeverFinishedLeavesNoApplicationToStart) {
  LoaderHarness harness;
  ASSERT_TRUE(harness.update(application(3000, 0x100)).is_ack(harness.last_seq()));
  const TestImage next = application(5000, 0x200);
  ASSERT_TRUE(harness.begin(next).is_ack(harness.last_seq()));
  ASSERT_TRUE(harness.data(next, 0, 128).is_ack(harness.last_seq()));
  harness.restart(bridle::ResetCause::POWER_ON);  // the power went here
  EXPECT_EQ(boot(harness, false), StartDecision::LOADER);
}

}  // namespace
