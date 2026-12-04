/// @file flash_window_test.cpp
/// @brief The window a flash driver confines itself to: the state page and the application area, never the loader, the
/// SoftDevice or the bootloader.
/// @ingroup kite_tests

#include "loader/flash_window.h"
#include "loader/layout.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::loader;

constexpr Layout kLayout = kS140V7;
constexpr FlashWindow window(kLayout.flash_layout());

TEST(FlashWindow, TheStatePageAndTheApplicationPagesMayBeErased) {
  EXPECT_TRUE(window.allows_erase(kLayout.state_origin()));
  EXPECT_TRUE(window.allows_erase(kLayout.app_origin));
  EXPECT_TRUE(window.allows_erase(kFlashEnd - kPageBytes));
}

TEST(FlashWindow, TheLoaderTheSoftDeviceAndTheBootloaderMayNotBeErased) {
  EXPECT_FALSE(window.allows_erase(kLayout.loader_origin));                // the loader's first page
  EXPECT_FALSE(window.allows_erase(kLayout.state_origin() - kPageBytes));  // the loader's last page
  EXPECT_FALSE(window.allows_erase(0));                                    // the MBR
  EXPECT_FALSE(window.allows_erase(kLayout.loader_origin - kPageBytes));   // the SoftDevice
  EXPECT_FALSE(window.allows_erase(kFlashEnd));                            // the bootloader
  EXPECT_FALSE(window.allows_erase(0xFFFFF000));                           // nowhere
}

TEST(FlashWindow, AnEraseIsPageAligned) {
  EXPECT_FALSE(window.allows_erase(kLayout.app_origin + 4));
  EXPECT_FALSE(window.allows_erase(kLayout.app_origin + kPageBytes - 1));
}

TEST(FlashWindow, WordsInsideTheWindowMayBeWritten) {
  EXPECT_TRUE(window.allows_write(kLayout.state_origin(), 88));
  EXPECT_TRUE(window.allows_write(kLayout.app_origin, 128));
  EXPECT_TRUE(window.allows_write(kFlashEnd - 4, 4));  // the last word
}

TEST(FlashWindow, AWriteMayNotLeaveTheWindowOnEitherSide) {
  EXPECT_FALSE(window.allows_write(kLayout.state_origin() - 4, 4));  // the loader's last word
  EXPECT_FALSE(window.allows_write(kLayout.state_origin() - 4, 8));  // from the loader into the state page
  EXPECT_FALSE(window.allows_write(kFlashEnd - 4, 8));               // from the application into the bootloader
  EXPECT_FALSE(window.allows_write(kFlashEnd, 4));
  EXPECT_FALSE(window.allows_write(kLayout.app_origin, kLayout.app_bytes() + 4));  // longer than the area
}

TEST(FlashWindow, AWriteIsWordAlignedAndNotEmpty) {
  EXPECT_FALSE(window.allows_write(kLayout.app_origin + 2, 4));
  EXPECT_FALSE(window.allows_write(kLayout.app_origin, 6));
  EXPECT_FALSE(window.allows_write(kLayout.app_origin, 0));
}

TEST(FlashWindow, ALengthThatWouldWrapTheAddressIsRefused) {
  EXPECT_FALSE(window.allows_write(kLayout.app_origin, 0xFFFFFFFCu));
}

}  // namespace
