/// @file radio_test.cpp
/// @brief `core/radio.h`: every transition of the spec §9 diagram (one table, each row citing the
/// diagram), and one test per rule of the retune guard, the receive path, the transmit path, the
/// strobe hand-over, the scan and `event_mask` gating.
/// @ingroup kite_tests

#include "core/radio.h"

#include "core/profile_802154.h"
#include "core/profile_gfsk.h"
#include "support/fake_hal.h"
#include "support/io868.h"
#include "support/wire.h"

#include <gtest/gtest.h>

#include <functional>

namespace {

using namespace kite::core;
using namespace kite::test;
namespace codec = kite::codec;
namespace hal = kite::hal;
using ::bridle::ErrorCode;
using ::bridle::MsgType;
using ::bridle::RxAbortReason;

constexpr uint32_t CH20 = 2450000000U;
constexpr uint32_t CH26 = 2480000000U;     // the top of the band
constexpr uint32_t CH11 = 2405000000U;     // the bottom of the band
constexpr uint32_t SCAN_F0 = 2425000000U;  // the io idle scan's channels
constexpr uint32_t SCAN_F1 = 2450000000U;
constexpr uint32_t SCAN_F2 = 2475000000U;
/// The io 868 MHz channels and modem settings (spec vector `set_params_io868`).
constexpr uint32_t F868_CH1 = io868::CH1;
constexpr uint32_t F868_CH2 = io868::CH2;
constexpr uint32_t F868_CH3 = io868::CH3;
constexpr uint32_t IO868_BITRATE = io868::BITRATE;
constexpr uint8_t IO868_RX_CAPTURE_BYTES = io868::RX_CAPTURE_BYTES;
constexpr uint8_t ALL_EVENTS =
    ::bridle::event_mask::RX_START | ::bridle::event_mask::RX_FCS_BAD | ::bridle::event_mask::RX_ABORT;

/// A radio with the collaborators it works with, usable both in a fixture and in a table row.
struct Rig {
  FakePlatform platform;
  Stats stats;
  EventQueue queue{stats};
  TimerQueue timers{platform};
  uint8_t mask{0};
  Logger logger{queue, mask};
  FakeRadio chip;
  Radio radio{0, chip, Radio::Env{queue, stats, timers, logger, platform, mask}};
  std::vector<uint8_t> payload{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};

  Rig() {
    chip.reading_sink = [this](int8_t dbm) { radio.on_rssi(dbm); };
  }

  void configure() {
    radio.set_profile(::bridle::PhyProfile::IEEE802154_OQPSK_250K);
    radio.set_sfd(0x56);
  }
  void start_rx(uint32_t freq = CH20) {
    configure();
    radio.rx_on(freq, false);
    chip.receive_freqs_.clear();
  }
  /// A frame whose SFD ends at the current time, announced with a PHR of @p psdu_len.
  void rx_start(uint8_t psdu_len = 16) {
    radio.on_frame_start(platform.now_us(), ieee802154::rx_end_deadline_us(platform.now_us(), psdu_len), psdu_len);
  }
  /// The frame of @ref psdu received on the chip's current frequency.
  hal::RxFrame rx_frame(bool fcs_ok = true) {
    hal::RxFrame frame;
    frame.t_sync_us = platform.now_us();
    frame.freq_hz = chip.freq_hz_;
    frame.psdu = psdu.data();
    frame.len = static_cast<uint8_t>(psdu.size());
    frame.rssi_dbm = -61;
    frame.lqi = 7;
    frame.fcs = fcs_ok ? ::bridle::FcsState::OK : ::bridle::FcsState::BAD;
    return frame;
  }
  std::vector<uint8_t> psdu{0x01, 0x69, 0x6F, 0x0A, 0x00, 0xDE, 0xAD};  ///< The bytes rx_frame() carries.

  /// A `tx` of @ref payload on channel 20 with @p flags.
  codec::Tx make_tx(uint8_t flags = 0) {
    codec::Tx tx;
    tx.radio = 0;
    tx.freq_hz = CH20;
    tx.flags = flags;
    tx.payload = payload.data();
    tx.payload_len = static_cast<uint8_t>(payload.size());
    return tx;
  }
  /// A `tx` with the strobe of the io wake-up train (spec §5 example) of @p count frames.
  codec::Tx make_strobe_tx(uint16_t count, uint8_t flags = 0) {
    codec::Tx tx = make_tx(flags | ::bridle::tx_flags::HAS_STROBE);
    tx.strobe = io_strobe(count, strobe_template.data(), static_cast<uint8_t>(strobe_template.size()));
    return tx;
  }
  std::vector<uint8_t> strobe_template{0, 0, 0};  ///< The strobe frame make_strobe_tx() uses.

  /// The `rx_scan` of Home IO Control's idle scan (spec vector `rx_scan_io2g4_idle`): channels 15,
  /// 20 and 25 (2425, 2450, 2475 MHz), dwell 1 ms, hold 2.5 ms.
  codec::RxScan make_scan(uint16_t hold_us = 2500) {
    scan_freq_bytes.clear();
    for (uint32_t f : {SCAN_F0, SCAN_F1, SCAN_F2}) {
      for (int i = 0; i < 4; i++)
        scan_freq_bytes.push_back(static_cast<uint8_t>(f >> (8 * i)));
    }
    codec::RxScan scan;
    scan.dwell_us = 1000;
    scan.hold_us = hold_us;
    scan.num_freqs = 3;
    scan.freqs = scan_freq_bytes.data();
    return scan;
  }
  std::vector<uint8_t> scan_freq_bytes;  ///< The list make_scan() points at.
  /// Starts the io scan on a configured radio; the chip's receive record starts empty after it.
  void start_scan(uint16_t hold_us = 2500) {
    configure();
    radio.rx_scan(make_scan(hold_us));
    chip.receive_freqs_.clear();
  }

  /// The io 868 params, with @p sync_timeout_us (0 = the longest wait).
  void configure_gfsk(uint32_t sync_timeout_us = 250000) {
    radio.set_profile(::bridle::PhyProfile::GFSK_RAW);
    const GfskParams wanted = io868::params(sync_timeout_us);
    GfskParams applied;
    ASSERT_TRUE(radio.check_gfsk(wanted, applied));
    radio.set_gfsk(applied);
  }
  /// Receiving on @p freq with the radio configured; the chip's receive record starts empty.
  void start_gfsk_rx(uint32_t freq = F868_CH2, uint32_t sync_timeout_us = 250000) {
    configure_gfsk(sync_timeout_us);
    radio.rx_on(freq, false);
    chip.receive_freqs_.clear();
  }
  /// The sync word of a frame whose preamble was detected at the current time ends @p after_us later.
  void sync_seen(uint32_t after_us = 600) {
    const uint32_t t = platform.now_us() + after_us;
    radio.on_frame_start(t, gfsk::rx_end_deadline_us(t, IO868_RX_CAPTURE_BYTES, IO868_BITRATE, 500), 0);
  }
  /// The `rx_capture_bytes` bytes after the sync word, as the chip hands them over.
  hal::RxFrame gfsk_frame() {
    raw.assign(IO868_RX_CAPTURE_BYTES, 0xA5);
    hal::RxFrame frame;
    frame.t_sync_us = platform.now_us();
    frame.freq_hz = chip.freq_hz_;
    frame.psdu = raw.data();
    frame.len = IO868_RX_CAPTURE_BYTES;
    frame.rssi_dbm = -72;
    frame.fcs = ::bridle::FcsState::NOT_CHECKED;
    return frame;
  }
  std::vector<uint8_t> raw;  ///< The bytes gfsk_frame() carries.

