/// @file loader_interruption_test.cpp
/// @brief An update that fails or loses power at any erase or write leaves a loader that does not start a broken
/// application and takes the update again.
/// @ingroup kite_tests
///
/// The flash model (sim/sim_flash.h) lets the n-th operation of an update go wrong, in three ways each (nothing done,
/// half done, all but the last word done), for every n. After each of them the loader restarts on the flash the
/// failure left, and the test checks the one property that makes an update safe: **the loader calls an application
/// valid only if the application area holds it in full with the hash its record names.** Then the update runs again
/// from `fw_begin`, as a host does after a lost reply or a power loss (spec §3.3), and must succeed with no word
/// written twice.

#include "support/loader_harness.h"

#include <gtest/gtest.h>

namespace {

using namespace kite;
using sim::SimFlash;
using test::LoaderHarness;
using test::TestImage;
using test::TestLayout;

/// True when the application area holds the application the record names, with the hash the record names.
bool holds_what_the_record_says(LoaderHarness &h, const TestImage &old_image, const TestImage &new_image) {
  loader::AppRecord record;
  if (!h.core->application(record))
    return true;  // nothing is claimed
  loader::Sha256 sha;
  sha.update(h.flash.read(TestLayout::APP_ORIGIN), record.body_bytes);
  uint8_t digest[loader::kSha256Bytes];
  sha.finish(digest);
  if (std::memcmp(digest, record.sha256, loader::kSha256Bytes) != 0)
    return false;  // the record vouches for bytes that are not there
  const bool is_old = old_image.sha256() == std::vector<uint8_t>(record.sha256, record.sha256 + loader::kSha256Bytes);
  const bool is_new = new_image.sha256() == std::vector<uint8_t>(record.sha256, record.sha256 + loader::kSha256Bytes);
  return is_old || is_new;
}

/// Operations an uninterrupted update of @p image over a stored @p old_image takes.
uint32_t operations_of(const TestImage &old_image, const TestImage &image, size_t chunk) {
  LoaderHarness h;
  EXPECT_TRUE(h.update(old_image).is_ack(h.last_seq()));
  h.flash.clear_fault();
  EXPECT_TRUE(h.update(image, chunk).is_ack(h.last_seq()));
  return h.flash.operations();
}

class Interruption : public ::testing::TestWithParam<std::tuple<SimFlash::FaultKind, SimFlash::FaultPoint>> {};

TEST_P(Interruption, AtEveryOperationLeavesALoaderThatStartsOnlyWhatIsWhole) {
  const auto [kind, point] = GetParam();
  const TestImage old_image = TestImage::of(700, 3);
  // Three pages and a bit, in chunks that leave a word open between them.
  struct Run {
    size_t length;
    size_t chunk;
  };
  for (const Run run : {Run{9000, 240}, Run{4101, 101}}) {
    const TestImage image = TestImage::of(run.length, 9);
    const uint32_t total = operations_of(old_image, image, run.chunk);
    ASSERT_GT(total, 10U);
    for (uint32_t n = 0; n < total; n++) {
      SCOPED_TRACE("operation " + std::to_string(n) + " of " + std::to_string(total) + ", chunks of " +
                   std::to_string(run.chunk));
      LoaderHarness h;
      ASSERT_TRUE(h.update(old_image).is_ack(h.last_seq()));
      h.flash.clear_fault();
      h.flash.inject_fault(n, kind, point);
      const test::Answer outcome = h.update(image, run.chunk);
      EXPECT_FALSE(outcome.is_ack(h.last_seq())) << "the injected fault did not reach the update";

      if (kind == SimFlash::FaultKind::POWER_LOSS)
        h.restart(bridle::ResetCause::POWER_ON);  // the device comes back on the flash the loss left
      EXPECT_TRUE(holds_what_the_record_says(h, old_image, image)) << "a valid record over bytes that are not there";
      if (n > 0) {
        // Operation 0 is the one that makes the old application invalid: from the next on, none is valid until the
        // new one is complete.
        EXPECT_FALSE(h.core->application_valid());
      }
      const test::Answer ready = h.send(static_cast<uint8_t>(bridle::MsgType::HELLO));
      EXPECT_EQ(ready.type, static_cast<uint8_t>(bridle::MsgType::READY));

      h.flash.clear_fault();  // and the host starts again at fw_begin
      ASSERT_TRUE(h.update(image, run.chunk).is_ack(h.last_seq())) << "the update cannot be taken again";
      EXPECT_TRUE(h.core->application_valid());
      EXPECT_TRUE(h.application_is(image));
      EXPECT_EQ(h.flash.rewritten_words(), 0U) << "a word was written twice between erases";
    }
  }
}

INSTANTIATE_TEST_SUITE_P(EveryWayItGoesWrong, Interruption,
                         ::testing::Combine(::testing::Values(SimFlash::FaultKind::FAIL,
                                                              SimFlash::FaultKind::POWER_LOSS),
                                            ::testing::Values(SimFlash::FaultPoint::NOTHING, SimFlash::FaultPoint::HALF,
                                                              SimFlash::FaultPoint::ALL_BUT_LAST)));

TEST(Interruption, ALossBeforeTheStatePageIsErasedLeavesTheOldApplicationValidAndWhole) {
  // The one interruption that keeps an application: nothing was touched yet. It still starts, and it is the old one.
  const TestImage old_image = TestImage::of(700, 3);
  LoaderHarness h;
  ASSERT_TRUE(h.update(old_image).is_ack(h.last_seq()));
  h.flash.clear_fault();
  h.flash.inject_fault(0, SimFlash::FaultKind::POWER_LOSS, SimFlash::FaultPoint::NOTHING);
  EXPECT_FALSE(h.begin(TestImage::of(900, 4)).is_ack(h.last_seq()));
  h.restart(bridle::ResetCause::POWER_ON);
  EXPECT_TRUE(h.core->application_valid());
  EXPECT_TRUE(h.application_is(old_image));
}

TEST(Interruption, ALossAfterTheRecordWasWrittenKeepsTheNewApplication) {
  const TestImage image = TestImage::of(900, 4);
  LoaderHarness h;
  ASSERT_TRUE(h.update(image).is_ack(h.last_seq()));
  h.restart(bridle::ResetCause::POWER_ON);  // the power fails right after the ack
  EXPECT_TRUE(h.core->application_valid());
  EXPECT_TRUE(h.application_is(image));
}

TEST(Interruption, AnApplicationPageThatWasCutOffWhileErasingIsNeverCalledValid) {
  // A garbled page inside a stored application (a cut-off erase of the next update): the record would still be there if
  // fw_begin had not erased it first, and the page would be read as application. That is why fw_begin comes first.
  const TestImage old_image = TestImage::of(5000, 3);
  LoaderHarness h;
  ASSERT_TRUE(h.update(old_image).is_ack(h.last_seq()));
  const TestImage image = TestImage::of(5000, 4);
  ASSERT_TRUE(h.begin(image).is_ack(h.last_seq()));
  EXPECT_FALSE(h.core->application_valid()) << "the record is gone before the first application page is erased";
}

}  // namespace
