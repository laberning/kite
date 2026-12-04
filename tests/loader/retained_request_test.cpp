/// @file retained_request_test.cpp
/// @brief Reading the application's request for the loader across a reset: served once, and only its own value.
/// @ingroup kite_tests

#include "loader/retained_request.h"

#include <gtest/gtest.h>

namespace {

using namespace kite;
using models::nrf52840::LOADER_REQUEST_GPREGRET2;

TEST(RetainedRequest, TheRequestOfEnterLoaderIsTakenAndClearedSoTheNextResetStartsTheApplication) {
  volatile uint32_t reg = LOADER_REQUEST_GPREGRET2;
  EXPECT_TRUE(loader::take_loader_request(reg));
  EXPECT_EQ(reg, 0u);
  EXPECT_FALSE(loader::take_loader_request(reg));
}

TEST(RetainedRequest, ARegisterAfterAPowerUpIsNoRequest) {
  volatile uint32_t reg = 0;
  EXPECT_FALSE(loader::take_loader_request(reg));
  EXPECT_EQ(reg, 0u);
}

TEST(RetainedRequest, AnotherValueIsNotTheLoadersAndIsLeftAlone) {
  volatile uint32_t reg = 0xB1;
  EXPECT_FALSE(loader::take_loader_request(reg));
  EXPECT_EQ(reg, 0xB1u);
}

TEST(RetainedRequest, OnlyTheRegistersByteIsLookedAt) {
  volatile uint32_t reg = 0xFFFFFF00u | LOADER_REQUEST_GPREGRET2;  // the bits above the register's width are not it
  EXPECT_TRUE(loader::take_loader_request(reg));
}

}  // namespace