  /// Everything queued so far, oldest first, removed from the queue.
  std::vector<Wire> drain() {
    std::vector<Wire> out;
    QueuedEvent e;
    while (queue.pop(e))
      out.push_back({e.msg_type, 0, std::vector<uint8_t>(e.body, e.body + e.len)});
    return out;
  }
  /// The message types of @p events.
  static std::vector<uint8_t> types(const std::vector<Wire> &events) {
    std::vector<uint8_t> out;
    for (const Wire &w : events)
      out.push_back(w.msg_type);
    return out;
  }
  static constexpr uint8_t T(MsgType t) { return static_cast<uint8_t>(t); }
  /// @p wire decoded as @p Fields; fails the test when it does not decode.
  template<class Fields> static Fields fields(const Wire &wire) {
    Fields out;
    EXPECT_TRUE(decode_body(wire, out));
    return out;
  }
};

// === The diagram of spec §9, one row per arrow ===

struct Arrow {
  const char *arrow;                   ///< The arrow as spec §9 writes it.
  std::function<void(Rig &)> setup;    ///< Brings the radio to the arrow's source state.
  std::function<void(Rig &)> action;   ///< The event on the arrow.
  RadioState from;                     ///< State before the action.
  RadioState to;                       ///< State after.
  std::function<void(Rig &)> check{};  ///< What else the arrow implies; may be empty.
};

TEST(RadioDiagram, EveryTransitionOfSpecSection9) {
  const std::vector<Arrow> arrows = {
      {"Unconfigured --> Idle: phy_profile and required params set", [](Rig &) {}, [](Rig &t) { t.configure(); },
       RadioState::UNCONFIGURED, RadioState::IDLE},
      {"Idle --> Rx: rx_on", [](Rig &t) { t.configure(); }, [](Rig &t) { t.radio.rx_on(CH20, false); },
       RadioState::IDLE, RadioState::RX},
      {"Rx --> Idle: idle", [](Rig &t) { t.start_rx(); }, [](Rig &t) { t.radio.idle(); }, RadioState::RX,
       RadioState::IDLE},
      {"Rx --> Rx: rx_on (another frequency)", [](Rig &t) { t.start_rx(); }, [](Rig &t) { t.radio.rx_on(CH26, false); },
       RadioState::RX, RadioState::RX, [](Rig &t) { EXPECT_EQ(t.chip.freq_hz_, CH26); }},
      {"Receiving --> Idle: idle (frame dropped, no rx_abort)",
       [](Rig &t) {
         t.mask = ALL_EVENTS;
         t.start_rx();
         t.rx_start();
         t.radio.rx_on(CH26, false);  // deferred until the frame ends
         t.drain();
       },
       [](Rig &t) { t.radio.idle(); }, RadioState::RECEIVING, RadioState::IDLE,
       [](Rig &t) {
         t.platform.advance(20000);
         EXPECT_TRUE(t.drain().empty()) << "no rx_frame and no rx_abort for the dropped frame";
         EXPECT_EQ(t.stats.rx_abort, 0U);
         EXPECT_EQ(t.chip.freq_hz_, CH20) << "the waiting retune was taken, not applied to an idle chip";
       }},
      {"Rx --> Receiving: frame arriving (SFD)", [](Rig &t) { t.start_rx(); }, [](Rig &t) { t.rx_start(); },
       RadioState::RX, RadioState::RECEIVING},
      {"Receiving --> Rx: frame end (event queued, waiting retune applied)",
       [](Rig &t) {
         t.start_rx();
         t.rx_start();
       },
       [](Rig &t) { t.radio.on_frame_end(t.rx_frame()); }, RadioState::RECEIVING, RadioState::RX},
      {"Receiving --> Rx: abort (port gave up)",
       [](Rig &t) {
         t.start_rx();
         t.rx_start();
       },
       [](Rig &t) { t.radio.on_rx_abort(t.platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR)); },
       RadioState::RECEIVING, RadioState::RX},
      {"Receiving --> Rx: abort (no end after sync)",
       [](Rig &t) {
         t.start_rx();
         t.rx_start();
       },
       [](Rig &t) { t.platform.advance(20000); }, RadioState::RECEIVING, RadioState::RX},
      {"Idle --> Tx: tx", [](Rig &t) { t.configure(); }, [](Rig &t) { t.radio.tx(1, t.make_tx()); }, RadioState::IDLE,
       RadioState::TX},
      {"Rx --> Tx: tx", [](Rig &t) { t.start_rx(); }, [](Rig &t) { t.radio.tx(1, t.make_tx()); }, RadioState::RX,
       RadioState::TX},
      {"Receiving --> Tx: tx (rx_abort tx_started)",
       [](Rig &t) {
         t.start_rx();
         t.rx_start();
       },
       [](Rig &t) { t.radio.tx(1, t.make_tx()); }, RadioState::RECEIVING, RadioState::TX},
      {"Tx --> Rx: then_rx (TxMain --> Rx)",
       [](Rig &t) {
         t.configure();
         t.radio.tx(1, t.make_tx(::bridle::tx_flags::THEN_RX));
       },
       [](Rig &t) { t.radio.on_tx_frame_done(100, 800); }, RadioState::TX, RadioState::RX},
      {"Tx --> Idle: no then_rx (TxMain --> Idle)",
       [](Rig &t) {
         t.configure();
         t.radio.tx(1, t.make_tx());
       },
       [](Rig &t) { t.radio.on_tx_frame_done(100, 800); }, RadioState::TX, RadioState::IDLE},
      {"Tx --> Strobe: strobe present (the first strobe frame goes to the chip, not the main frame)",
       [](Rig &t) { t.configure(); }, [](Rig &t) { t.radio.tx(1, t.make_strobe_tx(2)); }, RadioState::IDLE,
       RadioState::TX,
       [](Rig &t) {
         ASSERT_EQ(t.chip.transmissions_.size(), 1U);
         EXPECT_EQ(t.chip.transmissions_[0].payload.size(), 3U);
       }},
      {"Strobe --> TxMain: last slot + main_gap (the main frame goes to the chip)",
       [](Rig &t) {
         t.configure();
         t.radio.tx(1, t.make_strobe_tx(1));
       },
       [](Rig &t) { t.radio.on_tx_frame_done(100, 452); }, RadioState::TX, RadioState::TX,
       [](Rig &t) {
         ASSERT_EQ(t.chip.transmissions_.size(), 2U);
         EXPECT_EQ(t.chip.transmissions_[1].payload, t.payload);
         EXPECT_TRUE(t.drain().empty());  // no tx_done for a strobe frame
       }},
      // The gfsk_raw arrows: a preamble is a frame arriving, and its sync timeout ends it.
      {"Rx --> Receiving: frame arriving (preamble, gfsk_raw)", [](Rig &t) { t.start_gfsk_rx(); },
       [](Rig &t) { t.radio.on_preamble(t.platform.now_us()); }, RadioState::RX, RadioState::RECEIVING},
      {"Receiving --> Rx: abort (no sync word within sync_timeout_us, waiting retune applied)",
       [](Rig &t) {
         t.start_gfsk_rx(F868_CH1, 250000);
         t.radio.on_preamble(t.platform.now_us());
         t.radio.rx_on(F868_CH3, false);
       },
       [](Rig &t) { t.platform.advance(250000); }, RadioState::RECEIVING, RadioState::RX,
       [](Rig &t) { EXPECT_EQ(t.chip.receive_freqs_, std::vector<uint32_t>{F868_CH3}); }},
      {"Receiving --> Rx: frame end after a preamble and a sync word (gfsk_raw)",
       [](Rig &t) {
         t.start_gfsk_rx();
         t.radio.on_preamble(t.platform.now_us());
         t.sync_seen();
       },
       [](Rig &t) { t.radio.on_frame_end(t.gfsk_frame()); }, RadioState::RECEIVING, RadioState::RX},
      {"Receiving --> Tx: tx (rx_abort tx_started, a preamble is a frame too)",
       [](Rig &t) {
         t.start_gfsk_rx();
         t.radio.on_preamble(t.platform.now_us());
       },
       [](Rig &t) { t.radio.tx(1, t.make_tx()); }, RadioState::RECEIVING, RadioState::TX},
      // The scan arrows.
      {"Idle --> Scan: rx_scan", [](Rig &t) { t.configure(); }, [](Rig &t) { t.radio.rx_scan(t.make_scan()); },
       RadioState::IDLE, RadioState::SCAN,
       [](Rig &t) { EXPECT_EQ(t.chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0}); }},
      {"Rx --> Scan: rx_scan", [](Rig &t) { t.start_rx(); }, [](Rig &t) { t.radio.rx_scan(t.make_scan()); },
       RadioState::RX, RadioState::SCAN},
      {"Scan --> Rx: rx_on (another frequency)", [](Rig &t) { t.start_scan(); },
       [](Rig &t) { t.radio.rx_on(CH26, false); }, RadioState::SCAN, RadioState::RX,
       [](Rig &t) { EXPECT_EQ(t.chip.freq_hz_, CH26); }},
      {"Scan --> Rx: rx_on (keeps the scan's frequency)",
       [](Rig &t) {
         t.start_scan();
         t.platform.advance(1000);
       },
       [](Rig &t) { t.radio.rx_on(SCAN_F1, false); }, RadioState::SCAN, RadioState::RX,
       [](Rig &t) { EXPECT_EQ(t.chip.freq_hz_, SCAN_F1); }},
      {"Scan --> Idle: idle", [](Rig &t) { t.start_scan(); }, [](Rig &t) { t.radio.idle(); }, RadioState::SCAN,
       RadioState::IDLE},
      {"Scan --> Scan: dwell expired, no frame arriving and no hold (next frequency)", [](Rig &t) { t.start_scan(); },
       [](Rig &t) { t.platform.advance(1000); }, RadioState::SCAN, RadioState::SCAN,
       [](Rig &t) { EXPECT_EQ(t.chip.receive_freqs_, std::vector<uint32_t>{SCAN_F1}); }},
      {"Scan --> Receiving: frame arriving", [](Rig &t) { t.start_scan(); }, [](Rig &t) { t.rx_start(); },
       RadioState::SCAN, RadioState::RECEIVING},
      {"Scan --> Tx: tx", [](Rig &t) { t.start_scan(); }, [](Rig &t) { t.radio.tx(1, t.make_tx()); }, RadioState::SCAN,
       RadioState::TX},
      {"Receiving --> Scan: frame end while scanning (hold_us starts)",
       [](Rig &t) {
         t.start_scan();
         t.rx_start();
       },
       [](Rig &t) { t.radio.on_frame_end(t.rx_frame()); }, RadioState::RECEIVING, RadioState::SCAN},
      {"Receiving --> Scan: abort while scanning (hold_us starts)",
       [](Rig &t) {
         t.start_scan();
         t.rx_start();
       },
       [](Rig &t) { t.radio.on_rx_abort(t.platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR)); },
       RadioState::RECEIVING, RadioState::SCAN},
  };
  for (const Arrow &arrow : arrows) {
    SCOPED_TRACE(arrow.arrow);
    Rig rig;
    arrow.setup(rig);
    ASSERT_EQ(rig.radio.state(), arrow.from);
    arrow.action(rig);
    EXPECT_EQ(rig.radio.state(), arrow.to);
    if (arrow.check)
      arrow.check(rig);
  }
}

/// The fixture of the rule tests: the rig's members are the test's members.
class RadioTest : public ::testing::Test, public Rig {};

// === Retune guard (spec §3.1) ===

TEST_F(RadioTest, RxOn_WhileIdleStartsReceivingOnTheFrequencyItNames) {
  configure();
  radio.rx_on(CH26, false);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, RxOn_OnTheFrequencyTheRadioIsOnChangesNothing) {
  start_rx(CH20);
  radio.rx_on(CH20, false);
  radio.rx_on(CH20, true);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, RxOn_ToTheCurrentFrequencyCancelsAWaitingRetuneAndNeverAbortsAFrame) {
  mask = ALL_EVENTS;
  start_rx(CH20);
  rx_start();
  drain();
  radio.rx_on(CH26, false);  // pending
  radio.rx_on(CH20, true);   // back to the frequency the frame is on: nothing to retune, nothing to abort
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  EXPECT_TRUE(drain().empty());
  radio.on_frame_end(rx_frame());
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "the cancelled retune was not applied";
}

TEST_F(RadioTest, Retune_InRxAppliesAtOnce) {
  start_rx();
  radio.rx_on(CH26, false);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Retune_DuringFrameWaitsForItsEnd) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Retune_FrameEventsCarryTheFrequencyTheFrameStartedOn) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.on_frame_end(rx_frame());
  const auto events = drain();
  ASSERT_EQ(types(events), (std::vector<uint8_t>{T(MsgType::RX_START), T(MsgType::RX_FRAME)}));
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).freq_hz, CH20);
}

TEST_F(RadioTest, Retune_WaitingOneIsReplacedByANewerOne) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.rx_on(CH11, false);
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH11});
}

TEST_F(RadioTest, Retune_WaitingOneAppliesAfterAnAbortToo) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.on_rx_abort(platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR));
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
}

TEST_F(RadioTest, Retune_ForcedMidFrameAbortsItAndAppliesAtOnce) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  drain();
  radio.rx_on(CH26, true);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_EQ(radio.state(), RadioState::RX);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  const auto abort = fields<codec::FrameEvent>(events[0]);
  EXPECT_EQ(abort.code, static_cast<uint8_t>(RxAbortReason::FORCED_RETUNE));
  EXPECT_EQ(abort.freq_hz, CH20);
  EXPECT_EQ(stats.rx_abort, 1U);
}

TEST_F(RadioTest, Retune_ForcedSupersedesAWaitingOne) {
  start_rx();
  rx_start();
  radio.rx_on(CH11, false);
  radio.rx_on(CH26, true);
  rx_start();
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});  // CH11 never applied
}

