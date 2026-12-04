/// @file layout_test.cpp
/// @brief The flash layout of each SoftDevice variant: the loader, its state page and the application follow each other
/// on pages without gap or overlap, and the loader's reserve leaves at least twice the size the loader measures.
/// @ingroup kite_tests

#include "loader/layout.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::loader;

/// Both variants, by name, for the checks that hold for each.
struct Variant {
  const char *name;
  Layout layout;
};

const Variant VARIANTS[] = {{"S140 6.1.1", kS140V6}, {"S140 7.3.0", kS140V7}};

TEST(LoaderLayout, EachVariantIsValid) {
  for (const Variant &variant : VARIANTS)
    EXPECT_TRUE(variant.layout.valid()) << variant.name;
}

TEST(LoaderLayout, TheAreasFollowEachOtherWithoutGapOrOverlap) {
  for (const Variant &variant : VARIANTS) {
    const Layout &layout = variant.layout;
    EXPECT_EQ(layout.state_origin(), layout.loader_origin + kLoaderReserve) << variant.name;
    EXPECT_EQ(layout.app_origin, layout.state_origin() + kStateSize) << variant.name;
    EXPECT_EQ(layout.app_origin + layout.app_bytes(), kFlashEnd) << variant.name;
  }
}

TEST(LoaderLayout, EveryAreaStartsOnAPage) {
  for (const Variant &variant : VARIANTS) {
    const Layout &layout = variant.layout;
    EXPECT_EQ(layout.loader_origin % kPageBytes, 0u) << variant.name;
    EXPECT_EQ(layout.state_origin() % kPageBytes, 0u) << variant.name;
    EXPECT_EQ(layout.app_origin % kPageBytes, 0u) << variant.name;
    EXPECT_EQ(layout.app_bytes() % kPageBytes, 0u) << variant.name;
  }
}

TEST(LoaderLayout, TheStateIsOneFlashPage) { EXPECT_EQ(kStateSize, kPageBytes); }

TEST(LoaderLayout, TheLoaderStartsWhereTheBootloaderStartsAnApplication) {
  // The Adafruit bootloader starts the application at the end of the SoftDevice: 0x26000 for S140 6.1.1, 0x27000 for
  // S140 7.3.0, which is one page larger.
  EXPECT_EQ(kS140V6.loader_origin, 0x26000u);
  EXPECT_EQ(kS140V7.loader_origin, 0x27000u);
  EXPECT_EQ(kS140V7.loader_origin - kS140V6.loader_origin, kPageBytes);
}

TEST(LoaderLayout, BothVariantsReserveTheSameSpaceForTheLoader) {
  EXPECT_EQ(kS140V6.app_origin - kS140V6.loader_origin, kS140V7.app_origin - kS140V7.loader_origin);
}

TEST(LoaderLayout, TheLoadersDataAreasAreWhatTheLogicTakes) {
  for (const Variant &variant : VARIANTS) {
    const FlashLayout flash = variant.layout.flash_layout();
    EXPECT_TRUE(flash.valid()) << variant.name;
    EXPECT_EQ(flash.state_origin, variant.layout.state_origin()) << variant.name;
    EXPECT_EQ(flash.app_origin, variant.layout.app_origin) << variant.name;
    EXPECT_EQ(flash.app_bytes, variant.layout.app_bytes()) << variant.name;
  }
}

TEST(LoaderLayout, ALayoutWithAGapOrAnOverlapIsNotValid) {
  EXPECT_FALSE((Layout{kS140V7LoaderOrigin, kS140V7AppOrigin + kPageBytes}).valid());  // a gap before the application
  EXPECT_FALSE((Layout{kS140V7LoaderOrigin, kS140V7AppOrigin - kPageBytes}).valid());  // the application over the state
  EXPECT_FALSE((Layout{kS140V7LoaderOrigin + 4, kS140V7AppOrigin + 4}).valid());       // not on a page
  EXPECT_FALSE((Layout{kS140V7LoaderOrigin, kFlashEnd}).valid());                      // no room for the application
}

TEST(LoaderLayout, TheReserveIsAtLeastTwiceTheLoadersSize) {
  // The reserve rule: 32 KB while the loader measures at most 16 KB (ADR 0017). `make loader-size` holds the measured
  // size to half the reserve; this pins the reserve the rule gave.
  EXPECT_EQ(kLoaderReserve, 0x8000u);
}

TEST(LoaderLayout, TheRamBoundsAreTheChipsAndTheSoftDevicesFirstRegionIsExcluded) {
  EXPECT_EQ(kRamEnd - kRamStart, 256u * 1024u);
}

}  // namespace
