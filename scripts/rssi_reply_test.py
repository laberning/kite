#!/usr/bin/env python3
"""Self-test of scripts/rssi_reply.py against a scripted co-processor that answers like the measuring build: every
`get_rssi` is answered with an `rssi` and the probe's log line, or with `radio_busy` while a transmission is on.
Run via `make script-test`."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import time
import sys
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))


def _load(name: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / "scripts" / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


rssi_reply = _load("rssi_reply")
bench868_test = _load("bench868_test")
bridle = rssi_reply.bridle
conformance = rssi_reply.conformance

TX_AIRTIME_S = 0.0003  # how long the scripted transmission keeps the radio busy, on the link's clock


class ProbeCoprocessor(bench868_test.ScriptedCoprocessor):
    """The scripted dual-band board, answering `get_rssi` as the measuring build does."""

    def __init__(self, pass_us: int = 120, prev_us: int = 420, level_dbm: int = -97):
        super().__init__()
        self.pass_us, self.prev_us, self.level_dbm = pass_us, prev_us, level_dbm
        self.writes: list[list[str]] = []  # the command names of each write, to see which went out together
        self.tx_until = -1.0
        self.tx_end_us = 0

    def now(self) -> float:
        self.clock += 0.00001  # time passes whenever it is asked, so a spin loop ends
        return self.clock

    def write(self, data: bytes) -> None:
        before = len(self.commands)
        super().write(data)
        self.writes.append([name for name, _ in self.commands[before:]])

    def _answer(self, name: str, seq: int, f: dict) -> None:
        if name == "tx":
            self.tx_until = self.clock + TX_AIRTIME_S
            self.tx_end_us = int(self.tx_until * 1e6)
            self._emit("tx_done", {"cmd_seq": seq, "radio": f["radio"], "t_main_start_us": self.tx_end_us - 1000,
                                   "t_main_end_us": self.tx_end_us, "strobe_sent": 0, "strobe_late": 0})
        elif name == "get_rssi" and self.clock < self.tx_until:
            self._emit("error", {"cmd_seq": seq, "code": "radio_busy", "detail": 0})
        elif name == "get_rssi":
            self._emit("rssi", {"cmd_seq": seq, "radio": f["radio"], "rssi_dbm": self.level_dbm})
            text = f"rssi t={int(self.clock * 1e6) + 30} pass={self.pass_us} prev={self.prev_us}"  # answered 30 µs on
            self._emit("log", {"level": "warn", "text": text})
        else:
            super()._answer(name, seq, f)


class Measure(unittest.TestCase):
    def _run(self, *argv, link=None):
        link = link or ProbeCoprocessor()
        peer = conformance.Peer(link)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
            radio = rssi_reply.set_up(peer, argv[argv.index("--radio") + 1], ready)
            kind = argv[argv.index("--radio") + 1]
            rounds = int(argv[argv.index("--rounds") + 1])
            cases = [rssi_reply.retune_case(peer, kind, radio, rounds),
                     rssi_reply.send_case(peer, kind, radio, rounds),
                     rssi_reply.long_case(peer, kind, radio, rounds),
                     rssi_reply.scan_case(peer, kind, radio, rounds)]
            worst = rssi_reply.report(cases)
        return link, cases, worst, out.getvalue()

    def test_a_retune_and_its_reading_go_out_in_one_write(self):
        link, cases, _, _ = self._run("--radio", "868", "--rounds", "2")
        self.assertIn(["rx_on", "get_rssi"], link.writes)
        self.assertEqual(len(cases[0].readings), 2)

    def test_every_case_collects_its_readings_and_the_report_names_the_maximum(self):
        _, cases, worst, text = self._run("--radio", "802154", "--rounds", "3")
        self.assertEqual([len(c.readings) for c in cases[:1] + cases[2:]], [3, 3, 3])
        self.assertEqual(worst, 420)
        self.assertIn("measured maximum of prev over every reading: 420 µs", text)
        self.assertIn("retune: 3 readings", text)

    def test_the_send_case_homes_in_on_the_end_of_the_transmission_whatever_the_latency(self):
        _, cases, _, text = self._run("--radio", "868", "--rounds", "60")
        send = cases[1]
        near = [r for r in send.readings if r.after_tx_us is not None and r.after_tx_us < 1000]
        self.assertGreaterEqual(send.busy, 1, "the loop found the end from the early side")
        self.assertGreaterEqual(len(near), 20, "and most commands landed within 1 ms behind it")
        self.assertIn(f"asked within 1 ms after the end of the transmission: {len(near)}", text)
        self.assertEqual(len(send.readings), 60, "every round asks again after `radio_busy` until the port answers a reading")
        self.assertEqual(send.other, 0)
        self.assertEqual(send.busy, sum(r.busy_before for r in send.readings), "each busy answer belongs to a reading")
        self.assertTrue(any(r.busy_before > 0 for r in send.readings))
        self.assertIn("time after the end of the transmission of the readings that followed a `radio_busy`", text)

    def test_a_round_that_is_busy_for_ever_gives_up_after_the_cap_and_is_counted(self):
        class Always(ProbeCoprocessor):
            def _answer(self, name, seq, f):
                if name == "get_rssi":
                    self._emit("error", {"cmd_seq": seq, "code": "radio_busy", "detail": 0})
                else:
                    super()._answer(name, seq, f)

        link = Always()
        peer = conformance.Peer(link)
        with contextlib.redirect_stdout(io.StringIO()):
            ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
            radio = rssi_reply.set_up(peer, "868", ready)
            with mock.patch.object(rssi_reply, "SEND_BUSY_CAP", 5):
                case = rssi_reply.send_case(peer, "868", radio, 2)
        self.assertEqual((len(case.readings), case.gave_up, case.busy), (0, 2, 10))

    def test_after_busy_the_next_ask_goes_out_at_once_not_after_the_wait_for_a_log_line(self):
        class BusyThrice(ProbeCoprocessor):
            asks: list = []

            def _answer(self, name, seq, f):
                if name == "get_rssi":
                    self.asks.append(self.clock)
                    if len(self.asks) <= 3:
                        self._emit("error", {"cmd_seq": seq, "code": "radio_busy", "detail": 0})
                        return
                super()._answer(name, seq, f)

        link = BusyThrice()
        link.asks = []
        peer = conformance.Peer(link)
        with contextlib.redirect_stdout(io.StringIO()):
            ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
            radio = rssi_reply.set_up(peer, "868", ready)
            link.clock += 1.0  # a board clock past its start, as in the send case's rounds
            tx_seq = peer.send("tx", rssi_reply.tx_fields("868", radio, rssi_reply.RADIOS["868"]["freqs"][0]))
            case = rssi_reply.Case("send")
            reading = rssi_reply.read_after_tx(peer, case, radio, tx_seq)
        self.assertIsInstance(reading, rssi_reply.Reading)
        self.assertEqual(reading.busy_before, case.busy)
        self.assertGreaterEqual(case.busy, 3)  # three scripted, and the scripted transmission's own while it is on
        gaps = [b - a for a, b in zip(link.asks, link.asks[1:])]
        self.assertLess(max(gaps), rssi_reply.LINE_WINDOW_S / 10, "a `radio_busy` ends its ask: no wait for a probe line")

    def test_the_send_loop_finds_the_end_from_a_wrong_latency_estimate_too(self):
        class Slow(ProbeCoprocessor):
            """The command takes 1 ms to reach the board, as USB can: the first guess is far too early."""

            def write(self, data):
                self.clock += 0.001
                super().write(data)

        _, cases, _, _ = self._run("--radio", "802154", "--rounds", "60", link=Slow())
        near = [r for r in cases[1].readings if r.after_tx_us is not None and r.after_tx_us < 1000]
        self.assertGreaterEqual(len(near), 20)

    def test_a_board_without_the_probe_gives_readings_without_a_line_which_are_not_counted(self):
        class NoProbe(ProbeCoprocessor):
            def _emit(self, msg, fields):
                if msg != "log":
                    super()._emit(msg, fields)

        _, cases, worst, _ = self._run("--radio", "868", "--rounds", "2", link=NoProbe())
        self.assertEqual(len(cases[0].readings), 0)
        self.assertEqual(cases[0].other, 2)
        self.assertEqual(worst, 0)

    def test_the_scan_case_starts_a_scan_at_the_shortest_dwell_over_both_frequencies(self):
        link, cases, _, _ = self._run("--radio", "868", "--rounds", "2")
        scans = [f for name, f in link.commands if name == "rx_scan"]
        self.assertEqual(len(scans), 2)
        self.assertEqual(scans[0]["dwell_us"], 200)
        self.assertEqual(scans[0]["freqs_hz"], list(rssi_reply.RADIOS["868"]["freqs"]))
        self.assertEqual(len(cases[3].readings), 2)

    def test_a_carrier_case_counts_a_reading_below_the_threshold_as_blind(self):
        class Fixed:
            threshold_dbm = -70
            started: list = []

            def start(self, freq):
                self.started.append(freq)

            def stop(self):
                pass

            def check(self, case, reading, asked):
                pass

        for level, blind in ((-40, 0), (-97, 3)):  # at and below the threshold of -70
            carrier = Fixed()
            carrier.started = []
            link = ProbeCoprocessor(level_dbm=level)
            peer = conformance.Peer(link)
            with contextlib.redirect_stdout(io.StringIO()):
                ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
                radio = rssi_reply.set_up(peer, "802154", ready)
                retune = rssi_reply.retune_carrier_case(peer, "802154", radio, 3, carrier)
                text = io.StringIO()
                with contextlib.redirect_stdout(text):
                    rssi_reply.report([retune])
            self.assertEqual(retune.blind, blind, level)
            self.assertEqual(len(carrier.started), 3)  # a carrier on the frequency before every retune
            self.assertIn(f"below the tx_cca threshold (-70 dBm): {blind}", text.getvalue())

    def test_a_reading_is_blind_against_the_settled_carrier_when_far_below_its_median(self):
        case = rssi_reply.Case("retune_carrier", -70)
        for level in (-80, -83, -86, -89):  # settled median -82, margin 6
            case.readings.append(rssi_reply.Reading(0, 0, 0, None, level))
        self.assertIsNone(case.blind_vs_settled, "no baseline yet")
        case.settled_dbm = -82
        self.assertEqual(case.blind_vs_settled, 1)  # only -89 is more than 6 dB below -82
        self.assertEqual(case.blind, 4, "the absolute count is kept: all four are below the -70 threshold")

    def test_the_settled_case_reads_the_carrier_with_no_retune_or_send(self):
        class Fixed:
            threshold_dbm = -70
            freqs: list = []

            def start(self, freq):
                self.freqs.append(freq)

            def stop(self):
                pass

            def check(self, case, reading, asked):
                pass

        carrier = Fixed()
        carrier.freqs = []
        link = ProbeCoprocessor(level_dbm=-60)
        peer = conformance.Peer(link)
        with contextlib.redirect_stdout(io.StringIO()):
            ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
            radio = rssi_reply.set_up(peer, "802154", ready)
            with mock.patch.object(rssi_reply, "LONG_LISTEN_S", 0.001):
                settled = rssi_reply.settled_carrier_case(peer, "802154", radio, 3, carrier)
        self.assertEqual(len(settled.readings), 3)
        self.assertEqual(carrier.freqs, [rssi_reply.RADIOS["802154"]["freqs"][0]] * 3)
        names = [name for name, _ in link.commands]
        self.assertNotIn("tx", names)
        self.assertEqual(names.count("rx_on"), 3, "one rx_on per round and no retune in between")

    def test_the_carrier_cases_ask_after_a_fixed_pause_whatever_the_flood_of_rx_events(self):
        """The radio listens on the carrier's frequency and reports each carrier frame as an `rx_frame` event, so the link
        is never quiet while the carrier is on: a drain would last until the carrier ends."""

        class Flood(ProbeCoprocessor):
            carrier_ends = 0.0
            asked_at: list = []

            def read(self, timeout_s):
                if self.clock < self.carrier_ends:  # a carrier frame every 1.34 ms, while the carrier lasts
                    self._emit("rx_frame", {"radio": 0, "t_sync_us": 1, "freq_hz": 2450000000, "rssi_dbm": -50, "lqi": 1,
                                      "fcs": "ok", "payload": "01ca"})
                    self.clock += 0.00134
                return super().read(timeout_s)

            def write(self, data):
                super().write(data)
                if self.writes[-1] and self.writes[-1][0] in ("get_rssi",):
                    self.asked_at.append(self.clock)

        class FloodCarrier:
            threshold_dbm = -70

            def __init__(self, link):
                self.link, self.starts = link, []

            def start(self, freq):
                self.starts.append(self.link.clock)
                self.link.carrier_ends = self.link.clock + rssi_reply.CARRIER_MS / 1000

            def stop(self):
                pass

            def check(self, case, reading, asked):
                pass

        for run in (rssi_reply.settled_carrier_case, rssi_reply.send_carrier_case):
            link = Flood()
            link.asked_at = []
            carrier = FloodCarrier(link)
            peer = conformance.Peer(link)
            with contextlib.redirect_stdout(io.StringIO()):
                ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
                radio = rssi_reply.set_up(peer, "802154", ready)
                with mock.patch.object(rssi_reply, "LONG_LISTEN_S", 0.001):
                    case = run(peer, "802154", radio, 3, carrier)
            self.assertEqual(len(case.readings), 3, run.__name__)
            self.assertEqual(len(carrier.starts), 3)
            for start, asked in zip(carrier.starts, link.asked_at):
                self.assertLess(asked - start, rssi_reply.CARRIER_MS / 1000 / 2,
                                f"{run.__name__}: the reading was asked for while the carrier was still on")

    def test_the_retune_delay_case_pairs_a_reading_with_the_retune_and_one_after_a_wait(self):
        class Fixed:
            threshold_dbm = -70

            def start(self, freq):
                pass

            def stop(self):
                pass

            def check(self, case, reading, asked):
                pass

        link = ProbeCoprocessor(level_dbm=-60)
        peer = conformance.Peer(link)
        with contextlib.redirect_stdout(io.StringIO()):
            ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
            radio = rssi_reply.set_up(peer, "802154", ready)
            case = rssi_reply.retune_delay_case(peer, "802154", radio, 6, Fixed())
            text = io.StringIO()
            with contextlib.redirect_stdout(text):
                rssi_reply.report([case])
        self.assertEqual(len(case.pairs), 6)
        self.assertEqual(sorted(w for w, _, _ in case.pairs), [0, 500, 1000, 2000, 5000, 20000])
        self.assertEqual(len(case.readings), 6, "the readings are the retune's own; B is reported in the pairs")
        self.assertIn("B - A median +0 dB", text.getvalue())
        self.assertIn(["rx_on", "get_rssi"], link.writes)

    def test_a_retune_delay_pair_without_the_carrier_throughout_is_left_out_of_its_row(self):
        class Gone:
            threshold_dbm = -70

            def start(self, freq):
                pass

            def stop(self):
                pass

            def check(self, case, reading, asked):
                reading.carrier_on = False  # the carrier ended before B was answered
                case.no_carrier += 1

        link = ProbeCoprocessor(level_dbm=-60)
        peer = conformance.Peer(link)
        with contextlib.redirect_stdout(io.StringIO()):
            ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
            radio = rssi_reply.set_up(peer, "802154", ready)
            case = rssi_reply.retune_delay_case(peer, "802154", radio, 1, Gone())
            text = io.StringIO()
            with contextlib.redirect_stdout(text):
                rssi_reply.report([case])
        self.assertIn("wait      0 µs: no pair with the carrier on the air for both readings", text.getvalue())
        self.assertNotIn("B - A median", text.getvalue())

    def test_the_pair_summary_sets_gap_pairs_apart_and_counts_the_low_ones(self):
        def pair(a_dbm, b_dbm):
            return rssi_reply.Reading(0, 0, 0, level_dbm=a_dbm), rssi_reply.Reading(0, 0, 0, level_dbm=b_dbm)

        pairs = [pair(-64, -64), pair(-66, -64), pair(-74, -64), pair(-63, -64), pair(-64, -80), pair(-65, -64)]
        summary = rssi_reply.pair_summary(pairs)
        self.assertEqual(summary["set_apart"], 1, "|A - B| of 16 dB is a reading in a gap of the carrier")
        self.assertEqual(summary["pairs"], 5)
        self.assertAlmostEqual(summary["mean_db"], (0 - 2 - 10 + 1 - 1) / 5)
        self.assertEqual(summary["median_db"], -1)
        self.assertEqual(summary["low"], 2, "2 and 10 dB low count; 1 dB low does not")
        self.assertEqual(rssi_reply.pair_summary([])["mean_db"], None)

    def test_the_retune_delay_report_gives_the_settle_figure_over_every_wait(self):
        case = rssi_reply.Case("retune_delay", -70)
        low = rssi_reply.Reading(0, 1, 1, level_dbm=-70)
        settled = rssi_reply.Reading(5, 1, 1, level_dbm=-64)
        case.readings.append(low)
        case.pairs.append((0, low, settled))
        text = io.StringIO()
        with contextlib.redirect_stdout(text):
            rssi_reply.report([case])
        self.assertIn("all waits, A - B over the 1 pairs within 10 dB: mean -6.00 dB, median -6.0 dB, "
                      "1 pairs 2 to 10 dB low; 0 pairs set apart", text.getvalue())

    def test_the_carrier_description_names_the_power_the_train_and_the_loss_to_pass(self):
        driver = RoomDriver()
        driver.tx_power_range, driver.path_loss_db, driver.power_overshoot_db = (-40, 8), 35, 3
        text = rssi_reply.Carrier(None, driver=driver).describe()
        self.assertIn("-20 dBm", text)  # -55 wanted at the board (threshold -75 plus 20) plus 35
        self.assertIn("-17 dBm", text)  # the step the radio gave: 3 dB over
        self.assertIn("--path-loss-db", text)

    def test_the_percentile_is_the_nearest_rank(self):
        self.assertEqual(rssi_reply.percentile(list(range(1, 101)), 0.99), 99)
        self.assertEqual(rssi_reply.percentile([5], 0.99), 5)

    def test_the_wrap_of_the_clock_does_not_make_a_negative_span(self):
        case = rssi_reply.Case("send")
        reading = rssi_reply.Reading(10, 1, 2, (10 - (2**32 - 5)) % rssi_reply.WRAP)
        case.readings.append(reading)
        self.assertEqual(reading.after_tx_us, 15)


class RoomDriver(conformance.RefRadioAirDriver):
    """The real reference-radio driver with its real room check (`_check_room`, which refuses a frame closer than the
    board can follow the last one), on a fake clock and without a board: time moves only through sleep_us(), and a
    shot is over, and gone from the driver's list, once its end has passed."""

    def __init__(self):
        super().__init__(None, path_loss_db=35)  # no Peer: nothing is sent to a board; the real state, as configure() leaves it
        self.t_us = 1_000_000.0
        self.sent = []

    def now_us(self):
        return self.t_us

    def sleep_us(self, us):
        self.t_us += max(us, 0)
        self._pending = [shot for shot in self._pending if shot.end_us > self.t_us]

    def _ensure_power(self, level_dbm):
        pass  # no board to set

    def _dispatch(self):
        pass  # the shot stays pending until its end has passed (sleep_us)

    def _schedule(self, shot):
        super()._schedule(shot)  # the room check is the real one
        self.sent.append(shot)


