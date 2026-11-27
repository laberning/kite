#!/usr/bin/env python3
"""Bench helpers for Kite's 868 MHz `gfsk_raw` radio over USB (the SX1262 behind the nRF52840).

    scripts/bench868.py info   --port P
        Boot and print every radio descriptor of `ready`, and whether a `gfsk_raw` radio is among them.
    scripts/bench868.py listen --port P [--freq HZ | --scan] [--seconds N] [--decode] [--stats] [--rx-bw HZ]
                               [--detect-bits N] [--sync-timeout-us US]
        Set the radio up as Home IO Control does (spec vector `set_params_io868`), receive (or, with --scan, run
        the idle scan of vector `rx_scan_io868_idle`) and print events. --decode also recovers the io frame in
        every `rx_frame` (the software PHY's probe: 10-bit cells at any bit offset, CRC-checked); --stats counts the
        events by kind and prints the co-processor's counters at the end.
    scripts/bench868.py send   --port P [--payload HEX] [--preamble BYTES] [--count N] [--gap-ms MS] [--freq HZ]
        Transmit the raw payload (the UART-coded io frame) with the wake-up preamble, MS apart; print each `tx_done`.
    scripts/bench868.py txtime --port P [--preamble 1024,2048,4096] [--len 12,17] [--runs N]
        Transmit every combination of preamble bytes and io frame length N times and compare the time from the end
        of `SetTx` to the end of the frame (from `tx_done`) with the airtime computed from the line rate: c, the
        excess over the airtime and the model's start latency, must lie in 0 to 1.5 ms and vary by at most 215 µs
        (one preamble byte) across every combination. Prints mean and spread per combination, c with the verdict,
        the slope per preamble byte and the cost of the longer frame.
    scripts/bench868.py cca    --port P [--threshold DBM] [--freq HZ] [--sweep] [--count N] [--gap-ms MS]
        Print the co-processor's own RSSI after 100 ms on the channel, then transmit behind the clear-channel
        check and print whether it went out or the channel was busy (and the level it reported). --count repeats
        that N times, MS apart, and prints the tally; --sweep does it for thresholds from -100 to -60 dBm in
        steps of 5.
    scripts/bench868.py guard  --port P [--ref-cmd CMD] [--after-ms MS] [--rounds N]
        The retune guard (check F6): receive on --freq, start --ref-cmd (a command that makes the reference
        radio transmit a long preamble on that frequency), send `rx_on` to another frequency --after-ms later
        and report, per round, whether the frame in progress was still received on the old frequency.
    scripts/bench868.py soak   --port P [--minutes M] [--interval-s S]
        Transmit a frame every interval and count the outcomes; print the co-processor's stats at the end.

Every command takes `--dry-run`: print the commands it would send (one JSON object per line) and open
nothing. Every transmission is added to an airtime log (`--airtime-log`, default
`build/bench/airtime.json`), so a bench record can state what the run used; no command waits or refuses
on a duty-cycle budget. `--exec CMD...` replaces `--port`. The commands and the framing are the
Bridle package's, never written again here. Bench frames should carry a bench-only source id.
Dependencies: PyYAML, and pyserial for --port.
"""

from __future__ import annotations

import argparse
import json
import re
import shlex
import statistics
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import bench  # noqa: E402
from bridle import bridle, conformance  # noqa: E402