TEST_F(RadioTest, Retune_DuringTxAppliesAfterIt) {
  configure();
  radio.tx(1, make_tx(::bridle::tx_flags::THEN_RX));
  radio.rx_on(CH26, true);  // even forced: nothing is being received
  EXPECT_TRUE(chip.receive_freqs_.empty());
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Retune_RxOnDuringTxWithoutThenRxReceivesOnTheNewFrequencyAfterIt) {
  configure();
  radio.tx(1, make_tx());
  radio.rx_on(CH26, false);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Retune_WaitingOneIsDroppedByIdle) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.idle();
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  chip.receive_freqs_.clear();
  radio.rx_on(CH11, false);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH11});
}

// === Receive path ===

TEST_F(RadioTest, Rx_FrameIsQueuedWithItsFields) {
  start_rx();
  rx_start();
  radio.on_frame_end(rx_frame());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_FRAME)});
  const auto rx = fields<codec::RxFrame>(events[0]);
  EXPECT_EQ(rx.freq_hz, CH20);
  EXPECT_EQ(rx.rssi_dbm, -61);
  EXPECT_EQ(rx.lqi, 7);
  EXPECT_EQ(rx.fcs, static_cast<uint8_t>(::bridle::FcsState::OK));
  EXPECT_EQ(std::vector<uint8_t>(rx.payload, rx.payload + rx.payload_len), psdu);
  EXPECT_EQ(stats.rx_ok, 1U);
}

TEST_F(RadioTest, Rx_FrameEndWithoutARetuneDoesNotTouchTheChip) {
  start_rx();
  rx_start();
  radio.on_frame_end(rx_frame());
  EXPECT_TRUE(chip.receive_freqs_.empty());
}

TEST_F(RadioTest, Rx_EventsOutsideAReceptionAreIgnored) {
  mask = ALL_EVENTS;
  configure();
  rx_start();  // idle
  radio.on_frame_end(rx_frame());
  radio.on_rx_abort(0, 0);
  EXPECT_TRUE(drain().empty());
  radio.rx_on(CH20, false);
  radio.on_frame_end(rx_frame());  // no rx_start first
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_ok, 0U);
}

TEST_F(RadioTest, Rx_SecondFrameStartInsideAFrameChangesNothing) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  rx_start();
  EXPECT_EQ(drain().size(), 1U);
}

TEST_F(RadioTest, Rx_AFrameThePortLostIsCountedAndReportedAndTheReceiverIsNotRestarted) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  drain();
  radio.on_frame_lost(platform.now_us());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(stats.rx_abort, 1U);
  EXPECT_EQ(radio.state(), RadioState::RX) << "the open reception is closed";
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "the receiver may be inside the next frame already";
  platform.advance(20000);
  EXPECT_TRUE(drain().empty()) << "the end timer of the lost frame is cancelled";
  EXPECT_EQ(stats.rx_abort, 1U);
}

TEST_F(RadioTest, Rx_ALostFrameIsReportedAtTheTimeThePortGives) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  drain();
  const uint32_t sync_us = platform.now_us() - 700;  // the lost frame's SFD, found lost later
  radio.on_frame_lost(sync_us);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).t_us, sync_us);
}

TEST_F(RadioTest, Rx_TheFrameAfterALostOneIsReceivedAsUsual) {
  start_rx();
  rx_start();
  radio.on_frame_lost(platform.now_us());
  rx_start();
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(types(drain()), std::vector<uint8_t>{T(MsgType::RX_FRAME)});
  EXPECT_EQ(stats.rx_ok, 1U);
  EXPECT_EQ(stats.rx_abort, 1U);
}

TEST_F(RadioTest, Rx_AFrameLostBeforeItsStartWasReportedIsCountedToo) {
  mask = ALL_EVENTS;
  start_rx();
  radio.on_frame_lost(platform.now_us());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).freq_hz, CH20);
  EXPECT_EQ(stats.rx_abort, 1U);
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Rx_ALostFrameDoesNotCutAWaitingRetuneShort) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);  // waits for the frame
  radio.on_frame_lost(platform.now_us());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26}) << "the retune the frame held is made now";
}

TEST_F(RadioTest, Rx_AShortFrameThePortLostIsNotCountedTwice) {
  configure();
  radio.set_rx_min_psdu(10);
  radio.rx_on(CH20, false);
  rx_start(5);  // below rx_min_psdu: counted in rx_short, no event
  radio.on_frame_lost(platform.now_us());
  EXPECT_EQ(stats.rx_short, 1U);
  EXPECT_EQ(stats.rx_abort, 0U);
}

TEST_F(RadioTest, Rx_ALostFrameOutsideRxIsIgnored) {
  configure();
  radio.on_frame_lost(platform.now_us());  // idle: whatever cut the reception counted it
  EXPECT_EQ(stats.rx_abort, 0U);
}

TEST_F(RadioTest, Rx_EndTimeoutAbortsAFrameThatNeverEnds) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start(16);
  drain();
  const uint32_t deadline = ieee802154::rx_end_deadline_us(platform.now_us(), 16);
  platform.advance_to(deadline - 1);
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  platform.advance_to(deadline);
  EXPECT_EQ(radio.state(), RadioState::RX);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).code, static_cast<uint8_t>(RxAbortReason::NO_END_AFTER_SYNC));
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH20});  // listening afresh
}

TEST_F(RadioTest, Rx_EndTimeoutWaitsWhilePortHasAnUnservicedEndSignal) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start(16);
  drain();
  chip.end_pending_ = true;  // the chip signalled the end in time; the port's main loop has not read it yet
  platform.advance_to(ieee802154::rx_end_deadline_us(platform.now_us(), 16) + 3000);
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  EXPECT_TRUE(drain().empty());
  chip.end_pending_ = false;  // serviced: no frame came, so the next look aborts
  platform.advance(2000);
  EXPECT_EQ(types(drain()), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
}

TEST_F(RadioTest, Rx_EndTimeoutWithAWaitingRetuneRetunesOnce) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  platform.advance(20000);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
}

TEST_F(RadioTest, Rx_FrameEndStopsTheEndTimeout) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  radio.on_frame_end(rx_frame());
  drain();
  platform.advance(20000);
  EXPECT_TRUE(drain().empty());
  EXPECT_FALSE(platform.armed_);
}

TEST_F(RadioTest, Rx_IdleMidFrameDropsItSilently) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  drain();
  radio.idle();
  platform.advance(20000);
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_EQ(stats.rx_abort, 0U);
}

// === Signal readings (spec §3.1 get_rssi) ===

TEST_F(RadioTest, Rssi_IsAskedOfTheChipAndAnsweredWithItsReading) {
  start_rx();
  chip.rssi_dbm_ = -42;
  radio.request_rssi(9);
  EXPECT_EQ(chip.rssi_requests_, 1);
  EXPECT_FALSE(radio.reading_pending());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RSSI)});
  const auto rssi = fields<codec::Rssi>(events[0]);
  EXPECT_EQ(rssi.cmd_seq, 9);
  EXPECT_EQ(rssi.radio, 0);
  EXPECT_EQ(rssi.rssi_dbm, -42);
}

TEST_F(RadioTest, Rssi_IsNotAnsweredUntilTheChipHasItsReading) {
  start_rx();
  chip.hold_rssi_ = true;  // the receiver is still starting
  radio.request_rssi(9);
  EXPECT_TRUE(radio.reading_pending());
  EXPECT_TRUE(drain().empty()) << "no reply from an earlier level, and none before the chip answers";
  platform.advance(500);
  EXPECT_TRUE(radio.reading_pending());
  EXPECT_TRUE(drain().empty());
  chip.rssi_dbm_ = -71;
  chip.answer_rssi();
  EXPECT_FALSE(radio.reading_pending());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RSSI)});
  EXPECT_EQ(fields<codec::Rssi>(events[0]).rssi_dbm, -71);
}

// === The deadline of an open reading ===

TEST(ReadingDeadline, IsTheProfilesBoundPlusTheDwellExtensionPlusTheMargin) {
  using namespace kite::core::reading;
  EXPECT_EQ(deadline_us(::bridle::PhyProfile::IEEE802154_OQPSK_250K, 70), BOUND_802154_US + 70 + MARGIN_US);
  EXPECT_EQ(deadline_us(::bridle::PhyProfile::GFSK_RAW, 213), BOUND_GFSK_US + 213 + MARGIN_US);
  EXPECT_EQ(bound_us(::bridle::PhyProfile::GFSK_RAW), BOUND_GFSK_US);
  EXPECT_GT(MARGIN_US, 0U);
}

TEST(ReadingDeadline, TheBoundsAreTheReleasesReplyFiguresPerProfile) {
  using namespace kite::core::reading;
  EXPECT_FALSE(BOUNDS_ARE_PLACEHOLDERS);
  EXPECT_EQ(BOUND_802154_US, ::bridle::profile_ieee802154_oqpsk_250k::GET_RSSI_REPLY_US);
  EXPECT_EQ(BOUND_GFSK_US, ::bridle::profile_gfsk_raw::GET_RSSI_REPLY_US);
  EXPECT_EQ(bound_us(::bridle::PhyProfile::IEEE802154_OQPSK_250K), BOUND_802154_US);
}

TEST_F(RadioTest, Rssi_AReadingStillOpenAtItsDeadlineIsARadioFaultAndTheRadioIsIdle) {
  start_rx();
  chip.hold_rssi_ = true;
  radio.request_rssi(9);
  const uint32_t deadline =
      reading::deadline_us(::bridle::PhyProfile::IEEE802154_OQPSK_250K, chip.info().rssi_ready_us);
  platform.advance(deadline - 1);
  EXPECT_TRUE(radio.reading_pending());
  EXPECT_TRUE(drain().empty());
  platform.advance(1);
  EXPECT_FALSE(radio.reading_pending());
  const auto events = drain();
  ASSERT_GE(events.size(), 1U);
  ASSERT_EQ(events[0].msg_type, T(MsgType::ERROR));
  const auto error = fields<codec::Error>(events[0]);
  EXPECT_EQ(error.cmd_seq, 9) << "the fault answers the get_rssi";
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::RADIO_FAULT));
  EXPECT_EQ(error.detail, reading::FAULT_READING_OVERDUE);
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  chip.answer_rssi();  // the port answers late: nothing more is sent
  EXPECT_EQ(types(drain()).size(), 0U);
}

TEST_F(RadioTest, AFaultLeavesTheRadioIdleWhateverItWasDoing) {
  for (const auto &doing : std::vector<std::function<void()>>{[&] { start_rx(); },
                                                              [&] {
                                                                start_rx();
                                                                rx_start();
                                                              },
                                                              [&] { start_scan(); },
                                                              [&] {
                                                                configure();
                                                                radio.tx(1, make_tx(::bridle::tx_flags::THEN_RX));
                                                              }}) {
    doing();
    radio.on_radio_fault(2);
    EXPECT_EQ(radio.state(), RadioState::IDLE);
    drain();
    platform.advance(100000);
    EXPECT_TRUE(drain().empty()) << "nothing, no scan hop or timeout, brings it back";
  }
}

