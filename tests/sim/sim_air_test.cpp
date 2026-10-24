/// @file sim_air_test.cpp
/// @brief `sim/sim_air.h`: frame timing as spec §12 gives it, the FCS helpers, what receivers are
/// told and when, collisions, and energy.
/// @ingroup kite_tests

#include "sim/sim_air.h"

#include "core/codec/crc16.h"
#include "support/io868.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

namespace io868 = kite::test::io868;
using kite::sim::SimAir;
using kite::sim::SimClock;

constexpr uint32_t CH20 = 2450000000U;
constexpr uint32_t CH25 = 2475000000U;

/// A receiver that records what the air told it.
class Recorder : public SimAir::Receiver {
 public:
  /// One notification.
  struct Note {
    char kind;          ///< 's' sync, 'e' end.
    uint64_t at_us;     ///< The clock when it arrived.
    uint64_t frame_id;  ///< Which frame.
    bool collided;      ///< For an end.
  };
  explicit Recorder(SimClock &clock) : clock_(clock) {}
  void on_air_start(const SimAir::Frame &frame) override { starts.emplace_back(clock_.now_us(), frame.id); }
  void on_air_sync(const SimAir::Frame &frame) override { notes.push_back({'s', clock_.now_us(), frame.id, false}); }
  void on_air_end(const SimAir::Frame &frame, bool collided) override {
    notes.push_back({'e', clock_.now_us(), frame.id, collided});
  }
  std::vector<Note> notes;                            ///< Syncs and ends, in order.
  std::vector<std::pair<uint64_t, uint64_t>> starts;  ///< When each frame started: (µs, frame id).

 private:
  SimClock &clock_;
};

const std::vector<uint8_t> PSDU14{0x01, 0x69, 0x6F, 0x0A, 0x00, 0xFE, 0xDC, 0xBA, 0x12, 0x34, 0x56, 0x00, 0x01, 0x03};

// === Frames as spec §12 times them ===

TEST(SimAirFrames, APeerFrameOfAFourteenBytePsduMatchesTheScenarioNumbers) {
  // scenarios.yaml `ordering_around_tx`: t_us 0, sync_us 160, end_us 704 for this PSDU.
  const auto f = SimAir::peer_frame(CH20, 0, PSDU14);
  EXPECT_EQ(f.start_us, 0U);
  EXPECT_EQ(f.sync_us, 160U);
  EXPECT_EQ(f.end_us, 704U);
  EXPECT_EQ(f.psdu.size(), 16U);
  EXPECT_EQ(f.announced_len, 16);
}

TEST(SimAirFrames, TimesShiftWithTheStart) {
  const auto f = SimAir::peer_frame(CH20, 1500, PSDU14);
  EXPECT_EQ(f.sync_us, 1660U);  // scenario: t_us 1500 -> sync_us 1660
  EXPECT_EQ(f.end_us, 2204U);
}

TEST(SimAirFrames, AThreeBytePsduIsAStrobeFrameOfSpecTiming) {
  const auto f = SimAir::peer_frame(CH20, 4200, {0, 0, 7});
  EXPECT_EQ(f.sync_us, 4360U);  // scenarios.yaml `scan_catches_short_train_then_resumes`
  EXPECT_EQ(f.end_us, 4552U);
}

TEST(SimAirFcs, IsCrc16KermitLowByteFirst) {
  // The scenario's rx payload for this PSDU ends in the bytes df e3.
  const auto with = SimAir::with_fcs(PSDU14);
  ASSERT_EQ(with.size(), 16U);
  EXPECT_EQ(with[14], 0xDF);
  EXPECT_EQ(with[15], 0xE3);
  EXPECT_TRUE(SimAir::fcs_ok(with));
}

TEST(SimAirFcs, ABadFcsFailsTheCheckAndACorruptedBodyToo) {
  auto bad = SimAir::with_fcs(PSDU14, true);
  EXPECT_FALSE(SimAir::fcs_ok(bad));
  auto corrupted = SimAir::with_fcs(PSDU14);
  corrupted[0] ^= 1;
  EXPECT_FALSE(SimAir::fcs_ok(corrupted));
  EXPECT_FALSE(SimAir::fcs_ok({0x01}));  // too short to hold one
}

// === What receivers are told ===