BITRATE_BPS = 38400  # spec vector `set_params_io868`: the io 868 line rate
SYNC_BYTES = 3  # the sync word `57 FD 99`
UART_CELL_BITS = 10  # an io frame byte on air: start bit, eight data bits LSB first, stop bit
CRC_BYTES = 2
FRAME_MIN_BYTES = 9  # the shortest io frame (without CRC)
FRAME_LEN_MASK = 0x1F  # CTRL0 bits 4..0: the frame's declared length minus one (spec of the io frame)
MAC_TRAILER_BYTES = 6  # a 1W frame's MAC rides after the declared length
DEFAULT_FREQ_HZ = bridle.F868_CH2
DEFAULT_TX_POWER_DBM = 0  # dBm: boards 1–2 m apart on the bench
DEFAULT_PREAMBLE_BYTES = 8
DEFAULT_FRAME_BYTES = 12
DEFAULT_CCA_THRESHOLD_DBM = -90
MODEL_HEADER = Path(__file__).resolve().parent.parent / "src" / "models" / "sx1262_gfsk.h"
TXTIME_C_MIN_US = 0  # the tx time gate: the chip's time on air beyond the model's, lower bound
TXTIME_C_MAX_US = 1500  # and upper bound
TXTIME_C_SPREAD_US = 215  # and how much c may vary across preamble lengths and frame lengths (±1 preamble byte = 208 µs)
DEFAULT_SEND_GAP_MS = 300  # `send`: long enough for a reference receiver to log a frame and re-arm
SWEEP_THRESHOLDS_DBM = range(-100, -55, 5)
RSSI_SETTLE_S = 0.1  # how long the radio listens before its own RSSI is read
DEFAULT_AIRTIME_LOG = Path("build/bench/airtime.json")
ERROR_WINDOW_S = 0.1  # after an error answering a `tx`: how long to look for more before giving up on its `tx_done`
TX_DONE_MARGIN_S = 3.0  # on top of the computed airtime, how long a `tx_done` may take to arrive
SOAK_DEFAULT_INTERVAL_S = 5.0
GUARD_WINDOW_S = 1.5  # after the retune, how long events are collected
GUARD_DEFAULT_AFTER_MS = 100
GUARD_OTHER_FREQ_HZ = bridle.F868_CH1
EXAMPLE_PAYLOAD = bridle.EXAMPLE_GFSK_PAYLOAD
CRC_POLYNOMIAL_REVERSED = 0x8408  # the io CRC (crc_ccitt() of Home IO Control): reflected, init 0


# === Airtime and payloads ===

