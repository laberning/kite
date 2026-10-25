/// @file sim_air.cpp
/// @brief The simulated air (see the header).
/// @ingroup kite_sim

#include "sim/sim_air.h"

#include "core/codec/crc16.h"
#include "core/profile_802154.h"
#include "core/profile_gfsk.h"

#include <algorithm>

namespace kite::sim {

namespace {

/// How long a finished frame stays in the list a later frame might have overlapped: longer than
/// the longest frame (127 bytes + framing, 4.3 ms), so a collision check never misses a partner.
constexpr uint64_t KEEP_AFTER_END_US = 10000;

}  // namespace

std::vector<uint8_t> SimAir::with_fcs(const std::vector<uint8_t> &psdu, bool bad) {
  uint16_t fcs = codec::crc16_kermit(psdu.data(), psdu.size());
  if (bad)
    fcs = static_cast<uint16_t>(fcs ^ 0xFFFFU);
  std::vector<uint8_t> out = psdu;
  out.push_back(static_cast<uint8_t>(fcs & 0xFFU));
  out.push_back(static_cast<uint8_t>(fcs >> 8));
  return out;
}

bool SimAir::fcs_ok(const std::vector<uint8_t> &psdu) {
  if (psdu.size() < core::ieee802154::FCS_LEN)
    return false;
  const size_t body = psdu.size() - core::ieee802154::FCS_LEN;
  const uint16_t want = codec::crc16_kermit(psdu.data(), body);
  const auto have = static_cast<uint16_t>(psdu[body] | (psdu[body + 1] << 8));
  return want == have;
}

SimAir::Frame SimAir::peer_frame(uint32_t freq_hz, uint64_t start_us, const std::vector<uint8_t> &psdu, bool fcs_bad,
                                 uint8_t sfd, int8_t level_dbm) {
  namespace p = core::ieee802154;
  Frame f;
  f.source = PEER;
  f.freq_hz = freq_hz;
  f.start_us = start_us;
  f.sync_us = start_us + p::SYNC_US;
  f.psdu = with_fcs(psdu, fcs_bad);
  f.announced_len = static_cast<uint8_t>(f.psdu.size());
  f.end_us = f.sync_us + (p::PHR_BYTES + f.psdu.size()) * p::BYTE_US;
  f.sfd = sfd;
  f.level_dbm = level_dbm;
  return f;
}

uint64_t SimAir::Frame::preamble_end_us() const { return start_us + core::gfsk::bytes_us(preamble_bytes, bitrate_bps); }

uint8_t SimAir::Frame::byte_after_sync(size_t index) const {
  if (index < psdu.size())
    return psdu[index];
  // Noise after the frame: deterministic, so a run repeats, and not constant, so a decoder cannot mistake it for data.
  constexpr uint64_t ID_HASH = 2654435761ULL;   // Knuth's multiplicative hash: spreads frame ids over the seed
  constexpr uint32_t MULTIPLIER = 1103515245U;  // the classic LCG, enough to look random
  constexpr uint32_t INCREMENT = 12345U;
  constexpr unsigned HIGH_BYTE = 16;  // the low bits of an LCG are the weak ones: take byte 2
  const auto seed = static_cast<uint32_t>(id * ID_HASH + index);
  return static_cast<uint8_t>((seed * MULTIPLIER + INCREMENT) >> HIGH_BYTE);
}

SimAir::Frame SimAir::gfsk_frame(uint32_t freq_hz, uint64_t start_us, uint32_t bitrate_bps, uint16_t preamble_bytes,
                                 const std::vector<uint8_t> &sync, const std::vector<uint8_t> &payload,
                                 int8_t level_dbm) {
  Frame f;
  f.source = PEER;
  f.profile = Profile::GFSK;
  f.freq_hz = freq_hz;
  f.start_us = start_us;
  f.bitrate_bps = bitrate_bps;
  f.preamble_bytes = preamble_bytes;
  f.sync = sync;
  f.psdu = payload;
  f.level_dbm = level_dbm;
  f.sync_us = start_us + core::gfsk::bytes_us(preamble_bytes + sync.size(), bitrate_bps);
  f.end_us = start_us + core::gfsk::airtime_us(preamble_bytes, static_cast<uint32_t>(sync.size()),
                                               static_cast<uint32_t>(payload.size()), bitrate_bps);
  return f;
}

uint64_t SimAir::add_frame(Frame frame) {
  const uint64_t now = clock_.now_us();
  frames_.erase(std::remove_if(frames_.begin(), frames_.end(),
                               [&](const Frame &f) { return f.end_us + KEEP_AFTER_END_US < now; }),
                frames_.end());
  frame.id = next_id_++;
  frames_.push_back(frame);
  if (frame.source != PEER)
    device_frames_.push_back(frame);
  clock_.at(frame.start_us, [this, frame] {
    for (Receiver *r : receivers_)
      r->on_air_start(frame);
  });
  clock_.at(frame.sync_us, [this, frame] {
    for (Receiver *r : receivers_)
      r->on_air_sync(frame);
  });
  clock_.at(frame.end_us, [this, frame] {
    const bool collided = this->collided(frame, frame.end_us);
    for (Receiver *r : receivers_)
      r->on_air_end(frame, collided);
  });
  return frame.id;
}

bool SimAir::collided(const Frame &frame, uint64_t until_us) const {
  return std::any_of(frames_.begin(), frames_.end(), [&](const Frame &other) {
    return other.id != frame.id && other.freq_hz == frame.freq_hz && other.start_us < until_us &&
           other.end_us > frame.start_us;
  });
}

std::vector<SimAir::Frame> SimAir::frames_on(uint32_t freq_hz, uint64_t at_us) const {
  std::vector<Frame> out;
  for (const Frame &f : frames_) {
    if (f.freq_hz == freq_hz && f.start_us <= at_us && at_us < f.end_us)
      out.push_back(f);
  }
  return out;
}

int8_t SimAir::energy_dbm(uint32_t freq_hz, uint64_t at_us) const {
  int8_t level = NOISE_FLOOR_DBM;
  for (const Frame &f : frames_) {
    if (f.freq_hz == freq_hz && f.start_us <= at_us && at_us < f.end_us)
      level = std::max(level, f.level_dbm);
  }
  return level;
}

int8_t SimAir::peak_energy_dbm(uint32_t freq_hz, uint64_t from_us, uint64_t to_us) const {
  if (to_us <= from_us)
    return energy_dbm(freq_hz, from_us);
  int8_t level = NOISE_FLOOR_DBM;
  for (const Frame &f : frames_) {
    if (f.freq_hz == freq_hz && f.start_us < to_us && from_us < f.end_us)
      level = std::max(level, f.level_dbm);
  }
  return level;
}

}  // namespace kite::sim