TEST_F(RadioTest, Rssi_AnAnswerInTimeCancelsTheDeadline) {
  start_rx();
  chip.hold_rssi_ = true;
  radio.request_rssi(9);
  platform.advance(100);
  chip.answer_rssi();
  drain();
  platform.advance(100000);
  EXPECT_TRUE(drain().empty()) << "no fault after an answered reading";
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Rssi_TheDeadlineHoldsAcrossTheClockWrap) {
  start_rx();
  platform.now_ = 0xFFFFFF00U;
  chip.hold_rssi_ = true;
  radio.request_rssi(9);
  const uint32_t deadline =
      reading::deadline_us(::bridle::PhyProfile::IEEE802154_OQPSK_250K, chip.info().rssi_ready_us);
  platform.advance_to(0xFFFFFF00U + deadline - 1);
  EXPECT_TRUE(radio.reading_pending());
  platform.advance_to(0xFFFFFF00U + deadline);
  EXPECT_FALSE(radio.reading_pending());
  EXPECT_EQ(radio.state(), RadioState::IDLE);
}

TEST_F(RadioTest, Rssi_AResetCancelsTheDeadline) {
  start_rx();
  chip.hold_rssi_ = true;
  radio.request_rssi(9);
  radio.reset();
  platform.advance(100000);
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, Rssi_WorksWhileScanning) {
  start_scan();
  chip.rssi_dbm_ = -50;
  radio.request_rssi(3);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RSSI)});
  EXPECT_EQ(fields<codec::Rssi>(events[0]).rssi_dbm, -50);
}

TEST_F(RadioTest, Rssi_ACommandThatCannotBeAnsweredIsAnsweredByTheFaultThatEndsIt) {
  start_rx();
  chip.hold_rssi_ = true;
  radio.request_rssi(9);
  radio.on_radio_fault(3);
  EXPECT_FALSE(radio.reading_pending());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::ERROR)}) << "one reply, not a second one for the fault";
  const auto error = fields<codec::Error>(events[0]);
  EXPECT_EQ(error.cmd_seq, 9);
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::RADIO_FAULT));
  EXPECT_EQ(error.detail, 3);
  chip.answer_rssi();  // a late answer of the chip after the fault changes nothing
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, Rssi_ALateReadingAfterAResetIsIgnored) {
  start_rx();
  chip.hold_rssi_ = true;
  radio.request_rssi(9);
  radio.reset();
  EXPECT_FALSE(radio.reading_pending());
  chip.answer_rssi();
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, Rssi_ADwellThatEndsWhileAReadingIsOpenIsExtendedUntilTheReadingArrives) {
  start_scan();
  chip.hold_rssi_ = true;
  radio.request_rssi(4);
  platform.advance(1000);  // the dwell is over
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "retuning would restart the receiver and the reading with it";
  platform.advance(100);
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "and it stays extended until the reading arrives";
  chip.answer_rssi();
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F1}) << "the scan goes on with the next frequency";
  EXPECT_EQ(radio.state(), RadioState::SCAN);
}

TEST_F(RadioTest, Rssi_TheExtensionIsOnceForTheReadingAndTheNextOneIsNotExtended) {
  start_scan();
  chip.hold_rssi_ = true;
  radio.request_rssi(4);
  platform.advance(1000);
  chip.answer_rssi();
  chip.receive_freqs_.clear();
  platform.advance(1000);  // the dwell after the extension runs as any other
  EXPECT_EQ(chip.receive_freqs_.size(), 1U);
}

TEST_F(RadioTest, Rssi_AHopThatWaitedForAReadingIsDroppedWhenAFrameBeganMeanwhileOrTheScanEnded) {
  start_scan();
  chip.hold_rssi_ = true;
  radio.request_rssi(4);
  platform.advance(1000);
  rx_start();  // a frame arrives on the frequency the scan is on
  chip.answer_rssi();
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "the frame is not cut off";
  radio.on_frame_end(rx_frame());
  chip.receive_freqs_.clear();
  radio.idle();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
}

TEST_F(RadioTest, Rssi_AReadingThatOutlastsSeveralDwellsSkipsNoFrequency) {
  start_scan();
  chip.hold_rssi_ = true;
  radio.request_rssi(4);
  platform.advance(2500);  // two dwells fall due while the reading is open
  EXPECT_TRUE(chip.receive_freqs_.empty());
  chip.answer_rssi();
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F1}) << "the next frequency, not the one after it";
}

TEST_F(RadioTest, Rssi_AHopHeldByAReadingAndThenByAFrameGoesOnToTheNextFrequency) {
  start_scan(0);
  chip.hold_rssi_ = true;
  radio.request_rssi(4);
  platform.advance(1000);
  rx_start();
  chip.answer_rssi();
  radio.on_frame_end(rx_frame());
  platform.advance(0);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F1}) << "the frequency the held hop was due to visit";
}

TEST_F(RadioTest, Scan_AListOfOneFrequencyNeverRestartsTheReceiver) {
  configure();
  codec::RxScan scan = make_scan();
  scan.num_freqs = 1;
  radio.rx_scan(scan);
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "a hop to the frequency the radio is on would lose frames";
  EXPECT_EQ(radio.state(), RadioState::SCAN);
}

// === A command that waits (spec §2.2) ===

TEST_F(RadioTest, Waiting_ARetuneBehindAFrameWaitsUntilTheFrameEnds) {
  start_rx();
  EXPECT_FALSE(radio.command_waiting());
  rx_start();
  radio.rx_on(CH26, false);
  EXPECT_TRUE(radio.command_waiting());
  radio.on_frame_end(rx_frame());
  EXPECT_FALSE(radio.command_waiting());
}

TEST_F(RadioTest, Waiting_AnRxScanBehindAFrameWaitsAndDoesNotCutTheFrame) {
  start_rx();
  rx_start();
  const int idles = chip.idle_calls_;
  radio.rx_scan(make_scan());
  EXPECT_TRUE(radio.command_waiting());
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "the chip is not retuned while the frame is arriving";
  EXPECT_EQ(chip.idle_calls_, idles);
  radio.on_frame_end(rx_frame());
  EXPECT_FALSE(radio.command_waiting());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0});
}

TEST_F(RadioTest, Waiting_ACommandDuringATransmissionWaitsUntilItEnds) {
  configure();
  for (const auto &command : std::vector<std::function<void()>>{
           [&] { radio.rx_on(CH26, false); }, [&] { radio.rx_scan(make_scan()); }, [&] { radio.idle(); }}) {
    radio.tx(1, make_tx());
    EXPECT_FALSE(radio.command_waiting());
    command();
    EXPECT_TRUE(radio.command_waiting());
    radio.on_tx_frame_done(100, 800);
    EXPECT_FALSE(radio.command_waiting());
  }
}

TEST_F(RadioTest, Waiting_AnRxOnToTheFramesFrequencyReplacesAWaitingRetuneWithNone) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.rx_on(CH20, false);
  EXPECT_FALSE(radio.command_waiting());
  radio.on_frame_end(rx_frame());
  EXPECT_TRUE(chip.receive_freqs_.empty());
}

TEST_F(RadioTest, Waiting_AnRxScanReplacesAWaitingRetune) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.rx_scan(make_scan());
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0}) << "the scan took effect, the retune never did";
}

TEST_F(RadioTest, Waiting_AnIdleReplacesAWaitingRetune) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.idle();
  EXPECT_FALSE(radio.command_waiting());
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_TRUE(chip.receive_freqs_.empty());
}

TEST_F(RadioTest, Waiting_ATxReplacesAWaitingRetuneAlsoWhenItIsAnsweredChannelBusy) {
  start_rx();
  rx_start();
  radio.rx_on(CH26, false);
  radio.tx(1, make_tx(::bridle::tx_flags::CCA));  // the tx has begun, so it replaces the retune
  radio.on_tx_busy(-40);
  EXPECT_FALSE(radio.command_waiting());
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "the dropped retune never takes effect";
}

TEST_F(RadioTest, Waiting_ALaterCommandReplacesAWaitingScan) {
  start_rx(CH26);
  rx_start();
  radio.rx_scan(make_scan());
  radio.rx_on(CH11, false);  // the scan is gone, the retune waits instead
  EXPECT_TRUE(radio.command_waiting());
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH11});
  platform.advance(10000);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH11}) << "no scan hops";
}

TEST_F(RadioTest, Waiting_ALaterCommandReplacesOneThatWaitsForATransmission) {
  configure();
  radio.tx(1, make_tx());
  radio.rx_scan(make_scan());
  radio.idle();  // replaces the scan
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_TRUE(chip.receive_freqs_.empty());
}

// === event_mask gating (spec §4) ===

TEST_F(RadioTest, EventMask_ClearMeansNoRxStartNoBadFcsNoAbort) {
  start_rx();
  rx_start();
  radio.on_frame_end(rx_frame(false));
  rx_start();
  radio.on_rx_abort(platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR));
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, EventMask_CountersCountWhateverTheMask) {
  start_rx();
  rx_start();
  radio.on_frame_end(rx_frame(false));
  rx_start();
  radio.on_rx_abort(platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR));
  rx_start();
  radio.on_frame_end(rx_frame(true));
  EXPECT_EQ(stats.rx_fcs_bad, 1U);
  EXPECT_EQ(stats.rx_abort, 1U);
  EXPECT_EQ(stats.rx_ok, 1U);
}

TEST_F(RadioTest, EventMask_GoodFramesAreReportedWithoutAnyBit) {
  start_rx();
  rx_start();
  radio.on_frame_end(rx_frame(true));
  EXPECT_EQ(types(drain()), std::vector<uint8_t>{T(MsgType::RX_FRAME)});
}

TEST_F(RadioTest, EventMask_EachBitEnablesOnlyItsOwnEvent) {
  using namespace ::bridle::event_mask;
  struct Case {
    uint8_t bit;
    std::vector<uint8_t> expected;  ///< What one frame with a bad FCS and one abort produce.
  };
  const Case cases[] = {
      {RX_START, {T(MsgType::RX_START), T(MsgType::RX_START)}},
      {RX_FCS_BAD, {T(MsgType::RX_FRAME)}},
      {RX_ABORT, {T(MsgType::RX_ABORT)}},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(int(c.bit));
    Rig rig;
    rig.mask = c.bit;
    rig.start_rx();
    rig.rx_start();
    rig.radio.on_frame_end(rig.rx_frame(false));
    rig.rx_start();
    rig.radio.on_rx_abort(rig.platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR));
    EXPECT_EQ(Rig::types(rig.drain()), c.expected);
  }
}

TEST_F(RadioTest, EventMask_BadFcsRxFrameCarriesTheBadState) {
  mask = ::bridle::event_mask::RX_FCS_BAD;
  start_rx();
  rx_start();
  radio.on_frame_end(rx_frame(false));
  const auto events = drain();
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(fields<codec::RxFrame>(events[0]).fcs, static_cast<uint8_t>(::bridle::FcsState::BAD));
}

// === Counters (spec §3.2 "Counters") ===