def coded_bytes(frame_len: int) -> int:
    """Bytes the UART coding of an io frame of `frame_len` bytes (without CRC) takes on air."""
    return -(-(frame_len + CRC_BYTES) * UART_CELL_BITS // 8)


def airtime_us(preamble_bytes: int, payload_len: int) -> int:
    """How long a transmission is on air: preamble, sync word and payload at the line rate, in µs."""
    return round((preamble_bytes + SYNC_BYTES + payload_len) * 8 * 1_000_000 / BITRATE_BPS)


def filler_payload(frame_len: int) -> str:
    """A raw payload as long as the coding of a `frame_len`-byte io frame (hex). Not a valid frame: it is for
    measuring time only, and no receiver is meant to take it for one."""
    example = bytes.fromhex(EXAMPLE_PAYLOAD)
    n = coded_bytes(frame_len)
    return (example * (n // len(example) + 1))[:n].hex()


def int_list(text: str) -> list[int]:
    """`1024,2048` -> [1024, 2048]."""
    return [int(part, 0) for part in text.split(",") if part]


# === Decoding a received frame (the software PHY's probe) ===

def io_crc(data: bytes) -> int:
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ CRC_POLYNOMIAL_REVERSED if crc & 1 else crc >> 1
    return crc & 0xFFFF


def encode_io_frame(frame: bytes) -> bytes:
    """The raw payload of an io frame (without CRC): the frame and its CRC as 10-bit UART cells, padded with
    idle (1) bits to whole bytes. The inverse of `decode_io_frame`."""
    data = frame + io_crc(frame).to_bytes(CRC_BYTES, "little")
    bits = [bit for byte in data for bit in (0, *((byte >> i) & 1 for i in range(8)), 1)]
    bits += [1] * (-len(bits) % 8)
    return bytes(sum(bit << (7 - i) for i, bit in enumerate(bits[at:at + 8])) for at in range(0, len(bits), 8))


def uart_cells(raw: bytes, bit_offset: int) -> bytes:
    """The bytes the 10-bit cells of `raw` hold from `bit_offset`: start bit 0, eight data bits LSB first,
    stop bit 1. Decoding stops at the first cell that does not frame."""
    bits = [(byte >> (7 - i)) & 1 for byte in raw for i in range(8)][bit_offset:]
    out = bytearray()
    for at in range(0, len(bits) - UART_CELL_BITS + 1, UART_CELL_BITS):
        cell = bits[at:at + UART_CELL_BITS]
        if cell[0] != 0 or cell[9] != 1:
            break
        out.append(sum(bit << i for i, bit in enumerate(cell[1:9])))
    return bytes(out)


def decode_io_frame(raw: bytes) -> bytes | None:
    """The io frame (without CRC) inside the `rx_capture_bytes` raw bytes behind a sync word, at any bit alignment, or
    None. A candidate needs the length its CTRL0 declares (plus the 1W MAC trailer where it has one) and a
    valid io CRC behind it."""
    for bit_offset in range(UART_CELL_BITS):
        decoded = uart_cells(raw, bit_offset)
        for start in range(len(decoded)):
            declared = (decoded[start] & FRAME_LEN_MASK) + 1
            for length in (declared, declared + MAC_TRAILER_BYTES):
                end = start + length
                if length < FRAME_MIN_BYTES or end + CRC_BYTES > len(decoded):
                    continue
                if io_crc(decoded[start:end]) == decoded[end] | decoded[end + 1] << 8:
                    return decoded[start:end]
    return None


# === Commands the runs send ===

def radio_params(args: argparse.Namespace) -> list[dict]:
    """The `set_params` list of the 868 radio: the spec's vector with the bench's overrides."""
    overrides = {"tx_power_dbm": args.tx_power}
    if args.rx_bw:
        overrides["rx_bw_hz"] = args.rx_bw
    if args.detect_bits:
        overrides["preamble_detect_bits"] = args.detect_bits
    if args.sync_timeout_us is not None:
        overrides["sync_timeout_us"] = args.sync_timeout_us
    params = conformance._vector("set_params_io868")["params"]
    return [{**p, "value": overrides[p["id"]]} if p["id"] in overrides else p for p in params]


def event_mask(log: bool) -> dict:
    """The events a bench wants: frame starts and aborts (a gfsk radio has no bad-CRC frames)."""
    return {"rx_start": True, "rx_abort": True, "log": log}


def tx_fields(radio: int, freq_hz: int, preamble: int, payload_hex: str, cca: int | None = None) -> dict:
    fields = {"radio": radio, "freq_hz": freq_hz, "then_rx": False, "preamble_bytes": preamble,
              "payload": payload_hex}
    if cca is not None:
        fields["cca_threshold_dbm"] = cca
    return fields


def scan_fields(radio: int) -> dict:
    return {**conformance._vector("rx_scan_io868_idle"), "radio": radio}


def plan(args: argparse.Namespace, radio: int = 1) -> list[dict]:
    """The commands a run sends after boot, for `--dry-run` and the tests: `{"msg", "fields"}` in order."""
    steps = []
    if args.command != "info":
        steps += [{"msg": "set_params", "fields": {"radio": radio, "params": radio_params(args)}},
                  {"msg": "set_params", "fields": {"radio": bridle.DEVICE_SCOPE,
                                                   "params": [{"id": "event_mask", "value": event_mask(args.log)}]}}]
    preamble = int_list(args.preamble)[0] if args.command != "info" else 0
    rx_on = {"msg": "rx_on", "fields": {"radio": radio, "freq_hz": args.freq, "force": False}}
    if args.command == "listen":
        steps += [{"msg": "rx_scan", "fields": scan_fields(radio)}] if args.scan else [rx_on]
    elif args.command in ("send", "soak"):
        steps += [{"msg": "tx", "fields": tx_fields(radio, args.freq, preamble, args.payload)}] * (
            args.count if args.command == "send" else 1)
    elif args.command == "txtime":
        for p in int_list(args.preamble):
            for n in int_list(args.len):
                steps += [{"msg": "tx", "fields": tx_fields(radio, args.freq, p, filler_payload(n))}] * args.runs
    elif args.command == "cca":
        thresholds = list(SWEEP_THRESHOLDS_DBM) if args.sweep else [args.threshold]
        steps += [rx_on, {"msg": "get_rssi", "fields": {"radio": radio}}]
        steps += [{"msg": "tx", "fields": tx_fields(radio, args.freq, preamble, args.payload, t)} for t in thresholds
                  for _ in range(args.count)]
    elif args.command == "guard":
        steps += [rx_on, {"msg": "rx_on", "fields": {"radio": radio, "freq_hz": GUARD_OTHER_FREQ_HZ, "force": False}}]
    return steps


class AirtimeLog:
    """The transmissions of a run, per channel, as the bench record needs them."""

    def __init__(self, path: Path | None):
        self.path = path
        self.entries: list[dict] = []

    def add(self, command: str, freq_hz: int, preamble: int, payload_len: int) -> int:
        us = airtime_us(preamble, payload_len)
        self.entries.append({"command": command, "freq_hz": freq_hz, "preamble_bytes": preamble,
                             "payload_bytes": payload_len, "airtime_us": us})
        return us

    def totals(self) -> dict[str, int]:
        out: dict[str, int] = {}
        for entry in self.entries:
            key = str(entry["freq_hz"])
            out[key] = out.get(key, 0) + entry["airtime_us"]
        return out

    def write(self) -> None:
        """Merge this run into the file: earlier runs stay, so one bench session adds up."""
        if self.path is None or not self.entries:
            return
        old = []
        if self.path.exists():
            old = json.loads(self.path.read_text()).get("transmissions", [])
        everything = old + self.entries
        merged = AirtimeLog(None)
        merged.entries = everything
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.path.write_text(json.dumps({"transmissions": everything, "airtime_us_per_channel": merged.totals()},
                                        indent=1) + "\n")


# === Running against a board ===

def boot(peer: conformance.Peer, reset: bool) -> dict:
    """Reset the co-processor (or only ask `hello`) and return its `gfsk_raw` radio's descriptor."""
    ready = bench.boot_ready(peer, reset)
    radios = [item["value"] for item in ready.fields["info"] if item["id"] == "radio"]
    radio = next((r for r in radios if r["profiles"].get("gfsk_raw")), None)
    if radio is None:
        sys.exit("bench868: no radio offers gfsk_raw (is this the xiao_nrf52840_sx1262 build?)")
    return radio


def configure(peer: conformance.Peer, radio: dict, args: argparse.Namespace) -> None:
    """The set_params of both scopes; exit with the reason when one is refused."""
    for step in plan(args, radio["radio"]):
        if step["msg"] != "set_params":
            return
        ack, errors = peer.request("set_params", step["fields"], "params_ack")
        if ack is None or errors:
            sys.exit(f"bench868: set_params refused: {[e.fields for e in errors] or 'no answer'}")


def start_receiving(peer: conformance.Peer, radio: dict, args: argparse.Namespace) -> None:
    if args.scan:
        peer.send("rx_scan", scan_fields(radio["radio"]))
    else:
        peer.send("rx_on", {"radio": radio["radio"], "freq_hz": args.freq, "force": False})


def transmit(peer, radio, args, log, preamble, payload_hex, cca=None):
    """One `tx`: (the `tx_done` or None, the errors that answered it, the computed airtime in µs)."""
    us = log.add(args.command, args.freq, preamble, len(payload_hex) // 2)
    seq = peer.send("tx", tx_fields(radio["radio"], args.freq, preamble, payload_hex, cca))
    done, errors, deadline = None, [], peer.clock() + us / 1e6 + TX_DONE_MARGIN_S
    # Not request(): a refused `tx` (channel busy) is answered at once and no `tx_done` follows, so the wait for it
    # ends a short while after the error instead of at the end of the margin.
    while (got := peer.receive(max(deadline - peer.clock(), 0))) is not None:
        if got.fields.get("cmd_seq") != seq:
            continue
        if got.name == "tx_done":
            done = got
            break
        if got.name == "error":
            errors.append(got)
            deadline = min(deadline, peer.clock() + ERROR_WINDOW_S)
    return done, errors, us


def single_preamble(args: argparse.Namespace) -> int:
    values = int_list(args.preamble)
    if len(values) != 1:
        sys.exit(f"bench868: {args.command} takes one --preamble, not {args.preamble!r}")
    return values[0]


def show_rx(message: conformance.Message, decode: bool) -> None:
    bench.show(message)
    if decode and message.name == "rx_frame":
        frame = decode_io_frame(bytes.fromhex(message.fields["payload"]))
        print(f"{'':12}  io frame: {frame.hex() if frame else 'none recovered'}")


def info(peer, radio, args, log):
    print(f"gfsk_raw radio: {radio}")


def listen(peer, radio, args, log):
    configure(peer, radio, args)
    start_receiving(peer, radio, args)
    print(f"{'scanning' if args.scan else f'listening on {args.freq} Hz'}; Ctrl-C to stop")
    counts: dict[str, int] = {}
    deadline = time.monotonic() + args.seconds if args.seconds else None
    try:
        while deadline is None or time.monotonic() < deadline:
            bench.benchkit.keep_alive(peer)  # a quiet listen still sends a command often enough to keep the host link
            message = peer.receive(0.2)
            if message is not None and message.name != "stats":  # the answer to the keep-alive
                counts[str(message.name)] = counts.get(str(message.name), 0) + 1
                show_rx(message, args.decode)
    except KeyboardInterrupt:
        pass
    if args.stats:
        print(f"events: {counts}")
        stats, _ = peer.request("get_stats", {"reset_after_read": False}, "stats")
        print(f"stats: {stats.fields if stats else 'no answer'}")


def send(peer, radio, args, log):
    configure(peer, radio, args)
    preamble = single_preamble(args)
    for sent in range(args.count):
        if sent:
            time.sleep(args.gap_ms / 1000)  # a receiver logs a frame and re-arms before the next one
        done, errors, _ = transmit(peer, radio, args, log, preamble, args.payload)
        for error in errors:
            bench.show(error)
        if done is None:
            sys.exit("bench868: no tx_done")
        bench.show(done)


def summarize(values: list[int]) -> str:
    return f"mean {statistics.mean(values):.1f} us, min {min(values)}, max {max(values)}, n={len(values)}"


def start_latency_us() -> int:
    """The model's SetTx-to-first-preamble-bit latency the firmware adds to the SetTx time (`RAMP_UP_US` of
    src/models/sx1262_gfsk.h): read from the header, so the two cannot drift apart."""
    text = MODEL_HEADER.read_text()
    found = re.search(r"RAMP_UP_US\s*=\s*(\d+)", text)
    if found is None:
        sys.exit(f"bench868: no RAMP_UP_US in {MODEL_HEADER}")
    return int(found[1])


def txtime(peer, radio, args, log):
    configure(peer, radio, args)
    lens, preambles = int_list(args.len), int_list(args.preamble)
    measured: dict[tuple[int, int], list[int]] = {}
    excess: list[int] = []
    for p in preambles:
        for n in lens:
            payload = filler_payload(n)
            for _ in range(args.runs):
                done, errors, expected = transmit(peer, radio, args, log, p, payload)
                if done is None:
                    sys.exit(f"bench868: no tx_done ({[e.fields['code'] for e in errors]})")
                us = done.fields["t_main_end_us"] - done.fields["t_main_start_us"]
                measured.setdefault((p, n), []).append(us)
                # tx_done's start is SetTx's completion plus the model's start latency, so what the chip took
                # beyond the airtime and the latency model is c below.
                excess.append(us + start_latency_us() - expected)
            print(f"preamble {p:5d} B, frame {n:3d} B: measured {summarize(measured[(p, n)])}; "
                  f"computed {airtime_us(p, len(payload) // 2)} us")
    low, high = min(excess), max(excess)
    verdict = "PASS" if TXTIME_C_MIN_US <= low and high <= TXTIME_C_MAX_US and high - low <= TXTIME_C_SPREAD_US else "FAIL"
    print(f"c = (TxDone - SetTx complete) - model airtime: {summarize(excess)}; spread {high - low} us; tx time gate "
          f"(c in {TXTIME_C_MIN_US}..{TXTIME_C_MAX_US} us, spread <= {TXTIME_C_SPREAD_US} us): {verdict}")
    lo, hi = preambles[0], preambles[-1]
    if hi != lo:
        n = lens[0]
        slope = (statistics.mean(measured[(hi, n)]) - statistics.mean(measured[(lo, n)])) / (hi - lo)
        print(f"slope over preamble bytes ({lo} to {hi}, {n}-byte frame): {slope:.2f} us per byte "
              f"(computed {1e6 * 8 / BITRATE_BPS:.2f})")
    if len(lens) > 1:
        p = preambles[0]
        extra = statistics.mean(measured[(p, lens[-1])]) - statistics.mean(measured[(p, lens[0])])
        print(f"frame of {lens[-1]} B over {lens[0]} B at preamble {p}: {extra:+.1f} us "
              f"(computed {airtime_us(p, coded_bytes(lens[-1])) - airtime_us(p, coded_bytes(lens[0])):+d})")


def cca(peer, radio, args, log):
    configure(peer, radio, args)
    preamble = single_preamble(args)
    peer.send("rx_on", {"radio": radio["radio"], "freq_hz": args.freq, "force": False})
    peer.receive(RSSI_SETTLE_S)  # in lockstep or in real time: the radio listens this long first
    rssi, _ = peer.request("get_rssi", {"radio": radio["radio"]}, "rssi")
    print(f"own RSSI after {RSSI_SETTLE_S * 1000:.0f} ms on {args.freq} Hz: "
          f"{rssi.fields['rssi_dbm'] if rssi else 'no answer'} dBm")
    for threshold in (list(SWEEP_THRESHOLDS_DBM) if args.sweep else [args.threshold]):
        clear, busy, levels = 0, 0, []
        for attempt in range(args.count):
            if attempt:
                time.sleep(args.gap_ms / 1000)  # the channel is left alone between two checks
            done, errors, _ = transmit(peer, radio, args, log, preamble, args.payload, threshold)
            if done is not None:
                clear += 1
            elif any(e.fields["code"] == "channel_busy" for e in errors):
                busy += 1
                detail = next(e.fields["detail"] for e in errors if e.fields["code"] == "channel_busy")
                levels.append(detail - (1 << 16 if detail >= 1 << 15 else 0))  # a signed 16-bit dBm
            else:
                sys.exit(f"bench868: neither tx_done nor channel_busy: {[e.fields for e in errors]}")
        if args.count == 1:
            print(f"threshold {threshold} dBm: " + ("clear, transmitted" if clear else "busy, not transmitted") +
                  (f" (level {levels[0]} dBm)" if levels else ""))
        else:
            seen = f"; levels {min(levels)}..{max(levels)} dBm, mean {statistics.mean(levels):.1f}" if levels else ""
            print(f"threshold {threshold} dBm: clear {clear}, busy {busy} of {args.count}{seen}")


def guard(peer, radio, args, log):
    configure(peer, radio, args)
    passed = 0
    for round_no in range(1, args.rounds + 1):
        peer.send("rx_on", {"radio": radio["radio"], "freq_hz": args.freq, "force": False})
        peer.drain(0.05)
        if args.ref_cmd:
            subprocess.Popen(shlex.split(args.ref_cmd), stdout=subprocess.DEVNULL)
        peer.receive(args.after_ms / 1000)
        # Not request(): it drops every event that is no answer, and the frame in progress is the point here.
        seq = peer.send("rx_on", {"radio": radio["radio"], "freq_hz": GUARD_OTHER_FREQ_HZ, "force": False})
        events = []
        deadline = time.monotonic() + GUARD_WINDOW_S
        while time.monotonic() < deadline:
            message = peer.receive(0.1)
            if message is not None:
                events.append(message)
        errors = [m for m in events if m.name == "error" and m.fields.get("cmd_seq") == seq]
        old = [m for m in events if m.name == "rx_frame" and m.fields["freq_hz"] == args.freq]
        ok = bool(old) and not errors
        passed += ok
        print(f"round {round_no}: {'PASS' if ok else 'FAIL'}: rx on the old frequency {len(old)}, "
              f"rx_on errors {[e.fields['code'] for e in errors]}")
    print(f"guard: {passed} of {args.rounds}")


def soak(peer, radio, args, log):
    configure(peer, radio, args)
    preamble = single_preamble(args)
    end = time.monotonic() + args.minutes * 60
    outcomes = {"tx_done": 0, "no_tx_done": 0, "errors": 0}
    while time.monotonic() < end:
        started = time.monotonic()
        done, errors, _ = transmit(peer, radio, args, log, preamble, args.payload)
        outcomes["tx_done" if done else "no_tx_done"] += 1
        outcomes["errors"] += len(errors)
        time.sleep(max(args.interval_s - (time.monotonic() - started), 0))
    print(f"soak: {outcomes}")
    stats, _ = peer.request("get_stats", {"reset_after_read": False}, "stats")
    print(f"stats: {stats.fields if stats else 'no answer'}")


COMMANDS = {"info": info, "listen": listen, "send": send, "txtime": txtime, "cca": cca, "guard": guard, "soak": soak}


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="bench868.py", description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    for name in COMMANDS:
        p = sub.add_parser(name)
        target = p.add_mutually_exclusive_group()
        target.add_argument("--port")
        target.add_argument("--exec", nargs=argparse.REMAINDER, dest="exec_argv")
        p.add_argument("--baud", type=int, default=1_000_000)
        p.add_argument("--dry-run", action="store_true", help="print the commands, open nothing")
        p.add_argument("--freq", type=int, default=DEFAULT_FREQ_HZ, help="Hz (default 868.95 MHz)")
        p.add_argument("--tx-power", type=int, default=DEFAULT_TX_POWER_DBM, help="dBm (default 0)")
        p.add_argument("--rx-bw", type=int, default=0, help="Hz; default: the spec vector's")
        p.add_argument("--detect-bits", type=int, default=0, help="preamble detector length, bits; default: the vector's")
        p.add_argument("--sync-timeout-us", type=int, help="the wait for a sync word after a preamble; default: the vector's")
        p.add_argument("--preamble", default=str(DEFAULT_PREAMBLE_BYTES),
                       help="TX preamble, bytes (txtime: a comma-separated list)")
        p.add_argument("--payload", default=EXAMPLE_PAYLOAD, help="raw payload, hex (an UART-coded io frame)")
        p.add_argument("--io-frame", help="hex of an io frame without CRC, sent as the payload (the CRC and the "
                                          "coding are added); overrides --payload")
        p.add_argument("--len", default=str(DEFAULT_FRAME_BYTES), help="txtime: io frame bytes, comma-separated")
        p.add_argument("--runs", type=int, default=1, help="txtime: transmissions per combination")
        p.add_argument("--count", type=int, default=1, help="send, cca: how many times per frame or threshold")
        p.add_argument("--gap-ms", type=int, default=DEFAULT_SEND_GAP_MS, help="send, cca: pause between two frames or checks")
        p.add_argument("--threshold", type=int, default=DEFAULT_CCA_THRESHOLD_DBM)
        p.add_argument("--sweep", action="store_true", help="cca: every threshold from -100 to -60 dBm")
        p.add_argument("--scan", action="store_true", help="listen: the idle scan instead of one frequency")
        p.add_argument("--decode", action="store_true", help="listen: recover the io frame of every rx_frame")
        p.add_argument("--stats", action="store_true", help="listen: count events, print the stats at the end")
        p.add_argument("--ref-cmd", help="guard: the command that makes the reference radio transmit")
        p.add_argument("--after-ms", type=int, default=GUARD_DEFAULT_AFTER_MS, help="guard: rx_on this long after it")
        p.add_argument("--rounds", type=int, default=10, help="guard: repetitions")
        p.add_argument("--seconds", type=float, default=0.0)
        p.add_argument("--minutes", type=float, default=1.0)
        p.add_argument("--interval-s", type=float, default=SOAK_DEFAULT_INTERVAL_S)
        p.add_argument("--trace", type=Path, help="write the conversation as a trace (spec §12.1)")
        p.add_argument("--airtime-log", type=Path, default=DEFAULT_AIRTIME_LOG)
        p.add_argument("--no-reset", action="store_true")
        p.add_argument("--log", action="store_true", help="also report `log` events")
    args = parser.parse_args(argv[1:])
    if args.io_frame:
        args.payload = encode_io_frame(bytes.fromhex(args.io_frame)).hex()
    if args.dry_run:
        for step in plan(args):
            print(json.dumps(step))
        return 0
    if not (args.port or args.exec_argv):
        parser.error("one of --port, --exec or --dry-run is needed")
    peer = bench.open_peer(args)
    log = AirtimeLog(args.airtime_log)
    try:
        radio = boot(peer, not args.no_reset)
        COMMANDS[args.command](peer, radio, args, log)
    finally:
        log.write()
        if args.trace:
            args.trace.write_text("\n".join(bench.trace_lines(peer.recording)) + "\n")
        peer.link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