TEST(SimAir, ReceiversAreToldSyncAndEndAtTheirTimesInOrder) {
  SimClock clock;
  SimAir air(clock);
  Recorder r(clock);
  air.attach(&r);
  const uint64_t id = air.add_frame(SimAir::peer_frame(CH20, 1000, PSDU14));
  clock.advance_to(5000);
  ASSERT_EQ(r.notes.size(), 2U);
  EXPECT_EQ(r.notes[0].kind, 's');
  EXPECT_EQ(r.notes[0].at_us, 1160U);
  EXPECT_EQ(r.notes[1].kind, 'e');
  EXPECT_EQ(r.notes[1].at_us, 1704U);
  EXPECT_EQ(r.notes[0].frame_id, id);
  EXPECT_FALSE(r.notes[1].collided);
}

TEST(SimAir, EveryAttachedReceiverHearsEveryFrame) {
  SimClock clock;
  SimAir air(clock);
  Recorder a(clock);
  Recorder b(clock);
  air.attach(&a);
  air.attach(&b);
  air.add_frame(SimAir::peer_frame(CH20, 0, PSDU14));
  clock.advance_to(1000);
  EXPECT_EQ(a.notes.size(), 2U);
  EXPECT_EQ(b.notes.size(), 2U);
}

TEST(SimAir, FramesGetIncreasingIds) {
  SimClock clock;
  SimAir air(clock);
  const uint64_t a = air.add_frame(SimAir::peer_frame(CH20, 0, PSDU14));
  const uint64_t b = air.add_frame(SimAir::peer_frame(CH25, 0, PSDU14));
  EXPECT_LT(a, b);
}

// === Collisions ===

/// Whether the frames added collided, as told at their ends: {first, second}.
std::pair<bool, bool> collisions(const SimAir::Frame &first, const SimAir::Frame &second) {
  SimClock clock;
  SimAir air(clock);
  Recorder r(clock);
  air.attach(&r);
  const uint64_t a = air.add_frame(first);
  const uint64_t b = air.add_frame(second);
  clock.advance_to(100000);
  std::pair<bool, bool> out{false, false};
  for (const auto &n : r.notes) {
    if (n.kind == 'e' && n.frame_id == a)
      out.first = n.collided;
    if (n.kind == 'e' && n.frame_id == b)
      out.second = n.collided;
  }
  return out;
}

TEST(SimAirCollisions, OverlappingFramesOnOneFrequencyBothCollide) {
  const auto pair = collisions(SimAir::peer_frame(CH20, 0, PSDU14), SimAir::peer_frame(CH20, 300, PSDU14));
  EXPECT_TRUE(pair.first);
  EXPECT_TRUE(pair.second);
}

TEST(SimAirCollisions, FramesOnDifferentFrequenciesDoNot) {
  const auto pair = collisions(SimAir::peer_frame(CH20, 0, PSDU14), SimAir::peer_frame(CH25, 300, PSDU14));
  EXPECT_FALSE(pair.first);
  EXPECT_FALSE(pair.second);
}

TEST(SimAirCollisions, BackToBackFramesDoNotOverlap) {
  // The second starts the microsecond the first ends (704).
  const auto pair = collisions(SimAir::peer_frame(CH20, 0, PSDU14), SimAir::peer_frame(CH20, 704, PSDU14));
  EXPECT_FALSE(pair.first);
  EXPECT_FALSE(pair.second);
}

TEST(SimAirCollisions, OneMicrosecondOfOverlapCollides) {
  const auto pair = collisions(SimAir::peer_frame(CH20, 0, PSDU14), SimAir::peer_frame(CH20, 703, PSDU14));
  EXPECT_TRUE(pair.first);
  EXPECT_TRUE(pair.second);
}

TEST(SimAirCollisions, ALongFrameOverlappingTheEndOfAShortOneStillCollides) {
  const auto pair =
      collisions(SimAir::peer_frame(CH20, 0, std::vector<uint8_t>(120, 1)), SimAir::peer_frame(CH20, 3000, {0, 0, 7}));
  EXPECT_TRUE(pair.first);
  EXPECT_TRUE(pair.second);
}

// === Energy ===

TEST(SimAirEnergy, IsTheNoiseFloorOnAQuietChannel) {
  SimClock clock;
  SimAir air(clock);
  EXPECT_EQ(air.energy_dbm(CH20, 0), SimAir::NOISE_FLOOR_DBM);
}