TEST_F(RadioTest, Counters_AFrameIsCountedByItsFcsWhateverTheEventMaskReports) {
  start_rx();  // event_mask 0: a frame with a bad FCS is not reported
  rx_start();
  radio.on_frame_end(rx_frame(true));
  rx_start();
  radio.on_frame_end(rx_frame(false));
  EXPECT_EQ(types(drain()), std::vector<uint8_t>{T(MsgType::RX_FRAME)}) << "only the good frame reaches the host";
  EXPECT_EQ(stats.rx_ok, 1U);
  EXPECT_EQ(stats.rx_fcs_bad, 1U) << "counted although the mask keeps its rx_frame back";
  EXPECT_EQ(stats.rx_abort, 0U);
}

TEST_F(RadioTest, Counters_RxAbortCountsEveryReasonWhetherOrNotTheEventIsEnabled) {
  start_rx();  // event_mask 0: no rx_abort event is queued
  rx_start();
  radio.on_rx_abort(platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR));
  EXPECT_EQ(stats.rx_abort, 1U) << "the port gave a frame up";
  rx_start();
  radio.rx_on(CH26, true);
  EXPECT_EQ(stats.rx_abort, 2U) << "forced_retune";
  rx_start();
  radio.tx(1, make_tx());
  EXPECT_EQ(stats.rx_abort, 3U) << "tx_started";
  EXPECT_TRUE(drain().empty()) << "none of the three was reported";
  EXPECT_EQ(stats.rx_ok + stats.rx_fcs_bad, 0U) << "an aborted reception is no frame";
}

TEST_F(RadioTest, Counters_AFrameDroppedByIdleIsNoRxAbort) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  drain();
  radio.idle();
  EXPECT_TRUE(drain().empty()) << "spec §3.1: idle drops the frame with neither rx_frame nor rx_abort";
  EXPECT_EQ(stats.rx_abort, 0U) << "no reason of the rx_abort table applies, so the counter does not move";
}

TEST_F(RadioTest, Counters_TxErrCountsAnAcceptedTxThatEndsInAnErrorAndTxOkOneThatEndsInTxDone) {
  configure();
  radio.tx(1, make_tx(::bridle::tx_flags::CCA));
  radio.on_tx_busy(-40);
  EXPECT_EQ(stats.tx_err, 1U) << "channel_busy";
  radio.tx(2, make_tx());
  radio.on_radio_fault(3);
  EXPECT_EQ(stats.tx_err, 2U) << "radio_fault during the transmission";
  radio.tx(3, make_tx());
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(stats.tx_ok, 1U);
  EXPECT_EQ(stats.tx_err, 2U);
  ASSERT_EQ(types(drain()), (std::vector<uint8_t>{T(MsgType::ERROR), T(MsgType::ERROR), T(MsgType::TX_DONE)}));
}

TEST_F(RadioTest, Counters_AFaultOutsideATransmissionIsNoTxErr) {
  start_rx();
  radio.on_radio_fault(3);
  EXPECT_EQ(stats.tx_err, 0U) << "tx_err counts transmissions, not faults";
  EXPECT_EQ(stats.tx_ok, 0U);
}

// === Transmit path (spec §3.1, §5) ===

TEST_F(RadioTest, Tx_HandsTheFrameToTheChipAndAnswersTxDone) {
  configure();
  radio.tx(9, make_tx());
  ASSERT_EQ(chip.transmissions_.size(), 1U);
  const auto &sent = chip.transmissions_[0];
  EXPECT_EQ(sent.request.freq_hz, CH20);
  EXPECT_EQ(sent.payload, payload);
  EXPECT_FALSE(sent.request.then_rx);
  EXPECT_FALSE(sent.request.cca);
  EXPECT_TRUE(drain().empty());  // nothing is answered before the frame is out
  radio.on_tx_frame_done(150, 950);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::TX_DONE)});
  const auto done = fields<codec::TxDone>(events[0]);
  EXPECT_EQ(done.cmd_seq, 9);
  EXPECT_EQ(done.radio, 0);
  EXPECT_EQ(done.t_main_start_us, 150U);
  EXPECT_EQ(done.t_main_end_us, 950U);
  EXPECT_EQ(stats.tx_ok, 1U);
}

TEST_F(RadioTest, Tx_StartsWithinTheStartLatencyBound) {
  configure();
  platform.now_ = 5000;
  radio.tx(1, make_tx(::bridle::tx_flags::CCA));
  const uint32_t lead = chip.transmissions_.at(0).request.start_us - platform.now_;
  EXPECT_GE(lead, chip.info().ramp_up_us);  // never in the past
  EXPECT_LE(lead, 1000U);                   // spec §5: at most 1 ms, CCA included
}

TEST_F(RadioTest, Tx_StartLatencyHoldsAcrossTheClockWrap) {
  configure();
  platform.now_ = 0xFFFFFFF0U;
  radio.tx(1, make_tx());
  const uint32_t lead = chip.transmissions_.at(0).request.start_us - platform.now_;  // modulo 2^32
  EXPECT_GE(lead, chip.info().ramp_up_us);
  EXPECT_LE(lead, 1000U);
}

TEST_F(RadioTest, Tx_AtTimeStartsAtTheGivenTime) {
  configure();
  codec::Tx tx = make_tx(::bridle::tx_flags::AT_TIME);
  tx.t_main_start_us = 123456;
  radio.tx(1, tx);
  EXPECT_EQ(chip.transmissions_.at(0).request.start_us, 123456U);
}

TEST_F(RadioTest, Tx_PassesCcaThresholdThenRxAndPreambleOn) {
  configure();
  codec::Tx tx = make_tx(::bridle::tx_flags::CCA | ::bridle::tx_flags::THEN_RX);
  tx.cca_threshold_dbm = -77;
  tx.preamble_bytes = 8;
  radio.tx(1, tx);
  const auto &request = chip.transmissions_.at(0).request;
  EXPECT_TRUE(request.cca);
  EXPECT_EQ(request.cca_threshold_dbm, -77);
  EXPECT_TRUE(request.then_rx);
  EXPECT_EQ(request.preamble_bytes, 8U);
}

TEST_F(RadioTest, Tx_FrequencyBecomesTheCurrentOneSoAnRxOnToItChangesNothingAfterThenRx) {
  configure();
  codec::Tx tx = make_tx(::bridle::tx_flags::THEN_RX);
  tx.freq_hz = CH26;
  radio.tx(1, tx);
  radio.on_tx_frame_done(100, 800);
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "the shortcut left the chip listening on CH26";
  radio.rx_on(CH26, false);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Tx_DuringReceptionAbortsItForTheTransmission) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  drain();
  radio.tx(1, make_tx());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).code, static_cast<uint8_t>(RxAbortReason::TX_STARTED));
  EXPECT_EQ(chip.transmissions_.size(), 1U);
  platform.advance(20000);  // the end timer must be gone
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, Tx_NoReceptionWhileTransmitting) {
  mask = ALL_EVENTS;
  start_rx();
  radio.tx(1, make_tx());
  rx_start();
  radio.on_frame_end(rx_frame());
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(radio.state(), RadioState::TX);
}

TEST_F(RadioTest, Tx_DropsAWaitingRetuneBecauseItsFrequencyIsTheCurrentOne) {
  start_rx();
  rx_start();
  radio.rx_on(CH11, false);
  radio.tx(1, make_tx());
  radio.on_tx_frame_done(100, 800);
  radio.rx_on(CH20, false);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH20});
}

TEST_F(RadioTest, Tx_ThenRxLeavesTheChipListeningWithoutAReceiveCall) {
  configure();
  radio.tx(1, make_tx(::bridle::tx_flags::THEN_RX));
  radio.on_tx_frame_done(100, 800);
  EXPECT_TRUE(chip.receive_freqs_.empty());  // the chip's shortcut did it
  EXPECT_EQ(radio.state(), RadioState::RX);
  rx_start();
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
}

TEST_F(RadioTest, Tx_RxOnDuringTxWinsOverNoThenRx) {
  configure();
  radio.tx(1, make_tx());
  radio.rx_on(make_tx().freq_hz, false);
  EXPECT_EQ(radio.state(), RadioState::TX);
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(radio.state(), RadioState::RX);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH20});
}

TEST_F(RadioTest, Tx_IdleDuringTxWinsOverThenRx) {
  configure();
  radio.tx(1, make_tx(::bridle::tx_flags::THEN_RX));
  radio.idle();
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_GE(chip.idle_calls_, 1);
}

// === Strobe hand-over (the schedule itself: strobe_test.cpp) ===

TEST_F(RadioTest, Strobe_OneTxDoneAfterTheMainFrameCarryingTheCounts) {
  configure();
  radio.tx(8, make_strobe_tx(2, ::bridle::tx_flags::THEN_RX));
  for (int k = 0; k < 2; k++) {
    platform.now_ = chip.transmissions_.back().request.start_us + 352;
    radio.on_tx_frame_done(platform.now_ - 352, platform.now_);
    EXPECT_EQ(radio.state(), RadioState::TX);
    EXPECT_TRUE(drain().empty());
  }
  ASSERT_EQ(chip.transmissions_.size(), 3U);
  EXPECT_EQ(chip.transmissions_[2].payload, payload);
  radio.on_tx_frame_done(5000, 5900);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::TX_DONE)});
  const auto done = fields<codec::TxDone>(events[0]);
  EXPECT_EQ(done.cmd_seq, 8);
  EXPECT_EQ(done.t_main_start_us, 5000U);  // the main frame's times, not a strobe frame's
  EXPECT_EQ(done.t_main_end_us, 5900U);
  EXPECT_EQ(done.strobe_sent, 2);
  EXPECT_EQ(done.strobe_late, 0);
  EXPECT_EQ(radio.state(), RadioState::RX);
  EXPECT_EQ(stats.tx_ok, 1U);
}

TEST_F(RadioTest, Strobe_SkippedSlotsAreReportedInTxDone) {
  configure();
  radio.tx(8, make_strobe_tx(3));
  const uint32_t start = chip.transmissions_[0].request.start_us;
  // The first frame ends 2.5 periods late: slots 1 and 2 have passed, so the main frame follows.
  platform.now_ = start + 352 + 2500;
  radio.on_tx_frame_done(start, start + 352);
  ASSERT_EQ(chip.transmissions_.size(), 2U);
  EXPECT_EQ(chip.transmissions_[1].payload, payload);
  radio.on_tx_frame_done(platform.now_, platform.now_ + 900);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::TX_DONE)});
  const auto done = fields<codec::TxDone>(events[0]);
  EXPECT_EQ(done.strobe_sent, 1);
  EXPECT_EQ(done.strobe_late, 2);
}

TEST_F(RadioTest, Strobe_APlainTxAfterAStrobeReportsNoStrobe) {
  configure();
  radio.tx(1, make_strobe_tx(1));
  radio.on_tx_frame_done(1, 2);  // the strobe frame
  radio.on_tx_frame_done(3, 4);  // the main frame
  drain();
  radio.tx(2, make_tx());
  radio.on_tx_frame_done(5, 6);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::TX_DONE)});
  const auto done = fields<codec::TxDone>(events[0]);
  EXPECT_EQ(done.strobe_sent, 0);
  EXPECT_EQ(done.strobe_late, 0);
}

