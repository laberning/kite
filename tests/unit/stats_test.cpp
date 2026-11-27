/// @file stats_test.cpp
/// @brief `core/stats.h`: the counter order on the wire matches the spec's `stats` vector, and reset
/// zeroes the counters.
/// @ingroup kite_tests

#include "core/stats.h"

#include "core/codec/messages.h"
#include "support/vectors.h"

#include <gtest/gtest.h>

namespace {

using kite::core::Stats;

TEST(StatsCounters, EncodeMatchesTheSpecStatsVector) {
  // vectors.yaml stats_full: rx_ok 10, rx_fcs_bad 1, tx_ok 5, uptime_ms 3600000, rx_short 510, the rest 0.
  Stats stats;
  stats.rx_ok = 10;
  stats.rx_fcs_bad = 1;
  stats.tx_ok = 5;
  stats.rx_short = 510;
  uint8_t wire[Stats::WIRE_BYTES];
  stats.encode(3600000, wire);

  const std::vector<uint8_t> vector_body = kite::test::vector_body("stats_full");
  ASSERT_EQ(vector_body.size(), 1 + Stats::WIRE_BYTES);  // cmd_seq + counters
  EXPECT_EQ(std::vector<uint8_t>(wire, wire + sizeof(wire)),
            std::vector<uint8_t>(vector_body.begin() + 1, vector_body.end()));
}

TEST(StatsCounters, EveryCounterLandsAtItsSpecPosition) {
  Stats stats;
  stats.rx_ok = 1;
  stats.rx_fcs_bad = 2;
  stats.rx_abort = 3;
  stats.rx_overflow = 4;
  stats.tx_ok = 5;
  stats.tx_err = 6;
  stats.link_err = 7;
  stats.log_dropped = 9;
  stats.rx_short = 10;
  uint8_t wire[Stats::WIRE_BYTES];
  stats.encode(8, wire);

  std::vector<uint8_t> body{0};  // cmd_seq
  body.insert(body.end(), wire, wire + sizeof(wire));
  kite::codec::Stats decoded;
  ASSERT_TRUE(kite::codec::decode(body.data(), body.size(), decoded));
  ASSERT_EQ(decoded.num_counters, Stats::WIRE_COUNTERS);
  // The .ksy order: rx_ok, rx_fcs_bad, rx_abort, rx_overflow, tx_ok, tx_err, link_err, uptime_ms, log_dropped,
  // rx_short.
  for (uint8_t i = 0; i < Stats::WIRE_COUNTERS; i++)
    EXPECT_EQ(decoded.counter(i), i + 1U) << "counter " << int(i);
}

TEST(StatsCounters, ResetZeroesEveryCounter) {
  Stats stats;
  stats.rx_ok = 5;
  stats.link_err = 9;
  stats.log_dropped = 2;
  stats.reset();
  uint8_t wire[Stats::WIRE_BYTES];
  stats.encode(0, wire);
  for (uint8_t byte : wire)
    EXPECT_EQ(byte, 0);
}

}  // namespace