TEST(SimAirEnergy, IsTheLevelOfTheFrameOccupyingTheChannelFromItsStartToItsEnd) {
  SimClock clock;
  SimAir air(clock);
  air.add_frame(SimAir::peer_frame(CH20, 1000, PSDU14, false, SimAir::IO_SFD, -50));
  EXPECT_EQ(air.energy_dbm(CH20, 999), SimAir::NOISE_FLOOR_DBM);
  EXPECT_EQ(air.energy_dbm(CH20, 1000), -50);  // the preamble already counts
  EXPECT_EQ(air.energy_dbm(CH20, 1703), -50);
  EXPECT_EQ(air.energy_dbm(CH20, 1704), SimAir::NOISE_FLOOR_DBM);
  EXPECT_EQ(air.energy_dbm(CH25, 1200), SimAir::NOISE_FLOOR_DBM);  // another frequency
}

TEST(SimAirEnergy, IsTheLoudestOfOverlappingFrames) {
  SimClock clock;
  SimAir air(clock);
  air.add_frame(SimAir::peer_frame(CH20, 0, PSDU14, false, SimAir::IO_SFD, -70));
  air.add_frame(SimAir::peer_frame(CH20, 100, PSDU14, false, SimAir::IO_SFD, -45));
  EXPECT_EQ(air.energy_dbm(CH20, 50), -70);
  EXPECT_EQ(air.energy_dbm(CH20, 200), -45);
}

TEST(SimAir, OnlyFramesOfSimulatedRadiosAreKeptForTheRunner) {
  SimClock clock;
  SimAir air(clock);
  air.add_frame(SimAir::peer_frame(CH20, 0, PSDU14));
  SimAir::Frame device = SimAir::peer_frame(CH20, 5000, PSDU14);
  device.source = 0;
  air.add_frame(device);
  ASSERT_EQ(air.device_frames().size(), 1U);
  EXPECT_EQ(air.device_frames()[0].start_us, 5000U);
}

TEST(SimAir, ALongRunOfFramesStaysCorrect) {
  // 600 frames back to back, as a strobe: pruning the list must not lose a collision partner or
  // energy that still matters.
  SimClock clock;
  SimAir air(clock);
  Recorder r(clock);
  air.attach(&r);
  for (int i = 0; i < 600; i++)
    air.add_frame(SimAir::peer_frame(CH20, static_cast<uint64_t>(i) * 977, {0, 0, 0}));
  clock.advance_to(700000);
  for (const auto &n : r.notes) {
    if (n.kind == 'e') {
      EXPECT_FALSE(n.collided);
    }
  }
  EXPECT_EQ(r.notes.size(), 1200U);
}

// === gfsk_raw frames ===

TEST(SimAirGfsk, AFrameIsTimedByTheBitRate) {
  // spec §12 and scenarios.yaml: a 1024-byte preamble, a 3-byte sync word and 48 bytes at 38.4 kb/s.
  const SimAir::Frame f =
      SimAir::gfsk_frame(io868::CH2, 1000, io868::BITRATE, 1024, {0x57, 0xFD, 0x99}, std::vector<uint8_t>(48, 0xA5));
  EXPECT_EQ(f.profile, SimAir::Profile::GFSK);
  EXPECT_EQ(f.start_us, 1000U);
  EXPECT_EQ(f.sync_us, 1000U + 213958U);
  EXPECT_EQ(f.end_us, 1000U + 223958U);
  EXPECT_EQ(f.preamble_end_us(), 1000U + 213333U);  // 1024 bytes: 213.33 µs rounded
}

TEST(SimAirGfsk, APreambleAloneEndsWhereItsSyncWordWouldBegin) {
  const SimAir::Frame f = SimAir::gfsk_frame(io868::CH1, 0, io868::BITRATE, 480, {}, {});
  EXPECT_EQ(f.sync_us, 100000U);
  EXPECT_EQ(f.end_us, 100000U);
}

TEST(SimAirGfsk, TheAirTellsReceiversWhenAFrameStartsItsSyncWordEndsAndItEnds) {
  SimClock clock;
  SimAir air(clock);
  Recorder r(clock);
  air.attach(&r);
  const uint64_t id = air.add_frame(SimAir::gfsk_frame(io868::CH2, 500, io868::BITRATE, 8, {0x57, 0xFD, 0x99}, {1, 2}));
  clock.advance_to(100000);
  ASSERT_EQ(r.starts.size(), 1U);
  EXPECT_EQ(r.starts[0], (std::pair<uint64_t, uint64_t>{500, id}));
  ASSERT_EQ(r.notes.size(), 2U);
  EXPECT_EQ(r.notes[0].at_us, 500U + 2292U);  // 11 bytes
  EXPECT_EQ(r.notes[1].at_us, 500U + 2708U);  // 13 bytes
}

