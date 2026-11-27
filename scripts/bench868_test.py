#!/usr/bin/env python3
"""Self-test of scripts/bench868.py: the airtime arithmetic, the planned commands, `--dry-run` and every
command against a scripted dual-band co-processor. Run via `make script-test`."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
_spec = importlib.util.spec_from_file_location("bench868", ROOT / "scripts" / "bench868.py")
bench868 = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bench868)
bridle = bench868.bridle
conformance = bench868.conformance


class ScriptedCoprocessor(conformance.Link):
    """A co-processor with the `ready_dual_band` descriptor that answers the commands a bench sends.
    Its clock is fake: `read()` advances it by the time asked for."""

    settle_s = 0.0

    def __init__(self, busy: bool = False, no_tx_done: bool = False, busy_above_dbm: int | None = None,
                 on_rx_on=None, on_retune=None):
        self.busy, self.no_tx_done, self.busy_above_dbm, self.on_rx_on = busy, no_tx_done, busy_above_dbm, on_rx_on
        self.on_retune = on_retune
        self.clock = 0.0
        self.pending: list[bytes] = []
        self.commands: list[tuple[str, dict]] = []
        self.ready = next(f for n, _, _, _, f in bridle.POSITIVE if n == "ready_dual_band")

    def now(self) -> float:
        return self.clock

    def _emit(self, msg: str, fields: dict) -> None:
        self.pending.append(bridle.frame(bridle.MSG_TYPE[msg], 0, bridle.encode_body(msg, fields))[1])

    def write(self, data: bytes) -> None:
        for chunk in data.split(b"\x00"):
            if not chunk:
                continue
            name, seq, fields = bridle.decode_message(bridle.cobs_decode(chunk))
            self.commands.append((name, fields))
            self._answer(name, seq, fields)

    def _answer(self, name: str, seq: int, f: dict) -> None:
        if name == "soft_reset":  # a reset by command boots with cause `soft`, which the bench tools require
            self._emit("ack", {"cmd_seq": seq})
            info = [i for i in self.ready["info"] if i["id"] != "reset_cause"]
            self._emit("ready", {**self.ready, "info": [*info, {"id": "reset_cause", "value": "soft"}]})
        elif name == "hello":
            self._emit("ready", {**self.ready, "cmd_seq": seq})
        elif name == "set_params":
            self._emit("params_ack", {"cmd_seq": seq, "radio": f["radio"], "applied": f["params"]})
        elif name == "tx" and "cca_threshold_dbm" in f and (
                self.busy or (self.busy_above_dbm is not None and f["cca_threshold_dbm"] < self.busy_above_dbm)):
            self._emit("error", {"cmd_seq": seq, "code": "channel_busy", "detail": 0})
        elif name == "tx" and not self.no_tx_done:
            length = len(bytes.fromhex(f["payload"])) + f.get("preamble_bytes", 0) + bench868.SYNC_BYTES
            start = 1_000_000 + len(self.commands) * 10
            self._emit("tx_done", {"cmd_seq": seq, "radio": f["radio"], "t_main_start_us": start,
                                   "t_main_end_us": start + round(length * 8 * 1e6 / 38400) + 40,
                                   "strobe_sent": 0, "strobe_late": 0})
        elif name == "get_stats":
            self._emit("stats", {"cmd_seq": seq, "tx_ok": len(self.commands)})
        elif name in ("rx_on", "rx_scan", "idle"):
            self._emit("ack", {"cmd_seq": seq})
            if name == "rx_on" and self.on_retune and f["freq_hz"] == bench868.GUARD_OTHER_FREQ_HZ:
                self.on_retune(self)
            elif name == "rx_on" and self.on_rx_on:
                self.on_rx_on(self)
        elif name == "get_rssi":
            self._emit("rssi", {"cmd_seq": seq, "radio": f["radio"], "rssi_dbm": -97})

    def read(self, timeout_s: float) -> bytes:
        self.clock += timeout_s if not self.pending else 0.0
        out, self.pending = b"".join(self.pending), []
        return out


class Airtime(unittest.TestCase):
    def test_a_frame_is_preamble_sync_and_payload_at_38400_bit_s(self):
        self.assertEqual(bench868.airtime_us(8, 16), round(27 * 8 * 1e6 / 38400))

    def test_the_longest_wake_up_with_its_sync_word_is_about_214_ms(self):
        self.assertAlmostEqual(bench868.airtime_us(1024, 0) / 1000, 213.96, delta=0.01)


def coded_frame(frame: bytes, bit_offset: int = 0, tail: int = 6) -> bytes:
    """What the radio reports for `frame`: its CRC appended, UART-coded (start 0, data LSB first, stop 1), shifted
    by `bit_offset` bits and followed by noise-free filler, in `rx_capture_bytes` = 48 bytes."""
    data = frame + bench868.io_crc(frame).to_bytes(2, "little")
    bits = [1] * bit_offset
    for byte in data:
        bits += [0] + [(byte >> i) & 1 for i in range(8)] + [1]
    bits += [1] * (48 * 8 - len(bits))
    return bytes(int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, 48 * 8, 8))


FRAME = bytes([0xCB, 0x00, 0xC0, 0xFF, 0xEE, 0x11, 0x22, 0x33, 0x28, 0x01, 0x02, 0x03])  # CTRL0 0xCB: 12 bytes


class Decoding(unittest.TestCase):
    def test_the_io_crc_is_the_homecontrol_one(self):
        self.assertEqual(bench868.io_crc(b"123456789"), 0x2189)  # CRC-16/KERMIT's check value

    def test_a_coded_frame_is_recovered_at_every_bit_alignment(self):
        for offset in range(10):
            self.assertEqual(bench868.decode_io_frame(coded_frame(FRAME, offset)), FRAME, offset)

    def test_noise_gives_no_frame(self):
        self.assertIsNone(bench868.decode_io_frame(bytes((0x5A + 37 * i) % 256 for i in range(48))))

    def test_a_corrupted_frame_is_not_recovered(self):
        raw = bytearray(coded_frame(FRAME))
        raw[8] ^= 0x10
        self.assertIsNone(bench868.decode_io_frame(bytes(raw)))

    def test_the_coded_length_of_a_frame_includes_its_crc_cells(self):
        self.assertEqual((bench868.coded_bytes(12), bench868.coded_bytes(17)), (18, 24))
        self.assertEqual(len(bench868.filler_payload(12)) // 2, 18)

    def test_a_list_of_numbers_is_parsed(self):
        self.assertEqual(bench868.int_list("1024,2048,4096"), [1024, 2048, 4096])


class Run(unittest.TestCase):
    def _run(self, *argv, link=None):
        link = link or ScriptedCoprocessor()
        peer = conformance.Peer(link)
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "airtime.json"
            with mock.patch.object(bench868.bench, "open_peer", return_value=peer), \
                    mock.patch.object(bench868.time, "sleep", lambda s: link.__setattr__("clock", link.clock + s)), \
                    mock.patch.object(bench868.time, "monotonic", link.now), \
                    contextlib.redirect_stdout(out):
                code = bench868.main(["bench868.py", *argv, "--port", "unused", "--airtime-log", str(log)])
            logged = json.loads(log.read_text()) if log.exists() else None
        return code, out.getvalue(), link, logged

    def test_info_finds_the_gfsk_radio(self):
        code, out, _, _ = self._run("info")
        self.assertEqual(code, 0)
        self.assertIn("gfsk_raw radio:", out)
        self.assertIn("'radio': 1", out)

    def test_a_board_without_a_gfsk_radio_is_refused(self):
        link = ScriptedCoprocessor()
        link.ready = {**link.ready, "info": [i for i in link.ready["info"]
                                              if not (i["id"] == "radio" and i["value"]["radio"] == 1)]}
        with self.assertRaises(SystemExit) as stopped:
            self._run("info", link=link)
        self.assertIn("no radio offers gfsk_raw", str(stopped.exception))

    def test_send_sets_up_the_radio_and_transmits_with_the_preamble(self):
        code, out, link, logged = self._run("send", "--preamble", "1024", "--payload", "0102", "--tx-power", "3")
        self.assertEqual(code, 0)
        names = [n for n, _ in link.commands]
        self.assertEqual(names, ["hello", "soft_reset", "set_params", "set_params", "tx"])  # hello takes a freed link
        params = {p["id"]: p["value"] for p in link.commands[2][1]["params"]}
        self.assertEqual((params["phy_profile"], params["tx_power_dbm"]), ("gfsk_raw", 3))
        self.assertNotIn("tx_preamble_bytes", params)
        self.assertEqual(link.commands[-1][1]["preamble_bytes"], 1024)
        self.assertIn(" tx_done ", out)
        self.assertEqual(logged["airtime_us_per_channel"], {"868950000": bench868.airtime_us(1024, 2)})

    def test_an_encoded_io_frame_decodes_back_and_is_what_send_transmits(self):
        frame = bytes.fromhex("0b00010203c0ffee03c80000")
        raw = bench868.encode_io_frame(frame)
        self.assertEqual(len(raw), bench868.coded_bytes(len(frame)))
        self.assertEqual(bench868.decode_io_frame(raw), frame)
        self.assertEqual(bench868.decode_io_frame(b"\xff" + raw), frame)  # any alignment
        _, _, link, _ = self._run("send", "--io-frame", frame.hex())
        self.assertEqual(link.commands[-1][1]["payload"], raw.hex())

    def test_the_receiver_overrides_reach_the_radio_params(self):
        _, _, link, _ = self._run("listen", "--seconds", "0.1", "--detect-bits", "8", "--sync-timeout-us", "20000")
        params = {p["id"]: p["value"] for p in link.commands[2][1]["params"]}
        self.assertEqual((params["preamble_detect_bits"], params["sync_timeout_us"]), (8, 20000))
        _, _, link, _ = self._run("listen", "--seconds", "0.1")
        params = {p["id"]: p["value"] for p in link.commands[2][1]["params"]}
        self.assertEqual((params["preamble_detect_bits"], params["sync_timeout_us"]), (16, 250000))

    def test_send_pauses_between_frames_but_not_before_the_first(self):
        clocks = {}
        for gap in ("0", "250"):
            code, _, link, _ = self._run("send", "--count", "3", "--gap-ms", gap)
            self.assertEqual(code, 0)
            clocks[gap] = link.clock
        self.assertAlmostEqual(clocks["250"] - clocks["0"], 0.5)  # two pauses for three frames

    def test_the_airtime_log_adds_up_over_runs(self):
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / "a.json"
            for _ in range(2):
                log = bench868.AirtimeLog(log_path)
                log.add("send", 868_950_000, 8, 16)
                log.write()
            total = json.loads(log_path.read_text())["airtime_us_per_channel"]["868950000"]
        self.assertEqual(total, 2 * bench868.airtime_us(8, 16))

    def test_listen_receives_and_prints_events(self):
        code, out, link, _ = self._run("listen", "--seconds", "0.05")
        self.assertEqual(code, 0)
        self.assertEqual([n for n, _ in link.commands][-1], "rx_on")
        self.assertIn("listening on 868950000 Hz", out)

    def test_txtime_measures_every_combination_and_prints_slope_and_frame_cost(self):
        code, out, link, logged = self._run("txtime", "--preamble", "1024,2048", "--len", "12,17", "--runs", "2")
        self.assertEqual(code, 0)
        self.assertEqual(len([c for c, _ in link.commands if c == "tx"]), 8)
        self.assertIn("preamble  1024 B, frame  12 B: measured mean", out)
        self.assertIn("preamble  2048 B, frame  17 B: measured mean", out)
        c = 40 + bench868.start_latency_us()  # the scripted chip is 40 µs slower than the airtime
        self.assertIn(f"c = (TxDone - SetTx complete) - model airtime: mean {c}.0 us, min {c}, max {c}", out)
        self.assertIn("spread 0 us; tx time gate (c in 0..1500 us, spread <= 215 us): PASS", out)
        self.assertIn("slope over preamble bytes (1024 to 2048, 12-byte frame): 208.", out)  # the 40 us offset cancels
        self.assertIn("frame of 17 B over 12 B at preamble 1024: +1", out)
        self.assertEqual(len(logged["transmissions"]), 8)

    def test_txtime_fails_its_gate_when_c_is_out_of_range(self):
        with mock.patch.object(bench868, "TXTIME_C_MAX_US", 100):
            _, out, _, _ = self._run("txtime", "--preamble", "8", "--len", "12", "--runs", "1")
        self.assertIn("tx time gate (c in 0..100 us, spread <= 215 us): FAIL", out)

    def test_the_start_latency_is_the_models(self):
        self.assertEqual(bench868.start_latency_us(), 646)

    def test_send_and_soak_refuse_a_list_of_preambles(self):
        with self.assertRaises(SystemExit) as stopped:
            self._run("send", "--preamble", "8,16")
        self.assertIn("takes one --preamble", str(stopped.exception))

    def test_listen_scan_starts_the_idle_scan_and_stats_counts_events(self):
        _, out, link, _ = self._run("listen", "--scan", "--seconds", "0.05", "--stats")
        self.assertEqual([n for n, _ in link.commands][-2:], ["rx_scan", "get_stats"])
        scan = link.commands[-2][1]
        self.assertEqual((scan["radio"], scan["freqs_hz"]), (1, [868_250_000, 868_950_000, 869_850_000]))
        self.assertNotIn("rx_on", [n for n, _ in link.commands])
        self.assertIn("events: {'ack': 1}", out)  # the ack of the scan is the one message that arrives
        self.assertIn("stats:", out)

    def test_listen_decode_prints_the_recovered_frame(self):
        def hears_a_frame(link):
            link._emit("rx_frame", {"radio": 1, "t_sync_us": 1000, "freq_hz": 868_950_000, "rssi_dbm": -60, "lqi": 0,
                              "fcs": "not_checked", "payload": coded_frame(FRAME, 3).hex()})
        _, out, _, _ = self._run("listen", "--seconds", "0.05", "--decode", link=ScriptedCoprocessor(on_rx_on=hears_a_frame))
        self.assertIn(f"io frame: {FRAME.hex()}", out)

    def test_cca_prints_the_own_rssi_and_reports_a_clear_channel(self):
        _, out, link, _ = self._run("cca", "--threshold", "-85")
        self.assertIn("own RSSI after 100 ms on 868950000 Hz: -97 dBm", out)
        self.assertIn("threshold -85 dBm: clear, transmitted", out)
        self.assertEqual(link.commands[-1][1]["cca_threshold_dbm"], -85)

    def test_cca_repeats_each_threshold_and_tallies_the_outcomes(self):
        _, out, link, _ = self._run("cca", "--count", "5", "--gap-ms", "1", link=ScriptedCoprocessor(busy=True))
        self.assertEqual([n for n, _ in link.commands].count("tx"), 5)
        self.assertIn("threshold -90 dBm: clear 0, busy 5 of 5; levels 0..0 dBm, mean 0.0", out)

    def test_cca_reports_a_busy_channel(self):
        _, out, _, _ = self._run("cca", link=ScriptedCoprocessor(busy=True))
        self.assertIn("threshold -90 dBm: busy, not transmitted", out)

    def test_cca_sweep_finds_where_busy_turns_clear(self):
        _, out, link, _ = self._run("cca", "--sweep", link=ScriptedCoprocessor(busy_above_dbm=-80))
        lines = [line for line in out.splitlines() if line.startswith("threshold")]
        self.assertEqual(len(lines), 9)
        self.assertIn("threshold -85 dBm: busy", lines[3])
        self.assertIn("threshold -80 dBm: clear", lines[4])

    def test_guard_counts_the_rounds_that_received_on_the_old_frequency(self):
        def frame_on_old_frequency(link):
            link._emit("rx_frame", {"radio": 1, "t_sync_us": 1000, "freq_hz": 868_950_000, "rssi_dbm": -60, "lqi": 0,
                              "fcs": "not_checked", "payload": "00" * 48})
        _, out, link, _ = self._run("guard", "--rounds", "2", "--after-ms", "1",
                                    link=ScriptedCoprocessor(on_retune=frame_on_old_frequency))
        self.assertIn("guard: 2 of 2", out)
        retunes = [f["freq_hz"] for n, f in link.commands if n == "rx_on"]
        self.assertEqual(retunes, [868_950_000, 868_250_000, 868_950_000, 868_250_000])

    def test_guard_fails_a_round_with_nothing_received(self):
        _, out, _, _ = self._run("guard", "--rounds", "1", "--after-ms", "1")
        self.assertIn("round 1: FAIL", out)
        self.assertIn("guard: 0 of 1", out)

    def test_soak_counts_outcomes_and_asks_for_the_stats(self):
        _, out, link, _ = self._run("soak", "--minutes", "0.05", "--interval-s", "1")
        self.assertIn("soak: {'tx_done': 3, 'no_tx_done': 0, 'errors': 0}", out)
        self.assertIn("stats:", out)
        self.assertEqual(link.commands[-1][0], "get_stats")

    def test_send_without_a_tx_done_stops_the_run(self):
        with self.assertRaises(SystemExit) as stopped:
            self._run("send", link=ScriptedCoprocessor(no_tx_done=True))
        self.assertIn("no tx_done", str(stopped.exception))


class DryRun(unittest.TestCase):
    def _lines(self, *argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = bench868.main(["bench868.py", *argv, "--dry-run"])
        self.assertEqual(code, 0)
        return [json.loads(line) for line in out.getvalue().splitlines()]

    def test_every_command_has_a_dry_run_that_opens_nothing(self):
        for command in bench868.COMMANDS:
            steps = self._lines(command)
            self.assertEqual(len(steps) == 0, command == "info", command)
            self.assertTrue(all(s["msg"] in {"set_params", "rx_on", "rx_scan", "get_rssi", "tx"} for s in steps),
                            command)

    def test_the_plan_of_send_repeats_the_transmission(self):
        steps = self._lines("send", "--count", "3", "--freq", "868250000")
        self.assertEqual([s["msg"] for s in steps], ["set_params", "set_params", "tx", "tx", "tx"])
        self.assertEqual(steps[2]["fields"]["freq_hz"], 868_250_000)

    def test_every_planned_command_encodes_with_the_spec_codec(self):
        for command in bench868.COMMANDS:
            for step in self._lines(command):
                bridle.encode_body(step["msg"], step["fields"])

    def test_cca_plans_the_threshold(self):
        tx = self._lines("cca", "--threshold", "-80")[-1]
        self.assertEqual(tx["fields"]["cca_threshold_dbm"], -80)

    def test_the_sweep_plans_nine_thresholds(self):
        txs = [s for s in self._lines("cca", "--sweep") if s["msg"] == "tx"]
        self.assertEqual([t["fields"]["cca_threshold_dbm"] for t in txs], list(range(-100, -55, 5)))

    def test_txtime_plans_every_combination(self):
        txs = [s for s in self._lines("txtime", "--preamble", "8,1024", "--len", "12,17", "--runs", "3")
               if s["msg"] == "tx"]
        self.assertEqual(len(txs), 12)
        self.assertEqual({(t["fields"]["preamble_bytes"], len(t["fields"]["payload"]) // 2) for t in txs},
                         {(8, 18), (8, 24), (1024, 18), (1024, 24)})

    def test_a_missing_port_without_dry_run_is_an_argument_error(self):
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            bench868.main(["bench868.py", "info"])


if __name__ == "__main__":
    unittest.main()
