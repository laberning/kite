#pragma once

/// @file sim_air.h
/// @brief The simulated air (spec §12): frames of both profiles that occupy a frequency from the
/// first preamble bit to the last bit, seen by every attached receiver.
/// @ingroup kite_sim

#include "sim/sim_clock.h"

#include <cstdint>
#include <vector>

namespace kite::sim {

/// @brief What the receivers share.
///
/// **Frames.** A frame is on a frequency from its preamble's first bit (`start_us`) to its last
/// bit (`end_us`); its SFD or sync word ends at `sync_us`. Times are absolute SimClock µs, and a
/// frame is added no later than its start. An 802.15.4 frame's bytes are the PSDU as sent, FCS
/// included: the air does not know what an FCS is, so a bad one is just bytes, and the receiving
/// radio's hardware check finds it. A `gfsk_raw` frame is a preamble, a sync word and the bytes
/// after it; it can also be a preamble alone (a carrier, or a wake-up whose sync word never comes).
/// Frames of the two profiles share the air but not frequencies: nothing connects a 2.4 GHz radio
/// to an 868 MHz frame, so they never collide.
///
/// **What a receiver gets** is decided by the receiver, from what the air tells it: the frame's
/// sync time (a radio that listens on the frequency from before the SFD locks onto the frame), its
/// end, and whether another frame overlapped it on that frequency. Overlap is a collision, which
/// corrupts the bytes each receiver sees. That is the whole channel model: no fading, no capture
/// effect, and every receiver hears every frame at the frame's `level_dbm`.
///
/// **Energy** at a frequency and time is the level of the loudest frame occupying it, or the noise
/// floor: what RSSI and the clear-channel check read.
class SimAir {
 public:
  /// The source of a frame sent by a peer that is not a simulated radio (the runner's `air` steps).
  static constexpr int PEER = -1;
  /// Energy on a quiet channel, in dBm.
  static constexpr int8_t NOISE_FLOOR_DBM = -95;
  /// The SFD of Home IO Control's 802.15.4 frames (spec §4 param `sfd`).
  static constexpr uint8_t IO_SFD = 0x56;

  /// The modulation of a frame.
  enum class Profile : uint8_t {
    IEEE802154,  ///< O-QPSK 250 kb/s: SFD, PHR, PSDU with FCS.
    GFSK,        ///< `gfsk_raw`: preamble, sync word, raw bytes, at @ref Frame::bitrate_bps.
  };

  /// One frame on the air.
  struct Frame {
    uint64_t id{0};                        ///< Numbers the frame, from 1; set by add_frame().
    int source{PEER};                      ///< Who sent it: PEER, or the air id of the simulated radio.
    uint32_t freq_hz{0};                   ///< The frequency it occupies, in Hz.
    uint64_t start_us{0};                  ///< First preamble bit, on the SimClock.
    Profile profile{Profile::IEEE802154};  ///< Which fields below apply.
    uint64_t sync_us{0};  ///< End of the SFD or sync word; `start_us` + 160 µs for 802.15.4 with the default
                          ///< preamble. A GFSK frame without a sync word: the end of its preamble.
    uint64_t end_us{0};   ///< Last bit; not before `sync_us`.
    uint8_t sfd{IO_SFD};  ///< 802.15.4: the SFD byte; a radio with another `sfd` does not see the frame.
    /// 802.15.4: the PSDU as on air, FCS included (2..127 bytes). GFSK: the bytes after the sync word, as sent
    /// (empty for a preamble alone); a receiver that captures more reads filler after them, see filler().
    std::vector<uint8_t> psdu;
    uint8_t announced_len{0};    ///< 802.15.4: what the PHR says (2..127); more than psdu.size() truncates the frame.
    int8_t level_dbm{-60};       ///< Signal level every receiver measures, in dBm.
    uint32_t bitrate_bps{0};     ///< GFSK: the bit rate, in bit/s; a receiver at another rate cannot demodulate it.
    uint16_t preamble_bytes{0};  ///< GFSK: the preamble length, in bytes.
    std::vector<uint8_t> sync;   ///< GFSK: the sync word as sent; empty = no sync word follows the preamble.

    /// True when fewer bytes went out than the PHR announced: the receiver never sees the end.
    [[nodiscard]] bool truncated() const { return announced_len > psdu.size(); }