TEST_F(RadioTest, Strobe_AtTimeIsTheMainFramesStart) {
  configure();
  platform.now_ = 1000;
  codec::Tx tx = make_strobe_tx(2, ::bridle::tx_flags::AT_TIME);
  tx.t_main_start_us = 500000;
  radio.tx(1, tx);
  radio.on_tx_frame_done(0, 0);
  radio.on_tx_frame_done(0, 0);
  EXPECT_EQ(chip.transmissions_.back().request.start_us, 500000U);
}

TEST_F(RadioTest, Strobe_CcaBusyOnTheFirstFrameSendsNothingAndCancelsTheTrain) {
  configure();
  radio.tx(8, make_strobe_tx(4, ::bridle::tx_flags::CCA | ::bridle::tx_flags::THEN_RX));
  EXPECT_TRUE(chip.transmissions_[0].request.cca);
  radio.on_tx_busy(-40);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::ERROR)});
  EXPECT_EQ(fields<codec::Error>(events[0]).code, static_cast<uint8_t>(ErrorCode::CHANNEL_BUSY));
  EXPECT_EQ(radio.state(), RadioState::RX);
  EXPECT_EQ(chip.transmissions_.size(), 1U);
  radio.on_tx_frame_done(1, 2);  // a stray event of the cancelled train changes nothing
  EXPECT_EQ(chip.transmissions_.size(), 1U);
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, Strobe_FaultCancelsTheTrain) {
  configure();
  radio.tx(8, make_strobe_tx(4));
  radio.on_radio_fault(3);
  drain();
  radio.on_tx_frame_done(1, 2);
  EXPECT_EQ(chip.transmissions_.size(), 1U);
  EXPECT_EQ(radio.state(), RadioState::IDLE);
}

TEST_F(RadioTest, Strobe_ProfileChangeCancelsTheTrain) {
  configure();
  radio.tx(8, make_strobe_tx(4));
  radio.set_profile(::bridle::PhyProfile::IEEE802154_OQPSK_250K);
  EXPECT_EQ(radio.state(), RadioState::UNCONFIGURED);
  radio.on_tx_frame_done(1, 2);  // ignored: the radio is not transmitting
  EXPECT_EQ(chip.transmissions_.size(), 1U);
}

// === Clear-channel check (spec §5) ===

TEST_F(RadioTest, ChannelBusy_WithThenRxListensOnTheTxFrequency) {
  configure();
  codec::Tx tx = make_tx(::bridle::tx_flags::CCA | ::bridle::tx_flags::THEN_RX);
  tx.freq_hz = CH26;
  radio.tx(4, tx);
  radio.on_tx_busy(-55);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::ERROR)});  // no tx_done
  const auto error = fields<codec::Error>(events[0]);
  EXPECT_EQ(error.cmd_seq, 4);
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::CHANNEL_BUSY));
  EXPECT_EQ(static_cast<int16_t>(error.detail), -55);
  EXPECT_EQ(radio.state(), RadioState::RX);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_EQ(stats.tx_err, 1U);
  EXPECT_EQ(stats.tx_ok, 0U);
}

TEST_F(RadioTest, ChannelBusy_WithoutThenRxLeavesTheRadioIdle) {
  configure();
  radio.tx(4, make_tx(::bridle::tx_flags::CCA));
  radio.on_tx_busy(-55);
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_FALSE(chip.receiving_);
}

TEST_F(RadioTest, ChannelBusy_ReportsALevelAboveZeroToo) {
  configure();
  radio.tx(4, make_tx(::bridle::tx_flags::CCA));
  radio.on_tx_busy(5);
  EXPECT_EQ(static_cast<int16_t>(fields<codec::Error>(drain().at(0)).detail), 5);
}

TEST_F(RadioTest, TxEventsOutsideATransmissionAreIgnored) {
  start_rx();
  radio.on_tx_busy(-55);
  radio.on_tx_frame_done(1, 2);
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.tx_err, 0U);
  EXPECT_EQ(stats.tx_ok, 0U);
}

// === Faults and params ===

TEST_F(RadioTest, Fault_DuringTxAnswersTheTxAndIdlesTheRadio) {
  configure();
  radio.tx(6, make_tx(::bridle::tx_flags::THEN_RX));
  radio.on_radio_fault(0x1234);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::ERROR)});
  const auto error = fields<codec::Error>(events[0]);
  EXPECT_EQ(error.cmd_seq, 6);
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::RADIO_FAULT));
  EXPECT_EQ(error.detail, 0x1234);
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_FALSE(chip.receiving_);
  EXPECT_EQ(stats.tx_err, 1U);
}

TEST_F(RadioTest, Fault_WhileReceivingStopsTheReceiver) {
  start_rx();
  rx_start();
  radio.on_radio_fault(7);
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_EQ(stats.tx_err, 0U);
  EXPECT_EQ(types(drain()), std::vector<uint8_t>{T(MsgType::ERROR)});
  platform.advance(20000);
  EXPECT_TRUE(drain().empty());  // the end timer died with the frame
}

TEST_F(RadioTest, SetProfile_StopsTheRadioAndForgetsTheSfd) {
  start_rx();
  rx_start();
  radio.set_profile(::bridle::PhyProfile::IEEE802154_OQPSK_250K);
  EXPECT_EQ(radio.state(), RadioState::UNCONFIGURED);
  EXPECT_FALSE(chip.receiving_);
  platform.advance(20000);
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, SetTestFcsXor_ReachesTheChip) {
  radio.set_test_fcs_xor(0xBEEF);
  EXPECT_EQ(chip.test_fcs_xor_, 0xBEEF);
}

TEST_F(RadioTest, SetSfd_ReachesTheChip) {
  configure();
  radio.set_sfd(0xA7);
  EXPECT_EQ(chip.sfd_, 0xA7);
  EXPECT_EQ(radio.config().sfd, 0xA7);
}

TEST_F(RadioTest, SetTxPower_ReturnsWhatTheChipApplied) {
  chip.applied_power_dbm_ = -4;
  EXPECT_EQ(radio.set_tx_power(-3), -4);
  EXPECT_EQ(chip.requested_power_dbm_, -3);
  EXPECT_EQ(radio.config().tx_power_dbm, -4);
}

TEST_F(RadioTest, Reset_StopsTheRadioAndItsEndTimer) {
  mask = ALL_EVENTS;
  start_rx();
  rx_start();
  drain();
  radio.reset();
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  EXPECT_FALSE(chip.receiving_);
  platform.advance(20000);
  EXPECT_TRUE(drain().empty());
}

TEST_F(RadioTest, ChannelBusy_IsLoggedAsAWarningWhenLogIsEnabled) {
  mask = ::bridle::event_mask::LOG;
  configure();
  radio.tx(4, make_tx(::bridle::tx_flags::CCA));
  radio.on_tx_busy(-55);
  EXPECT_EQ(types(drain()), (std::vector<uint8_t>{T(MsgType::ERROR), T(MsgType::LOG)}));
}

// === Scan (spec §3.1; the schedule itself: scan_test.cpp) ===

TEST_F(RadioTest, Scan_HopsRetuneTheChipThroughTheList) {
  start_scan();
  platform.advance(1000);
  platform.advance(1000);
  platform.advance(1000);
  EXPECT_EQ(chip.receive_freqs_, (std::vector<uint32_t>{SCAN_F1, SCAN_F2, SCAN_F0}));
}

TEST_F(RadioTest, Scan_ADwellThatExpiresDuringAFrameDoesNotCutItOff) {
  start_scan(0);
  platform.advance(900);
  rx_start(100);  // a long frame, arriving across the dwell expiry at 1000
  platform.advance(400);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  radio.on_frame_end(rx_frame());
  platform.advance(0);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F1});  // the hop that waited goes on
}

TEST_F(RadioTest, Scan_AFrameEndHoldsTheFrequencyAndEachFrameRestartsTheHold) {
  start_scan(2500);
  platform.advance(500);
  rx_start();
  radio.on_frame_end(rx_frame());  // hold until 3000
  platform.advance(1500);
  rx_start();
  radio.on_frame_end(rx_frame());  // hold until 4500
  platform.advance_to(4499);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::SCAN);
  platform.advance_to(4500);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F1});
}

TEST_F(RadioTest, Scan_APortAbortStartsAHoldToo) {
  start_scan(2500);
  platform.advance(500);
  rx_start();
  radio.on_rx_abort(platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR));
  platform.advance_to(2999);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0});  // the receiver restarted, no hop yet
  platform.advance_to(3000);
  EXPECT_EQ(chip.receive_freqs_, (std::vector<uint32_t>{SCAN_F0, SCAN_F1}));
}

TEST_F(RadioTest, Scan_AFrameThatNeverEndsStartsAHoldWhenTheEndTimeoutAbortsIt) {
  start_scan(2500);
  rx_start(16);
  const uint32_t deadline = ieee802154::rx_end_deadline_us(platform.now_us(), 16);
  platform.advance_to(deadline);  // the timeout aborts the frame and the hold starts
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0});
  platform.advance_to(deadline + 2499);  // past the dwell deadline, still held
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0});
  platform.advance_to(deadline + 2500);
  EXPECT_EQ(chip.receive_freqs_, (std::vector<uint32_t>{SCAN_F0, SCAN_F1}));
}

TEST_F(RadioTest, Scan_AnAbortForTxStartsNoHoldBecauseTheScanEnds) {
  mask = ALL_EVENTS;
  start_scan(2500);
  rx_start();
  radio.tx(1, make_tx(::bridle::tx_flags::THEN_RX));
  radio.on_tx_frame_done(100, 800);
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());  // no hop, no hold: the scan is over
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Scan_TuneEndsTheScan) {
  start_scan();
  radio.rx_on(CH26, false);
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Scan_TuneDuringAFrameEndsTheScanAndAppliesAfterTheFrame) {
  start_scan();
  rx_start();
  radio.rx_on(CH26, false);
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());  // and no hold or hop follows
}

TEST_F(RadioTest, Scan_RxOnKeepsTheScansFrequencyAndEndsTheScan) {
  start_scan();
  platform.advance(1000);  // now on F1
  chip.receive_freqs_.clear();
  radio.rx_on(SCAN_F1, false);
  EXPECT_TRUE(chip.receive_freqs_.empty());  // already there: no retune
  EXPECT_EQ(chip.freq_hz_, SCAN_F1);
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(RadioTest, Scan_IdleEndsTheScan) {
  start_scan();
  radio.idle();
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_FALSE(platform.armed_);
}

TEST_F(RadioTest, Scan_TxEndsTheScanAndReceivesOnTheTxFrequencyAfterwards) {
  start_scan();
  platform.advance(1000);  // scanning F1
  codec::Tx tx = make_tx(::bridle::tx_flags::THEN_RX);
  tx.freq_hz = CH26;
  radio.tx(1, tx);
  radio.on_tx_frame_done(100, 800);
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::RX);
  EXPECT_EQ(chip.transmissions_.at(0).request.freq_hz, CH26);
}