TEST(SimAirGfsk, FramesOnDifferentFrequenciesOrProfilesNeverCollide) {
  SimClock clock;
  SimAir air(clock);
  Recorder r(clock);
  air.attach(&r);
  air.add_frame(SimAir::gfsk_frame(io868::CH2, 0, io868::BITRATE, 8, {0x57}, {1}));
  air.add_frame(SimAir::peer_frame(CH20, 0, {1, 2, 3}));  // a 2.4 GHz frame at the same time
  clock.advance_to(10000);
  for (const auto &n : r.notes) {
    if (n.kind == 'e') {
      EXPECT_FALSE(n.collided);
    }
  }
}

TEST(SimAirGfsk, TwoGfskFramesOnOneFrequencyCollide) {
  SimClock clock;
  SimAir air(clock);
  Recorder r(clock);
  air.attach(&r);
  air.add_frame(SimAir::gfsk_frame(io868::CH2, 0, io868::BITRATE, 8, {0x57}, {1, 2, 3}));
  air.add_frame(SimAir::gfsk_frame(io868::CH2, 1000, io868::BITRATE, 8, {0x57}, {1, 2, 3}));
  clock.advance_to(10000);
  int collided = 0;
  for (const auto &n : r.notes)
    collided += (n.kind == 'e' && n.collided) ? 1 : 0;
  EXPECT_EQ(collided, 2);
}

TEST(SimAirGfsk, AFrameInProgressIsFoundOnItsFrequencyUntilItsLastBit) {
  SimClock clock;
  SimAir air(clock);
  const SimAir::Frame f = SimAir::gfsk_frame(io868::CH2, 1000, io868::BITRATE, 8, {0x57}, {1, 2, 3});
  air.add_frame(f);
  EXPECT_TRUE(air.frames_on(io868::CH2, 999).empty());
  EXPECT_EQ(air.frames_on(io868::CH2, 1000).size(), 1U);
  EXPECT_EQ(air.frames_on(io868::CH2, f.end_us - 1).size(), 1U);
  EXPECT_TRUE(air.frames_on(io868::CH2, f.end_us).empty());
  EXPECT_TRUE(air.frames_on(io868::CH1, 1500).empty());
}

TEST(SimAirGfsk, CollidedAsksWhetherAnotherFrameOverlappedBeforeAGivenTime) {
  SimClock clock;
  SimAir air(clock);
  const SimAir::Frame first = SimAir::gfsk_frame(io868::CH2, 0, io868::BITRATE, 8, {0x57}, std::vector<uint8_t>(48, 1));
  air.add_frame(first);
  air.add_frame(SimAir::gfsk_frame(io868::CH2, 5000, io868::BITRATE, 8, {0x57}, {1}));
  SimAir::Frame stored = air.frames_on(io868::CH2, 100)[0];
  EXPECT_FALSE(air.collided(stored, 4999));  // the second frame had not started
  EXPECT_TRUE(air.collided(stored, 5001));
}

TEST(SimAirGfsk, TheBytesAfterAFramesPayloadAreDeterministicNoiseThatIsNotConstant) {
  SimClock clock;
  SimAir air(clock);
  air.add_frame(SimAir::gfsk_frame(io868::CH2, 0, io868::BITRATE, 8, {0x57}, {0xAA, 0xBB}));
  const SimAir::Frame f = air.frames_on(io868::CH2, 10)[0];
  EXPECT_EQ(f.byte_after_sync(0), 0xAA);
  EXPECT_EQ(f.byte_after_sync(1), 0xBB);
  std::vector<uint8_t> noise;
  for (size_t i = 2; i < 50; i++)
    noise.push_back(f.byte_after_sync(i));
  EXPECT_NE(noise, std::vector<uint8_t>(noise.size(), noise[0]));
  for (size_t i = 2; i < 50; i++)
    EXPECT_EQ(f.byte_after_sync(i), noise[i - 2]);  // the same every time
}

}  // namespace