    /// GFSK: the end of the preamble, where the sync word begins, on the SimClock.
    [[nodiscard]] uint64_t preamble_end_us() const;
    /// GFSK: byte @p index after the sync word as a receiver that captures beyond the frame's last byte
    /// reads it: @ref psdu while it lasts, then filler(), which is whatever noise follows on the air.
    [[nodiscard]] uint8_t byte_after_sync(size_t index) const;
  };

  /// Something that watches the air: a simulated radio.
  class Receiver {
   public:
    virtual ~Receiver() = default;
    /// @p frame has just started (now == `start_us`). The default ignores it: a radio that lets a
    /// frame in progress be heard also asks the air which frames are on, see SimAir::frames_on().
    virtual void on_air_start(const Frame & /*frame*/) {}
    /// @p frame's SFD or sync word has just ended (now == `sync_us`). A preamble-only frame calls
    /// this too, with `sync` empty.
    virtual void on_air_sync(const Frame &frame) = 0;
    /// @p frame's last bit has just gone by (now == `end_us`).
    /// @param collided another frame overlapped it on the same frequency.
    virtual void on_air_end(const Frame &frame, bool collided) = 0;
  };

  /// An air whose events run on @p clock.
  explicit SimAir(SimClock &clock) : clock_(clock) {}

  /// Registers @p receiver for every frame from now on. It outlives the air's use.
  void attach(Receiver *receiver) { receivers_.push_back(receiver); }

  /// Puts @p frame on the air and schedules its sync and end for the receivers. @return its id.
  uint64_t add_frame(Frame frame);

  /// The energy on @p freq_hz at @p at_us, in dBm: the loudest frame occupying it, or NOISE_FLOOR_DBM.
  [[nodiscard]] int8_t energy_dbm(uint32_t freq_hz, uint64_t at_us) const;

  /// The peak energy on @p freq_hz over the window [@p from_us, @p to_us), in dBm: the loudest frame that
  /// occupies the channel at any instant of it, or NOISE_FLOOR_DBM. An empty window is the instant
  /// @p from_us (as energy_dbm()). It is what an energy detect that keeps the peak over its periods reads.
  [[nodiscard]] int8_t peak_energy_dbm(uint32_t freq_hz, uint64_t from_us, uint64_t to_us) const;

  /// Every frame occupying @p freq_hz at @p at_us (started, not yet ended), oldest first: what a radio
  /// that tunes in part-way through a frame hears of it.
  [[nodiscard]] std::vector<Frame> frames_on(uint32_t freq_hz, uint64_t at_us) const;

  /// True when another frame on @p frame's frequency overlapped it before @p until_us.
  [[nodiscard]] bool collided(const Frame &frame, uint64_t until_us) const;

  /// Every frame sent by a simulated radio so far, in the order they started.
  [[nodiscard]] const std::vector<Frame> &device_frames() const { return device_frames_; }

  /// An 802.15.4 frame as a peer sends it: @p psdu without FCS, the FCS appended, timed from
  /// @p start_us with the default preamble (SFD end 160 µs after the start).
  /// @param fcs_bad append a corrupted FCS.
  static Frame peer_frame(uint32_t freq_hz, uint64_t start_us, const std::vector<uint8_t> &psdu, bool fcs_bad = false,
                          uint8_t sfd = IO_SFD, int8_t level_dbm = -60);

  /// A `gfsk_raw` frame as a peer sends it, timed from @p start_us: @p preamble_bytes of preamble, the
  /// @p sync word (empty: a preamble only) and @p payload, at @p bitrate_bps; its times follow from
  /// core::gfsk::bytes_us().
  static Frame gfsk_frame(uint32_t freq_hz, uint64_t start_us, uint32_t bitrate_bps, uint16_t preamble_bytes,
                          const std::vector<uint8_t> &sync, const std::vector<uint8_t> &payload,
                          int8_t level_dbm = -60);

  /// @p psdu followed by its CRC-16/KERMIT FCS, low byte first (IEEE 802.15.4), corrupted when @p bad.
  static std::vector<uint8_t> with_fcs(const std::vector<uint8_t> &psdu, bool bad = false);

  /// True when the FCS in the last two bytes of @p psdu matches the rest.
  static bool fcs_ok(const std::vector<uint8_t> &psdu);

 private:
  SimClock &clock_;                    ///< Where the sync and end events run.
  std::vector<Receiver *> receivers_;  ///< Told of every frame.
  std::vector<Frame> frames_;          ///< Frames that may still overlap something; older ones are dropped.
  std::vector<Frame> device_frames_;   ///< Frames a simulated radio sent, kept for the runner.
  uint64_t next_id_{1};                ///< The id of the next frame.
};

}  // namespace kite::sim