TEST_F(RadioTest, Scan_ACcaTxMeasuresItsOwnFrequencyNotTheScans) {
  start_scan();
  platform.advance(1000);  // the chip is on F1 = channel 20
  codec::Tx tx = make_tx(::bridle::tx_flags::CCA);
  tx.freq_hz = CH26;
  tx.cca_threshold_dbm = -70;
  radio.tx(1, tx);
  const auto &request = chip.transmissions_.at(0).request;
  EXPECT_TRUE(request.cca);
  EXPECT_EQ(request.freq_hz, CH26);
}

TEST_F(RadioTest, Scan_ABusyChannelAfterAScanLeavesNoScanBehind) {
  start_scan();
  codec::Tx tx = make_tx(::bridle::tx_flags::CCA | ::bridle::tx_flags::THEN_RX);
  radio.tx(1, tx);
  radio.on_tx_busy(-40);
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
}

TEST_F(RadioTest, Scan_ANewScanReplacesARunningOne) {
  start_scan();
  platform.advance(1000);
  radio.rx_scan(make_scan());
  EXPECT_EQ(chip.receive_freqs_.back(), SCAN_F0);  // starts over on its first frequency
  EXPECT_EQ(radio.state(), RadioState::SCAN);
}

TEST_F(RadioTest, Scan_StartedDuringAFrameBeginsWhenTheFrameEnds) {
  start_rx(CH26);
  rx_start();
  radio.rx_scan(make_scan());
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  EXPECT_TRUE(chip.receive_freqs_.empty());  // the frame is not cut off
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0});
  EXPECT_EQ(radio.state(), RadioState::SCAN);
  platform.advance_to(platform.now_ + 999);
  EXPECT_EQ(chip.receive_freqs_.size(), 1U);  // no hold: the frame was not the scan's
  platform.advance(1);
  EXPECT_EQ(chip.receive_freqs_.size(), 2U);
}

TEST_F(RadioTest, Scan_AnIdleWhileItWaitsForAFrameCancelsIt) {
  start_rx(CH26);
  rx_start();
  radio.rx_scan(make_scan());
  radio.idle();
  chip.receive_freqs_.clear();
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_EQ(radio.state(), RadioState::IDLE);
}

TEST_F(RadioTest, Scan_StartedDuringTxBeginsWhenTheTxEnds) {
  configure();
  radio.tx(1, make_tx());
  radio.rx_scan(make_scan());
  EXPECT_EQ(radio.state(), RadioState::TX);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(radio.state(), RadioState::SCAN);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F0});
}

TEST_F(RadioTest, Scan_AnRxOnAfterAScanDuringTxCancelsTheScan) {
  configure();
  radio.tx(1, make_tx());
  radio.rx_scan(make_scan());
  radio.rx_on(CH26, false);
  radio.on_tx_frame_done(100, 800);
  EXPECT_EQ(radio.state(), RadioState::RX);  // the scan is gone; the radio receives on the frequency rx_on named
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  platform.advance(10000);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26}) << "no scan hops";
}

TEST_F(RadioTest, Scan_ASetProfileEndsTheScan) {
  start_scan();
  radio.set_profile(::bridle::PhyProfile::IEEE802154_OQPSK_250K);
  platform.advance(10000);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  EXPECT_FALSE(platform.armed_);
}

// === Short frames (spec §4 rx_min_psdu) ===

/// Receiving on channel 20 with every event enabled and `rx_min_psdu` @p min_psdu.
struct ShortFrameRig : Rig {
  void start_rx_with_min(uint8_t min_psdu) {
    mask = ALL_EVENTS;
    start_rx();
    radio.set_rx_min_psdu(min_psdu);
  }
};
class ShortFrameTest : public ::testing::Test, public ShortFrameRig {};

TEST_F(ShortFrameTest, AFrameBelowTheThresholdProducesNoEventAndIsCountedInRxShort) {
  start_rx_with_min(6);
  rx_start(5);
  EXPECT_EQ(radio.state(), RadioState::RECEIVING) << "it is still a frame in flight";
  radio.on_frame_end(rx_frame());
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(radio.state(), RadioState::RX);
  EXPECT_EQ(stats.rx_short, 1U);
  EXPECT_EQ(stats.rx_ok, 0U);
  EXPECT_EQ(stats.rx_fcs_bad, 0U);
  EXPECT_EQ(stats.rx_abort, 0U);
}

TEST_F(ShortFrameTest, AFrameAtTheThresholdIsReported) {
  start_rx_with_min(6);
  rx_start(6);
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(types(drain()), (std::vector<uint8_t>{T(MsgType::RX_START), T(MsgType::RX_FRAME)}));
  EXPECT_EQ(stats.rx_short, 0U);
  EXPECT_EQ(stats.rx_ok, 1U);
}

TEST_F(ShortFrameTest, AShortFrameWithABadFcsIsDroppedEvenWithRxFcsBadEnabled) {
  start_rx_with_min(6);
  rx_start(5);
  radio.on_frame_end(rx_frame(false));
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_short, 1U);
  EXPECT_EQ(stats.rx_fcs_bad, 0U);
}

TEST_F(ShortFrameTest, ThresholdZeroReportsEveryFrame) {
  start_rx_with_min(0);
  rx_start(1);
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(types(drain()), (std::vector<uint8_t>{T(MsgType::RX_START), T(MsgType::RX_FRAME)}));
  EXPECT_EQ(stats.rx_short, 0U);
}

TEST_F(ShortFrameTest, AShortFrameWritesNoLogLine) {
  mask = ALL_EVENTS | ::bridle::event_mask::LOG;
  start_rx();
  radio.set_rx_min_psdu(6);
  rx_start(5);
  radio.on_frame_end(rx_frame());
  EXPECT_TRUE(drain().empty());
}

TEST_F(ShortFrameTest, TheDroppedStateDoesNotLeakIntoTheNextFrame) {
  start_rx_with_min(6);
  rx_start(5);
  radio.on_frame_end(rx_frame());
  rx_start(16);
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(types(drain()), (std::vector<uint8_t>{T(MsgType::RX_START), T(MsgType::RX_FRAME)}));
  EXPECT_EQ(stats.rx_short, 1U);
}

TEST_F(ShortFrameTest, ARetuneWaitsForTheEndOfAShortFrame) {
  start_rx_with_min(6);
  rx_start(5);
  radio.rx_on(CH26, false);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH26});
  EXPECT_TRUE(drain().empty());
}

TEST_F(ShortFrameTest, AShortFrameThatNeverEndsTimesOutWithoutAnAbortEvent) {
  start_rx_with_min(6);
  rx_start(5);
  platform.advance_to(ieee802154::rx_end_deadline_us(platform.now_us(), 5));
  EXPECT_EQ(radio.state(), RadioState::RX);
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_abort, 0U);
  EXPECT_EQ(stats.rx_short, 1U);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{CH20}) << "the receiver restarts, as for any stuck frame";
  rx_start(16);  // and the flag is gone
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(types(drain()), (std::vector<uint8_t>{T(MsgType::RX_START), T(MsgType::RX_FRAME)}));
}

TEST_F(ShortFrameTest, APortAbortOfAShortFrameIsSilent) {
  start_rx_with_min(6);
  rx_start(5);
  radio.on_rx_abort(platform.now_us(), static_cast<uint8_t>(RxAbortReason::BAD_PHR));
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_abort, 0U);
}

TEST_F(ShortFrameTest, AForcedRetuneAndATxDuringAShortFrameAbortItSilently) {
  start_rx_with_min(6);
  rx_start(5);
  radio.rx_on(CH26, true);
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_abort, 0U);
  rx_start(5);
  radio.tx(1, make_tx(::bridle::tx_flags::THEN_RX));
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_abort, 0U);
  radio.on_tx_frame_done(100, 800);
  rx_start(16);  // the flag did not survive either abort
  radio.on_frame_end(rx_frame());
  EXPECT_EQ(types(drain()).back(), T(MsgType::RX_FRAME));
}

TEST_F(ShortFrameTest, AShortFrameEndsTheScanHoldLikeAnyFrame) {
  mask = ALL_EVENTS;
  configure();
  radio.set_rx_min_psdu(6);
  radio.rx_scan(make_scan(2500));
  chip.receive_freqs_.clear();
  platform.advance(500);
  rx_start(5);
  radio.on_frame_end(rx_frame());  // hold until 3000
  platform.advance(1500);
  rx_start(5);
  radio.on_frame_end(rx_frame());  // hold until 4500
  platform.advance_to(4499);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  platform.advance_to(4500);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{SCAN_F1});
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_short, 2U);
}

TEST_F(ShortFrameTest, AStrobeOfShortFramesKeepsTheScanOnItsFrequencyUntilTheTrainEnds) {
  mask = ALL_EVENTS;
  configure();
  radio.set_rx_min_psdu(6);
  radio.rx_scan(make_scan(2500));
  chip.receive_freqs_.clear();
  for (int i = 0; i < 100; i++) {  // a frame about every millisecond, longer than a dwell and a hold
    platform.advance(800);
    rx_start(5);
    platform.advance(200);
    radio.on_frame_end(rx_frame());
  }
  EXPECT_TRUE(chip.receive_freqs_.empty()) << "no hop while frames keep arriving";
  EXPECT_EQ(radio.state(), RadioState::SCAN);
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(stats.rx_short, 100U);
}

TEST_F(ShortFrameTest, ASetProfileBringsTheThresholdBackToZero) {
  start_rx_with_min(6);
  EXPECT_EQ(radio.config().rx_min_psdu, 6);
  radio.set_profile(::bridle::PhyProfile::IEEE802154_OQPSK_250K);
  EXPECT_EQ(radio.config().rx_min_psdu, 0);
}

// === gfsk_raw: preamble, sync timeout, the frame without a CRC ===

class GfskRadioTest : public ::testing::Test, public Rig {};

TEST_F(GfskRadioTest, TheRadioIsConfiguredByItsFourRequiredParamsNotByAnSfd) {
  radio.set_profile(::bridle::PhyProfile::GFSK_RAW);
  EXPECT_EQ(radio.state(), RadioState::UNCONFIGURED);
  radio.set_sfd(0x56);  // an 802.15.4 param: it does not make a gfsk_raw radio ready
  EXPECT_EQ(radio.state(), RadioState::UNCONFIGURED);
  configure_gfsk();
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  ASSERT_EQ(chip.gfsk_requests_.size(), 1U);
  EXPECT_EQ(chip.gfsk_requests_[0].bitrate_bps, IO868_BITRATE);
  EXPECT_EQ(chip.gfsk_requests_[0].sync_len, 3);
}

