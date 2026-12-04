/// @file app_image_test.cpp
/// @brief The check on the application's first words, and the boot decision that uses it: an application that cannot
/// start is never started, and the loader then keeps answering.
/// @ingroup kite_tests

#include "loader/app_image.h"
#include "loader/start_rule.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::loader;

/// A header of a normal application on S140 7.3.0: the stack at the end of RAM, the reset handler a little into the
/// application with the Thumb bit set.
ApplicationHeader good() { return {kRamEnd, kS140V7.app_origin + 0x1C1}; }

TEST(AppImage, AnApplicationHeaderThatPointsIntoRamAndIntoItselfIsStartable) {
  EXPECT_TRUE(is_startable(good(), kS140V7));
}

TEST(AppImage, ErasedFlashIsNotStartable) { EXPECT_FALSE(is_startable({0xFFFFFFFFu, 0xFFFFFFFFu}, kS140V7)); }

TEST(AppImage, ZeroWordsAreNotStartable) { EXPECT_FALSE(is_startable({0, 0}, kS140V7)); }

TEST(AppImage, TheStackPointerMustLieInRamOnAWord) {
  ApplicationHeader header = good();
  header.initial_sp = kRamStart;  // the first byte is not a valid top of stack
  EXPECT_FALSE(is_startable(header, kS140V7));
  header.initial_sp = kRamEnd + 4;
  EXPECT_FALSE(is_startable(header, kS140V7));
  header.initial_sp = kRamEnd - 2;  // not word aligned
  EXPECT_FALSE(is_startable(header, kS140V7));
  header.initial_sp = kRamEnd - 8;
  EXPECT_TRUE(is_startable(header, kS140V7));
}

TEST(AppImage, TheResetHandlerMustBeAThumbAddressInsideTheApplicationArea) {
  ApplicationHeader header = good();
  header.reset_handler = kS140V7.app_origin + 0x1C0;  // Thumb bit clear
  EXPECT_FALSE(is_startable(header, kS140V7));
  header.reset_handler = kS140V7.loader_origin + 1;  // inside the loader, not the application
  EXPECT_FALSE(is_startable(header, kS140V7));
  header.reset_handler = kFlashEnd + 1;  // in the bootloader
  EXPECT_FALSE(is_startable(header, kS140V7));
  header.reset_handler = kFlashEnd - 1;  // the last byte of the area
  EXPECT_TRUE(is_startable(header, kS140V7));
  header.reset_handler = kS140V7.app_origin + 1;  // the first
  EXPECT_TRUE(is_startable(header, kS140V7));
}

TEST(AppImage, TheApplicationAreaIsThatOfTheVariant) {
  // A handler between the two variants' application starts is inside the area on 6.1.1 only.
  const ApplicationHeader header{kRamEnd, kS140V6.app_origin + 1};
  EXPECT_TRUE(is_startable(header, kS140V6));
  EXPECT_FALSE(is_startable(header, kS140V7));
}

TEST(BootDecision, AValidStartableApplicationStarts) {
  EXPECT_EQ(decide_boot(false, true, true), StartDecision::APPLICATION);
}

TEST(BootDecision, ARequestForTheLoaderStaysInTheLoader) {
  EXPECT_EQ(decide_boot(true, true, true), StartDecision::LOADER);
}

TEST(BootDecision, NoValidApplicationStaysInTheLoaderWhatEverTheHeaderSays) {
  EXPECT_EQ(decide_boot(false, false, true), StartDecision::LOADER);
  EXPECT_EQ(decide_boot(false, false, false), StartDecision::LOADER);
  EXPECT_EQ(decide_boot(true, false, true), StartDecision::LOADER);
}

TEST(BootDecision, AValidApplicationThatCannotStartIsNotStarted) {
  EXPECT_EQ(decide_boot(false, true, false), StartDecision::LOADER);
  EXPECT_EQ(decide_boot(true, true, false), StartDecision::LOADER);
}

}  // namespace