class SharedClock:
    """One fake clock for the DUT link, the reference link and the driver: it moves 10 µs at every look and by the wait
    of every sleep or empty read."""

    def __init__(self):
        self.t = 1000.0

    def now(self):
        self.t += 1e-5
        return self.t

    def sleep(self, seconds):
        self.t += seconds


class SharedProbe(ProbeCoprocessor):
    """The DUT on the shared clock."""

    def __init__(self, shared, **kwargs):
        self.shared = shared
        super().__init__(**kwargs)
        shared.t = 1000.0

    clock = property(lambda self: self.shared.t, lambda self, value: setattr(self.shared, "t", value))


class RefBoard(bench868_test.ScriptedCoprocessor):
    """The reference board as the driver sees it: its own `t_us` clock, a `tx` with `t_main_start_us` refused with
    `out_of_range 8` (field 8 of `tx`) unless it lies 1 ms to 1.1 s ahead of the board's clock, as the firmware does
    (spec §3.1), and the traffic it hears on channel 20 reported as `rx_frame` events, which sit in the link until somebody
    reads them (they carry the time they happened at, and are stamped by the host with the time they are read)."""

    T0_US = 5_000_000
    AMBIENT_EVERY_S = 0.05

    def __init__(self, shared):
        self.shared = shared
        super().__init__()
        self.refused = []
        self.done_at = []  # (the shared clock when a tx_done is due, its fields)
        self.last_ambient = shared.t
        self.ambient = False

    clock = property(lambda self: self.shared.t, lambda self, value: setattr(self.shared, "t", value))

    def t_us(self, at_s=None):
        return (int((self.clock if at_s is None else at_s) * 1e6) + self.T0_US) % 2**32

    def read(self, timeout_s):
        for due, done in [d for d in self.done_at if d[0] <= self.clock]:
            self.done_at.remove((due, done))
            self._emit("tx_done", done)
        while self.ambient and self.last_ambient + self.AMBIENT_EVERY_S <= self.clock:
            self.last_ambient += self.AMBIENT_EVERY_S  # heard back then, handed over when the host reads
            self._emit("rx_frame", {"radio": 0, "t_sync_us": self.t_us(self.last_ambient), "freq_hz": 2450000000,
                              "rssi_dbm": -80, "lqi": 1, "fcs": "ok", "payload": "01ca"})
        return super().read(timeout_s)

    COMMAND_LATENCY_S = 0.02  # what a command takes to reach the board over USB under WSL

    def write(self, data):
        self.clock += self.COMMAND_LATENCY_S
        super().write(data)

    def _answer(self, name, seq, f):
        if name == "tx":
            main = f.get("t_main_start_us")
            if main is not None:
                ahead = (main - self.t_us() + 2**31) % 2**32 - 2**31
                strobe = f.get("strobe")
                first_us = ahead - (strobe["main_gap_ns"] + (strobe["count"] - 1) * strobe["period_ns"]) / 1000 if strobe \
                    else ahead
                if not 1000 <= ahead <= 1_100_000 or first_us < 40:  # the firmware's at_time rules (spec §3.1, §5)
                    self.refused.append((ahead, self.clock))
                    self._emit("error", {"cmd_seq": seq, "code": "out_of_range", "detail": 8})
                    return
            end = main if main is not None else self.t_us() + 500
            done = {"cmd_seq": seq, "radio": f["radio"], "t_main_start_us": end - 500, "t_main_end_us": end,
                    "strobe_sent": 0, "strobe_late": 0}
            # the `tx_done` comes when the frame is over, not when the command arrives
            self.done_at.append((self.clock + ((end - self.t_us() + 2**31) % 2**32 - 2**31) / 1e6, done))
            self.ambient = True
        elif name == "get_stats":
            counters = dict.fromkeys(("rx_ok", "rx_fcs_bad", "rx_abort", "rx_overflow", "tx_ok", "tx_err", "link_err"), 0)
            self._emit("stats", {"cmd_seq": seq, **counters, "uptime_ms": (self.t_us() - self.T0_US + 7) // 1000})
        else:
            super()._answer(name, seq, f)


class CarrierOnReferenceBoard(unittest.TestCase):
    def _bench(self, pumped, lead_us=0):
        """A DUT link and a reference board on one clock, the real driver on the reference, and a carrier."""
        shared = SharedClock()
        dut, ref = SharedProbe(shared), RefBoard(shared)
        driver = conformance.RefRadioAirDriver(conformance.Peer(ref), clock=shared.now, sleep=shared.sleep,
                                               path_loss_db=35)
        driver.configure()
        link = conformance.PumpedLink(dut, driver) if pumped else dut
        peer = conformance.Peer(link)
        with contextlib.redirect_stdout(io.StringIO()):
            ready = rssi_reply.bench.benchkit.boot_ready(peer, True)
            radio = rssi_reply.set_up(peer, "802154", ready)
        if lead_us is None:  # the driver as the runner builds it, with nothing of this script's
            carrier = rssi_reply.Carrier.__new__(rssi_reply.Carrier)
            carrier.driver, carrier.hook, carrier.free_at_us = driver, None, 0.0
            carrier.threshold_dbm = conformance._vector("tx_cca")["cca_threshold_dbm"]
            carrier.level_dbm = carrier.threshold_dbm + rssi_reply.CARRIER_ABOVE_DB
        else:
            carrier = rssi_reply.Carrier(None, driver=driver)
        return peer, radio, carrier, ref

    def test_the_drivers_own_lead_puts_the_carrier_on_the_air_over_a_slow_link(self):
        """The driver as the runner builds it, with none of this script's lead or preset power: it takes its power
        steps before it computes the start, so the board gets the `tx` ahead of the train's first frame."""
        peer, radio, carrier, ref = self._bench(pumped=True, lead_us=None)
        end_us = carrier.driver.carrier(2_450_000_000, carrier.level_dbm, rssi_reply.CARRIER_MS * 1000)
        carrier.driver.sleep_us(end_us - carrier.driver.now_us())  # the train runs out and the board reports it
        self.assertEqual(ref.refused, [])
        self.assertTrue(ref.done_at or ref.ambient, "the board took the `tx`")

    def test_a_refused_tx_names_its_field(self):
        text = rssi_reply.explain("the reference radio refused a tx: out_of_range 8")
        self.assertIn("`t_main_start_us`", text)
        self.assertEqual(rssi_reply.explain("another limit"), "another limit")

    def test_the_carriers_lead_and_preset_power_keep_the_tx_ahead_of_its_first_frame(self):
        peer, radio, carrier, ref = self._bench(pumped=True)
        carrier.start(2_450_000_000)
        self.assertEqual(ref.refused, [])
        carrier.start(2_475_000_000)  # the next round, after the wait for the first carrier to end
        self.assertEqual(ref.refused, [])

    def test_a_reading_inside_the_carriers_window_is_on_and_one_outside_is_not(self):
        peer, radio, carrier, ref = self._bench(pumped=True)
        before = time.monotonic_ns  # the fake clock, not the real one, is the host's here
        asked_before = carrier.driver.clock()
        carrier.start(2_450_000_000)
        inside = carrier.driver.clock()
        self.assertTrue(carrier.on_air(inside, inside + 0.001))
        self.assertFalse(carrier.on_air(asked_before - 0.5, asked_before - 0.4), "asked long before it started")
        self.assertFalse(carrier.on_air(inside, inside + 5.0), "answered long after it ended")
        del before

    def test_a_reading_after_the_carrier_ended_is_counted_apart_and_not_judged(self):
        peer, radio, carrier, ref = self._bench(pumped=True)
        case = rssi_reply.Case("settled_carrier", -75)
        carrier.start(2_450_000_000)
        on = rssi_reply.Reading(0, 0, 0, None, -95)
        late = rssi_reply.Reading(0, 0, 0, None, -95)
        carrier.check(case, on, carrier.driver.clock())
        carrier.driver.sleep(1.0)  # a second on: the 120 ms train is over
        case.readings += [on, late]
        carrier.check(case, late, carrier.driver.clock())
        self.assertTrue(on.carrier_on)
        self.assertFalse(late.carrier_on)
        self.assertEqual((case.no_carrier, case.blind), (1, 1), "the late one is not a blind reading")
        text = io.StringIO()
        with contextlib.redirect_stdout(text):
            rssi_reply.report([case])
        self.assertIn("carrier not on the air for the whole reading: 1", text.getvalue())

    def test_a_cmd_carrier_is_on_from_its_start_until_it_is_stopped(self):
        carrier = rssi_reply.Carrier.__new__(rssi_reply.Carrier)
        carrier.hook, carrier.started_s = object(), 100.0
        self.assertTrue(carrier.on_air(100.5, 100.6))
        self.assertFalse(carrier.on_air(99.0, 99.1))

    def test_a_pumped_reference_link_keeps_the_clock_and_the_carrier_starts_after_the_pause(self):
        peer, radio, carrier, ref = self._bench(pumped=True)
        peer.pause(0.5)
        carrier.start(2_450_000_000)
        self.assertEqual(ref.refused, [])

    def test_a_carrier_per_round_never_asks_the_board_for_two_transmissions_at_once(self):
        carrier = rssi_reply.Carrier(None, driver=RoomDriver())
        for _ in range(5):  # the rounds of a case: a carrier, the command, the readings, a pause, the next carrier
            carrier.start(2_450_000_000)
            carrier.driver.sleep_us(50_000)
            carrier.stop()
        self.assertEqual(len(carrier.driver.sent), 5)

    def test_the_driver_places_a_second_carrier_after_the_first_one_ends(self):
        driver = RoomDriver()
        level = rssi_reply.Carrier(None, driver=RoomDriver()).level_dbm
        first_end = driver.carrier(2_450_000_000, level, rssi_reply.CARRIER_MS * 1000)
        driver.sleep_us(50_000)  # the first carrier is still on the air
        driver.carrier(2_475_000_000, level, rssi_reply.CARRIER_MS * 1000)  # no AirLimit: it waits for the first
        self.assertGreaterEqual(driver.sent[1].first_us, first_end + driver.SEQUENTIAL_SPACING_US)

    def test_the_next_carrier_starts_after_the_last_ended_and_the_spacing(self):
        carrier = rssi_reply.Carrier(None, driver=RoomDriver())
        carrier.start(2_450_000_000)
        first_end = carrier.free_at_us - carrier.driver.SEQUENTIAL_SPACING_US
        carrier.start(2_475_000_000)
        self.assertGreaterEqual(carrier.driver.sent[1].first_us, first_end + carrier.driver.SEQUENTIAL_SPACING_US)


class BootTimeout(unittest.TestCase):
    def _main(self, *extra):
        seen = {}

        def boot_ready(peer, reset, timeout_s):
            seen["boot_ready"], seen["driver"] = timeout_s, conformance.BOOT_TIMEOUT_S
            raise rssi_reply.bench.benchkit.BenchError("stop here")

        old = conformance.BOOT_TIMEOUT_S
        try:
            with mock.patch.object(rssi_reply.bench, "open_peer", lambda args: conformance.Peer(ProbeCoprocessor())), \
                    mock.patch.object(rssi_reply.bench.benchkit, "boot_ready", boot_ready), \
                    self.assertRaises(SystemExit):
                rssi_reply.main(["rssi_reply.py", "--port", "x", "--radio", "802154", *extra])
        finally:
            conformance.BOOT_TIMEOUT_S = old
        return seen

    def test_the_boot_timeout_defaults_to_the_benchkits_and_reaches_the_reference_driver(self):
        seen = self._main()
        self.assertEqual(seen, {"boot_ready": 20.0, "driver": 20.0})

    def test_a_given_boot_timeout_is_set_before_any_board_is_booted(self):
        seen = self._main("--boot-timeout-s", "7")
        self.assertEqual(seen, {"boot_ready": 7.0, "driver": 7.0})


class DryRun(unittest.TestCase):
    def test_the_plan_names_one_round_of_every_case_and_every_command_encodes(self):
        for radio in ("802154", "868"):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(rssi_reply.main(["rssi_reply.py", "--radio", radio, "--dry-run"]), 0)
            steps = [json.loads(line) for line in out.getvalue().splitlines()]
            self.assertEqual([s["msg"] for s in steps].count("get_rssi"), 4)
            for step in steps:
                bridle.encode_body(step["msg"], step["fields"])


if __name__ == "__main__":
    unittest.main()

