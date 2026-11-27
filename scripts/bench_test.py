#!/usr/bin/env python3
"""Self-test of scripts/bench.py: a run against the scripted co-processor of the spec tools. The trace format
and the boot are tested with the spec tools (benchkit). Run via `make script-test`."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location("bench", ROOT / "scripts" / "bench.py")
bench = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bench)


class AgainstAFakeCoprocessor(unittest.TestCase):
    """The run of bench.py against the Bridle package's in-process co-processor (bridle.testing.fake_world), on its
    fake clock."""

    def _run(self, *argv):
        from bridle.testing import fake_world

        world = fake_world.World()
        peer = bench.conformance.Peer(world.dut)
        out = io.StringIO()
        with mock.patch.object(bench, "open_peer", return_value=peer), contextlib.redirect_stdout(out):
            code = bench.main(["bench.py", *argv, "--port", "unused"])
        return code, out.getvalue(), world

    def test_listen_boots_configures_receives_and_writes_a_trace(self):
        with tempfile.TemporaryDirectory() as tmp:
            trace = Path(tmp) / "listen.trace"
            code, out, world = self._run("listen", "--seconds", "0.05", "--trace", str(trace))
            self.assertEqual(code, 0)
            self.assertIn("ready:", out)
            self.assertIn("listening on 2450000000 Hz with SFD 0x56", out)
            self.assertEqual((world.dut.sfd, world.dut.freq, world.dut.listening), (0x56, 2450000000, True))
            self.assertEqual(world.dut.event_mask, {"rx_start", "rx_fcs_bad"})
            lines = trace.read_text().splitlines()
            self.assertTrue(all(line.startswith("[bridle] ") for line in lines))
            self.assertGreaterEqual(len(lines), 8)  # soft_reset, ready, three set-up commands and their answers

    def test_a_long_listen_sends_get_stats_before_the_host_link_could_be_taken(self):
        from bridle.testing import fake_world

        world = fake_world.World()
        peer = bench.conformance.Peer(world.dut)
        bench.boot_ready(peer)
        peer.last_command_at -= bench.benchkit.KEEP_ALIVE_S + 1  # the last command is long ago
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            bench.print_events(peer, 0.05)
        self.assertEqual(world.dut.received[-1][0], "get_stats")
        self.assertNotIn(" stats ", out.getvalue(), "the answer to the keep-alive is not an event to show")

    def test_listen_prints_what_arrives(self):
        from bridle.testing import fake_world
        from bridle import air

        world = fake_world.World()
        peer = bench.conformance.Peer(world.dut)
        original = world.dut.handle

        def with_a_frame_after_rx_on(msg, seq, fields):
            original(msg, seq, fields)
            if msg == "rx_on":  # a frame from another board, 5 ms later
                start = world.now_us + 5_000
                world.schedule(start, lambda: world.dut.hear(2450000000, start, 0x56, on_air))
        on_air = air.with_fcs(bytes.fromhex(bench.EXAMPLE_PAYLOAD))
        world.dut.handle = with_a_frame_after_rx_on
        out = io.StringIO()
        with mock.patch.object(bench, "open_peer", return_value=peer), contextlib.redirect_stdout(out):
            bench.main(["bench.py", "listen", "--seconds", "0.3", "--port", "unused"])
        self.assertIn(" rx_frame ", out.getvalue())
        self.assertIn(on_air.hex(), out.getvalue())

    def test_send_transmits_the_payload_and_prints_the_tx_done(self):
        code, out, world = self._run("send", "--payload", "0102030405")
        self.assertEqual(code, 0)
        self.assertIn(" tx_done ", out)
        self.assertEqual([psdu for _, _, psdu, _ in world.dut.air_log], [bytes.fromhex("0102030405")])

    def test_send_behind_the_clear_channel_check_sends_the_threshold(self):
        sent = []
        from bridle.testing import fake_world

        world = fake_world.World()
        original = world.dut.handle

        def recording(msg, seq, f):
            if msg == "tx":
                sent.append(dict(f))
            original(msg, seq, f)
        world.dut.handle = recording
        with mock.patch.object(bench, "open_peer", return_value=bench.conformance.Peer(world.dut)):
            with contextlib.redirect_stdout(io.StringIO()):
                bench.main(["bench.py", "send", "--cca-threshold", "-75", "--port", "unused"])
        self.assertEqual(sent[0]["cca_threshold_dbm"], -75)

    def test_send_without_a_threshold_does_no_check(self):
        _, _, world = self._run("send", "--payload", "0102030405")
        self.assertEqual(len(world.dut.air_log), 1)

    def test_send_repeat_sends_n_times_without_booting_again_and_counts(self):
        code, out, world = self._run("send", "--payload", "0102030405", "--repeat", "3")
        self.assertEqual(code, 0)
        self.assertEqual(len(world.dut.air_log), 3)
        self.assertIn("3 tx_done, 0 channel_busy of 3", out)

    def test_send_repeat_counts_a_busy_channel_instead_of_stopping(self):
        from bridle.testing import fake_world

        world = fake_world.World()
        original = world.dut.handle

        def busy_first(msg, seq, f):
            if msg == "tx" and not busy_first.done:
                busy_first.done = True
                world.dut.emit("error", {"cmd_seq": seq, "code": "channel_busy", "detail": (-40) & 0xFFFF})
                return
            original(msg, seq, f)
        busy_first.done = False
        world.dut.handle = busy_first
        out = io.StringIO()
        with mock.patch.object(bench, "open_peer", return_value=bench.conformance.Peer(world.dut)):
            with contextlib.redirect_stdout(out):
                code = bench.main(["bench.py", "send", "--cca-threshold", "-75", "--repeat", "2", "--port", "unused"])
        self.assertEqual(code, 0)
        self.assertIn("1 tx_done, 1 channel_busy of 2", out.getvalue())

    def test_send_strobe_transmits_the_spec_strobe(self):
        _, out, world = self._run("send", "--strobe")
        self.assertEqual(len(world.dut.air_log), 511)  # 510 strobe frames and the main frame
        self.assertIn("'strobe_sent': 510", out)

    def test_a_ready_that_is_not_the_resets_stops_the_run_naming_the_cause(self):
        from bridle.testing import fake_world, stub_coproc

        class NeverResets(fake_world.FakeCoproc):
            def handle(self, msg, seq, f):
                if msg == "soft_reset":
                    self.emit("ready", stub_coproc.sim_ready("pin"))
                else:
                    super().handle(msg, seq, f)
        world = fake_world.World()
        world.dut = NeverResets(world, "device", epoch_us=0)
        with mock.patch.object(bench, "open_peer", return_value=bench.conformance.Peer(world.dut)):
            with self.assertRaises(SystemExit) as stopped, contextlib.redirect_stdout(io.StringIO()):
                bench.main(["bench.py", "listen", "--seconds", "0.05", "--port", "unused"])
        self.assertIn("reset_cause pin, not soft", str(stopped.exception))

    def test_a_refused_command_stops_the_run_with_the_reason(self):
        from bridle.testing import fake_world

        world = fake_world.World()
        original = world.dut.handle

        def refusing(msg, seq, f):
            if msg == "rx_on":
                world.dut.emit("error", {"cmd_seq": seq, "code": "out_of_range", "detail": 1})
            else:
                original(msg, seq, f)
        world.dut.handle = refusing
        with mock.patch.object(bench, "open_peer", return_value=bench.conformance.Peer(world.dut)):
            with self.assertRaises(SystemExit) as stopped, contextlib.redirect_stdout(io.StringIO()):
                bench.main(["bench.py", "listen", "--seconds", "0.05", "--port", "unused"])
        self.assertIn("out_of_range", str(stopped.exception))


class Scan(unittest.TestCase):
    """`listen --scan` against a co-processor that takes an `rx_scan` and hears a frame on channel 25."""

    def _run(self, *argv, refuse=False):
        from bridle.testing import fake_world
        from bridle import air

        class Scanning(fake_world.FakeCoproc):
            scans: list = []

            def handle(self, msg, seq, f):
                if msg != "rx_scan":
                    return super().handle(msg, seq, f)
                self.scans.append(f)
                if refuse:
                    self.emit("error", {"cmd_seq": seq, "code": "out_of_range", "detail": 0})
                    return
                on_air = air.with_fcs(bytes.fromhex(bench.EXAMPLE_PAYLOAD))  # heard on the third channel, 5 ms later
                self.world.schedule(self.world.now_us + 5_000, lambda: self.emit("rx_frame", {
                    "radio": 0, "t_sync_us": 1000, "freq_hz": 2475000000, "rssi_dbm": -60, "lqi": 0, "fcs": "ok",
                    "payload": on_air.hex()}))

        world = fake_world.World()
        world.dut = Scanning(world, "device", epoch_us=0)
        world.dut.scans = []
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            trace = Path(tmp) / "scan.trace"
            with mock.patch.object(bench, "open_peer", return_value=bench.conformance.Peer(world.dut)), \
                    contextlib.redirect_stdout(out):
                code = bench.main(["bench.py", "listen", "--scan", "--seconds", "0.3", "--trace", str(trace),
                                   *argv, "--port", "unused"])
            return code, out.getvalue(), world.dut, trace.read_text()

    def test_scan_sends_the_vectors_rx_scan_and_prints_each_event_with_its_channel(self):
        code, out, dut, trace = self._run()
        self.assertEqual(code, 0)
        vector = bench.conformance._vector("rx_scan_io2g4_idle")
        self.assertEqual(dut.scans, [vector])
        self.assertEqual((vector["dwell_us"], vector["hold_us"], vector["freqs_hz"]), (1500, 8000, [2425000000, 2450000000, 2475000000]))
        self.assertIn("scanning 2425000000, 2450000000, 2475000000 Hz with SFD 0x56, dwell 1500 us, hold 8000 us", out)
        self.assertRegex(out, r" rx_frame  .*'freq_hz': 2475000000.*\(channel 25\)")
        self.assertEqual(dut.event_mask, {"rx_start", "rx_fcs_bad"})

    def test_dwell_and_hold_can_be_given(self):
        _, out, dut, _ = self._run("--dwell-us", "1250", "--hold-us", "4000")
        self.assertEqual((dut.scans[0]["dwell_us"], dut.scans[0]["hold_us"]), (1250, 4000))
        self.assertIn("dwell 1250 us, hold 4000 us", out)

    def test_the_scan_trace_passes_the_session_linter(self):
        _, _, _, trace = self._run()
        self.assertIn("[bridle] > ", trace)
        from bridle import session
        self.assertEqual(session.check(session.from_log(trace)), [])

    def test_a_refused_scan_stops_the_run_with_the_reason(self):
        with self.assertRaises(SystemExit) as stopped:
            self._run(refuse=True)
        self.assertIn("rx_scan refused: out_of_range", str(stopped.exception))

    def test_dwell_and_hold_need_the_scan(self):
        for option in ("--dwell-us", "--hold-us"):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                bench.main(["bench.py", "listen", option, "1000", "--port", "unused"])

    def test_scan_and_a_single_frequency_exclude_each_other(self):
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()) as err:
            bench.main(["bench.py", "listen", "--scan", "--freq", "2450000000", "--port", "unused"])
        self.assertIn("--scan visits channels 15, 20 and 25", err.getvalue())

    def test_a_channel_is_named_for_a_channel_centre_only(self):
        self.assertEqual([bench.channel_of(f) for f in (2405000000, 2425000000, 2450000000, 2475000000, 2480000000)],
                         [11, 15, 20, 25, 26])
        self.assertIsNone(bench.channel_of(2452500000))
        self.assertIsNone(bench.channel_of(868250000))
        self.assertIsNone(bench.channel_of(2485000000))


if __name__ == "__main__":
    unittest.main()