TEST_F(GfskRadioTest, TheAppliedBandwidthIsKeptAndAPortRefusalLeavesTheOldParams) {
  chip.gfsk_bandwidth_rounding_hz_ = 600;
  configure_gfsk();
  EXPECT_EQ(radio.config().gfsk.modem.rx_bw_hz, 117900U);
  GfskParams wanted = radio.config().gfsk;
  wanted.modem.bitrate_bps = 1000000;
  GfskParams applied;
  chip.refuse_gfsk_ = true;
  EXPECT_FALSE(radio.check_gfsk(wanted, applied));
  EXPECT_EQ(radio.config().gfsk.modem.bitrate_bps, IO868_BITRATE);
}

TEST_F(GfskRadioTest, APhyProfileBringsTheGfskParamsBackToTheirDefaults) {
  configure_gfsk(1234);
  radio.set_profile(::bridle::PhyProfile::GFSK_RAW);
  EXPECT_EQ(radio.state(), RadioState::UNCONFIGURED);
  EXPECT_EQ(radio.config().gfsk.sync_timeout_us, 0U);
  EXPECT_EQ(radio.config().gfsk.modem.preamble_detect_bits, hal::GfskConfig::DEFAULT_PREAMBLE_DETECT_BITS);
  EXPECT_EQ(radio.config().gfsk.set, 0);
}

TEST_F(GfskRadioTest, APreambleIsAFrameArrivingAndQueuesRxStartWithStagePreamble) {
  mask = ALL_EVENTS;
  start_gfsk_rx();
  platform.now_ = 1500;
  radio.on_preamble(1500);
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_START)});
  const auto start = fields<codec::FrameEvent>(events[0]);
  EXPECT_EQ(start.t_us, 1500U);
  EXPECT_EQ(start.freq_hz, F868_CH2);
  EXPECT_EQ(start.code, static_cast<uint8_t>(::bridle::RxStage::PREAMBLE));
}

TEST_F(GfskRadioTest, ThePreambleEventIsOnlyQueuedWhenRxStartIsEnabled) {
  mask = ::bridle::event_mask::RX_ABORT;
  start_gfsk_rx();
  radio.on_preamble(platform.now_us());
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  EXPECT_TRUE(drain().empty());
}

TEST_F(GfskRadioTest, TheSyncWordAfterAPreambleQueuesStageSyncAndKeepsTheFrame) {
  mask = ALL_EVENTS;
  start_gfsk_rx();
  radio.on_preamble(platform.now_us());
  platform.advance(600);
  sync_seen(0);
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  const auto events = drain();
  ASSERT_EQ(types(events), (std::vector<uint8_t>{T(MsgType::RX_START), T(MsgType::RX_START)}));
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).code, static_cast<uint8_t>(::bridle::RxStage::PREAMBLE));
  EXPECT_EQ(fields<codec::FrameEvent>(events[1]).code, static_cast<uint8_t>(::bridle::RxStage::SYNC));
  platform.advance(1000000);  // the sync timeout no longer applies; the end timeout aborts it
  const auto later = drain();
  ASSERT_EQ(types(later), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(fields<codec::FrameEvent>(later[0]).code, static_cast<uint8_t>(RxAbortReason::NO_END_AFTER_SYNC));
}

TEST_F(GfskRadioTest, ASyncWordWithoutAPreambleEventStartsTheFrameAsOnA802154Radio) {
  mask = ALL_EVENTS;
  start_gfsk_rx();
  sync_seen();
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_START)});
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).code, static_cast<uint8_t>(::bridle::RxStage::SYNC));
}

TEST_F(GfskRadioTest, APreambleWithoutASyncWordAbortsAfterTheSyncTimeoutAndListensAfresh) {
  mask = ALL_EVENTS;
  start_gfsk_rx(F868_CH1, 250000);
  platform.now_ = 4000;
  radio.on_preamble(4000);
  drain();
  platform.advance_to(4000 + 250000 - 1);
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  platform.advance_to(4000 + 250000);
  EXPECT_EQ(radio.state(), RadioState::RX);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  const auto abort = fields<codec::FrameEvent>(events[0]);
  EXPECT_EQ(abort.code, static_cast<uint8_t>(RxAbortReason::NO_SYNC_AFTER_PREAMBLE));
  EXPECT_EQ(abort.freq_hz, F868_CH1);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{F868_CH1});  // the chip may be stuck inside the preamble
  EXPECT_EQ(stats.rx_abort, 1U);
}

TEST_F(GfskRadioTest, ASyncTimeoutOfZeroWaitsTheLongestWait) {
  mask = ALL_EVENTS;
  start_gfsk_rx(F868_CH2, 0);
  radio.on_preamble(platform.now_us());
  drain();
  platform.advance(gfsk::SYNC_TIMEOUT_MAX_US - 1);
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);  // longer than a 4096-byte preamble (859 ms)
  platform.advance(1);
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(GfskRadioTest, ATuneDuringAPreambleWaitsForTheAbort) {
  start_gfsk_rx(F868_CH1, 250000);
  radio.on_preamble(platform.now_us());
  radio.rx_on(F868_CH3, false);
  EXPECT_TRUE(chip.receive_freqs_.empty());
  platform.advance(250000);
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{F868_CH3});
  EXPECT_EQ(radio.state(), RadioState::RX);
}

TEST_F(GfskRadioTest, AForcedRetuneDuringAPreambleAbortsItAndNoLaterTimeoutFires) {
  mask = ALL_EVENTS;
  start_gfsk_rx();
  radio.on_preamble(platform.now_us());
  drain();
  radio.rx_on(F868_CH3, true);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).code, static_cast<uint8_t>(RxAbortReason::FORCED_RETUNE));
  platform.advance(2000000);
  EXPECT_TRUE(drain().empty());
}

TEST_F(GfskRadioTest, AnIdleDuringAPreambleDropsItWithoutAnEvent) {
  mask = ALL_EVENTS;
  start_gfsk_rx();
  radio.on_preamble(platform.now_us());
  drain();
  radio.idle();
  platform.advance(2000000);
  EXPECT_TRUE(drain().empty());
  EXPECT_EQ(radio.state(), RadioState::IDLE);
}

TEST_F(GfskRadioTest, APreambleWhileReceivingOrNotListeningIsIgnored) {
  mask = ALL_EVENTS;
  configure_gfsk();
  radio.on_preamble(platform.now_us());  // idle
  EXPECT_EQ(radio.state(), RadioState::IDLE);
  radio.rx_on(F868_CH2, false);
  radio.on_preamble(platform.now_us());
  drain();
  radio.on_preamble(platform.now_us());  // a second one for the same frame
  EXPECT_TRUE(drain().empty());
}

TEST_F(GfskRadioTest, AFrameEndDeliversTheBytesWithFcsNotCheckedAndCountsItReceived) {
  start_gfsk_rx();
  radio.on_preamble(platform.now_us());
  sync_seen();
  radio.on_frame_end(gfsk_frame());
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_FRAME)});
  const auto rx = fields<codec::RxFrame>(events[0]);
  EXPECT_EQ(rx.fcs, static_cast<uint8_t>(::bridle::FcsState::NOT_CHECKED));
  EXPECT_EQ(rx.payload_len, IO868_RX_CAPTURE_BYTES);
  EXPECT_EQ(rx.rssi_dbm, -72);
  EXPECT_EQ(stats.rx_ok, 1U);
  EXPECT_EQ(stats.rx_fcs_bad, 0U);
  EXPECT_EQ(radio.state(), RadioState::RX);
  platform.advance(2000000);
  EXPECT_TRUE(drain().empty());  // neither timer survives the frame
}

TEST_F(GfskRadioTest, ATxDuringAPreambleAbortsItForTheTxAndNoSyncTimeoutFiresLater) {
  mask = ALL_EVENTS;
  start_gfsk_rx();
  radio.on_preamble(platform.now_us());
  drain();
  codec::Tx tx = make_tx();
  tx.freq_hz = F868_CH2;
  radio.tx(1, tx);
  const auto events = drain();
  ASSERT_EQ(types(events), std::vector<uint8_t>{T(MsgType::RX_ABORT)});
  EXPECT_EQ(fields<codec::FrameEvent>(events[0]).code, static_cast<uint8_t>(RxAbortReason::TX_STARTED));
  radio.on_tx_frame_done(100, 900);
  drain();
  platform.advance(2000000);
  EXPECT_TRUE(drain().empty());
}

TEST_F(GfskRadioTest, ATxWithoutAPreambleUsesTheStandardPreambleAndOneWithAPreambleKeepsIt) {
  configure_gfsk();
  codec::Tx tx = make_tx();
  tx.freq_hz = F868_CH2;
  radio.tx(1, tx);
  ASSERT_EQ(chip.transmissions_.size(), 1U);
  EXPECT_EQ(chip.transmissions_[0].request.preamble_bytes, ::bridle::profile_gfsk_raw::STANDARD_PREAMBLE_BYTES);
  radio.on_tx_frame_done(100, 900);
  tx.preamble_bytes = 1024;
  radio.tx(2, tx);
  ASSERT_EQ(chip.transmissions_.size(), 2U);
  EXPECT_EQ(chip.transmissions_[1].request.preamble_bytes, 1024);
}

TEST_F(GfskRadioTest, A802154TxKeepsItsPreambleBytesAtZero) {
  configure();
  radio.tx(1, make_tx());
  ASSERT_EQ(chip.transmissions_.size(), 1U);
  EXPECT_EQ(chip.transmissions_[0].request.preamble_bytes, 0);
}

TEST_F(GfskRadioTest, TheScanStaysOnTheFrequencyOfAPreambleUntilItsEnd) {
  configure_gfsk(250000);
  codec::RxScan scan;
  const uint32_t freqs[3] = {F868_CH1, F868_CH2, F868_CH3};
  std::vector<uint8_t> bytes;
  for (uint32_t f : freqs) {
    for (int i = 0; i < 4; i++)
      bytes.push_back(static_cast<uint8_t>(f >> (8 * i)));
  }
  scan.dwell_us = 2700;
  scan.hold_us = 0;
  scan.num_freqs = 3;
  scan.freqs = bytes.data();
  radio.rx_scan(scan);
  ASSERT_EQ(chip.receive_freqs_, std::vector<uint32_t>{F868_CH1});
  radio.on_preamble(platform.now_us());
  platform.advance(100000);  // dwells pass; a preamble is arriving, so the scan does not hop
  EXPECT_EQ(chip.receive_freqs_, std::vector<uint32_t>{F868_CH1});
  EXPECT_EQ(radio.state(), RadioState::RECEIVING);
  platform.advance(150000);  // the sync timeout aborts it and the scan resumes
  EXPECT_EQ(radio.state(), RadioState::SCAN);
  platform.advance(10000);
  EXPECT_GT(chip.receive_freqs_.size(), 1U);
}

}  // namespace
