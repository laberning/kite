#!/usr/bin/env python3
"""Measure the `get_rssi` reply of a Kite board on the board's own clock (spec §3.1, the bound of the §4 table).

    scripts/rssi_reply.py --port P --radio {802154,868} [--rounds N] [--send-target-us US] [--ref-port REF | --ref-cmd CMD]
                          [--path-loss-db DB] [--trace FILE] [--dry-run]

Needs a board flashed with the measuring build (`make upload KITE_RSSI_PROBE=1`, see docs/testing.md): after every
reading it answers, the board logs one warning line `rssi t=<reply time> pass=<us> prev=<us>` on its own `t_us` clock
(src/core/rssi_probe.h). `pass` is the time from the main-loop pass that took the `get_rssi` to the reply being
queued, `prev` from the pass before it, which bounds the spec's span from the command's last byte to the reply from
above. The host's clock, the link and the host's processing are in none of the three numbers.

Five cases, `--rounds` readings each, one command at a time except where the case needs the next one at once:
    retune   `rx_on` to the other frequency and `get_rssi` in one write, so the reading is asked for in the same pass
             that starts the retune (the reply has to wait for the receiver);
    send     a `tx` with `then_rx`, then a `get_rssi` timed by a feedback loop to land just behind the end of the
             transmission on the board's own clock (`--send-target-us`, default 200). A `radio_busy` answer (the command arrived
             while the transmission was on) is followed at once by another `get_rssi`, until the port answers a
             reading, so every round ends in the first reading the port takes after the transmission. Each reading is
             paired with the board's own `tx_done` end time, so the table gives the worst reply among the ones asked
             within 1 ms after the end, the `radio_busy` answers each reading followed and, for the readings that followed
             at least one, how long after the end of the transmission they were answered: how long the port answers
             `radio_busy`, too long by at most the host's round trip between the last `radio_busy` and the next ask;
    long     a `get_rssi` after the radio has listened on the same frequency for 500 ms;
    scan     an `rx_scan` over two frequencies with the shortest allowed dwell (200 µs), then a `get_rssi` 20 ms into the
             scan: the scan extends its dwell once for the reading (spec §3.1), and the reply is still due within the
             bound.
With a carrier (`--ref-port REF`, a second board whose 802.15.4 radio sends it, or `--ref-cmd COMMAND`, called as
`COMMAND FREQ_HZ start|stop`; either for the 802.15.4 radio only) more cases check that the reading is right and not
only prompt:
    settled_carrier the control: the carrier read on a channel the radio has listened on for 500 ms;
    retune_carrier  the carrier is on the frequency the radio is about to retune to, `rx_on` and `get_rssi` in one write;
    send_carrier    the carrier is on the frequency of a `tx` with `then_rx`, and `get_rssi` follows its `tx_done`.
    retune_delay    reading A in the same write as the `rx_on` that retunes to the carrier's frequency, reading B in its
                    own write after a host wait (0 to 20 ms); the table gives, per wait, the level of B minus A and
                    B's delay after A on the board's clock, the level against the time after a retune; over
                    every wait it gives A - B for the settle (docs/testing.md): the pairs within 10 dB (a
                    larger difference is a reading in a gap of the carrier, set apart), their mean and median
                    and how many read 2 to 10 dB low.
In the carrier cases the DUT listens on the carrier's frequency and reports every carrier frame as an `rx_frame` event, so the
link is not quiet while the carrier lasts: the cases wait a fixed time after the carrier starts, never for silence.
Every reading of the first three of these must be at or above the threshold of vector `tx_cca`; a lower one is counted as blind.

The report gives, per case, the readings, the `radio_busy` refusals, and the median, 99th percentile and maximum of `pass` and
`prev` in µs (and, for a carrier case, of the level in dBm and the blind readings). The maximum of `prev` over the cases
is the measured bound; the margin on top is a decision.

Without hardware, `--dry-run` prints the commands one JSON object per line and opens nothing.
"""

from __future__ import annotations

import argparse
import json
import math
import re
import shlex
import statistics
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import bench  # noqa: E402
import bench868  # noqa: E402
from bridle import bridle, conformance  # noqa: E402

RETUNE_SETTLE_S = 0.03  # between the `rx_on` that puts the radio on a frequency and the pair that retunes it
LONG_LISTEN_S = 0.5  # how long the radio listens before the third case's reading
REPLY_WINDOW_S = 0.5  # how long the reply, and its log line, may take to reach the host
LINE_WINDOW_S = 0.05  # after the reply: how long the probe's log line may take
SEND_WINDOW_S = 0.001  # a reading asked this soon after the end of a transmission counts as "right after a send"
SEND_TARGET_US = 200  # `send`: how long after the end of the transmission the reply should be queued, on the board
SEND_BUSY_CAP = 200  # `send`: how often a round asks again after `radio_busy` before it gives up on a reading
CARRIER_PAUSE_S = 0.01  # after a carrier starts, before the DUT is asked: a fixed time, not a wait for silence
BUSY_STEP_S = 0.0003  # `send`: how much later the next `get_rssi` goes after one that was refused `radio_busy`
CORRECTION = 0.7  # `send`: the share of a reading's distance from the target that the next wait corrects
SPIN_S = 0.002  # a timed send sleeps until this close to its time, then spins
SHORTEST_DWELL_US = 200  # the least `dwell_us` a scan accepts (spec §3.1)
SCAN_RUN_S = 0.02  # how long the scan runs before the reading is asked for
CARRIER_ABOVE_DB = 20  # the carrier's level at the board, above the threshold of vector `tx_cca`
# A reading is "blind" against the settled baseline when it is more than this far below the baseline's median. The
# baseline's own spread is what a fresh reading of the same carrier varies by (the carrier is a train of frames with a
# 60 µs gap every 1.3 ms, and fading moves it by a few dB between rounds); twice a 3 dB swing keeps those out, so a
# reading that far down did not see the carrier the way a settled receiver does.
SETTLED_MARGIN_DB = 6
# The reference board's lead for a carrier, in µs. The driver takes its power and SFD steps before it computes the start,
# so its own 30 ms lead covers only the `tx` itself and is enough; the script keeps a wider one, well inside the 1.1 s a
# `tx` may be scheduled ahead, as margin for the tens of ms a command takes over USB under WSL.
CARRIER_LEAD_US = 150_000
ON_AIR_SETTLE_US = 10_000  # after a carrier's end: for the board's `tx_done` to reach the driver and correct its clock
CARRIER_MS = 120  # how long a reference board's carrier lasts: longer than the command that follows it, no longer
LINE = re.compile(r"rssi t=(\d+) pass=(\d+) prev=(\d+)")
WRAP = 1 << 32  # the board's `t_us` clock wraps at 2^32 µs

# What differs between the two radios.
RADIOS = {
    "802154": {"freqs": (bridle.CH20, bridle.CH25), "name": "802.15.4"},
    "868": {"freqs": (bridle.F868_CH2, bridle.F868_CH3), "name": "gfsk_raw 868 MHz"},
}


class Reading:
    """One answered `get_rssi`: the board's probe line and, in the send case, how long after the end of the
    transmission the reply was queued."""

    def __init__(self, reply_t: int, pass_us: int, prev_us: int, after_tx_us: int | None = None, level_dbm: int = 0):
        self.reply_t, self.pass_us, self.prev_us, self.after_tx_us = reply_t, pass_us, prev_us, after_tx_us
        self.level_dbm = level_dbm
        self.busy_before = 0  # `radio_busy` answers the round got before this reading (send cases that ask again at once)
        self.carrier_on = True  # False: the carrier was not on the air for the whole of this reading (carrier cases)


class Case:
    """The readings and refusals of one case."""

    def __init__(self, name: str, threshold_dbm: int | None = None):
        self.name, self.readings, self.busy, self.other = name, [], 0, 0
        self.pairs: list[tuple[int, Reading, Reading]] = []  # retune_delay: (host wait in µs, reading A, reading B)
        self.gave_up = 0  # rounds that were still answered `radio_busy` after SEND_BUSY_CAP asks
        self.no_carrier = 0  # readings taken while the carrier was not provably on the air: counted, never judged
        self.settled_dbm: int | float | None = None  # set from the settled_carrier case once it has run
        self.threshold_dbm = threshold_dbm  # set for a carrier case: a reading below it did not see the carrier

    @property
    def blind_vs_settled(self) -> int | None:
        """Readings more than SETTLED_MARGIN_DB below `settled_dbm` (the settled_carrier case's median), None while no
        baseline is set: the readings that saw less of the same carrier than a receiver that had listened for a long
        time sees."""
        if self.settled_dbm is None:
            return None
        return sum(r.level_dbm < self.settled_dbm - SETTLED_MARGIN_DB for r in self.readings if r.carrier_on)

    @property
    def blind(self) -> int:
        """Readings below the threshold of a carrier case."""
        if self.threshold_dbm is None:
            return 0
        return sum(r.level_dbm < self.threshold_dbm for r in self.readings if r.carrier_on)


def percentile(values: list[int], share: float) -> int:
    """The value at or above `share` of `values` (nearest rank)."""
    ordered = sorted(values)
    return ordered[min(len(ordered), max(1, math.ceil(share * len(ordered)))) - 1]


def summarize(values: list[int]) -> str:
    return f"median {statistics.median(values):.0f}, p99 {percentile(values, 0.99)}, max {max(values)}"


def plan(args: argparse.Namespace) -> list[dict]:
    """The commands of one round of each case after set-up, for `--dry-run` and the tests."""
    radio = 0 if args.radio == "802154" else 1
    first, second = RADIOS[args.radio]["freqs"]
    rssi = {"msg": "get_rssi", "fields": {"radio": radio}}
    steps = [{"msg": "rx_on", "fields": {"radio": radio, "freq_hz": first, "force": False}},
             {"msg": "rx_on", "fields": {"radio": radio, "freq_hz": second, "force": False}}, rssi,
             {"msg": "tx", "fields": tx_fields(args.radio, radio, first)}, rssi,
             {"msg": "rx_on", "fields": {"radio": radio, "freq_hz": first, "force": False}}, rssi,
             {"msg": "rx_scan", "fields": {"radio": radio, "dwell_us": SHORTEST_DWELL_US, "hold_us": 0,
                                           "freqs_hz": [first, second]}}, rssi]
    return steps


def tx_fields(kind: str, radio: int, freq_hz: int) -> dict:
    """A short frame that returns to receive on its frequency."""
    if kind == "802154":
        return {"radio": radio, "freq_hz": freq_hz, "then_rx": True, "payload": bridle.EXAMPLE_PSDU}
    return {**bench868.tx_fields(radio, freq_hz, bench868.DEFAULT_PREAMBLE_BYTES, bench868.EXAMPLE_PAYLOAD),
            "then_rx": True}


def set_up(peer: conformance.Peer, kind: str, ready: conformance.Message) -> int:
    """Configure the radio of `kind` and enable `log` events; return its index. Exit with the reason on a refusal."""
    radios = [item["value"] for item in ready.fields["info"] if item["id"] == "radio"]
    want = "ieee802154_oqpsk_250k" if kind == "802154" else "gfsk_raw"
    radio = next((r for r in radios if r["profiles"].get(want)), None)
    if radio is None:
        sys.exit(f"rssi_reply: no radio offers {want}")
    if kind == "802154":
        params = [{"id": "phy_profile", "value": want}, {"id": "sfd", "value": 0x56}]
    else:
        params = conformance._vector("set_params_io868")["params"]
    for scope, plist in ((radio["radio"], params),
                         (bridle.DEVICE_SCOPE, [{"id": "event_mask", "value": {"log": True}}])):
        ack, errors = peer.request("set_params", {"radio": scope, "params": plist}, "params_ack")
        if ack is None or errors:
            sys.exit(f"rssi_reply: set_params refused: {[e.fields for e in errors] or 'no answer'}")
    return radio["radio"]


def send_together(peer: conformance.Peer, commands: list[tuple[str, dict]]) -> list[int]:
    """Several commands in one write, so they reach the board in one burst. Returns their seqs."""
    seqs, wire = [], b""
    for msg, fields in commands:
        seq, peer.next_seq = peer.next_seq, peer.next_seq % 255 + 1
        decoded, framed = bridle.frame(bridle.MSG_TYPE[msg], seq, bridle.encode_body(msg, fields))
        peer.recording.append({"dir": "host_to_coproc", "host_ms": int(peer.clock() * 1000), "hex": decoded.hex(),
                               "msg_type": msg, "seq": seq, "fields": fields})
        seqs.append(seq)
        wire += framed
    peer.last_command_at = peer.clock()
    peer.send_raw(wire)
    return seqs


def collect(peer: conformance.Peer, case: Case, seq: int, tx_seq: int | None = None, done_box: list | None = None):
    """Wait for the answer to `get_rssi` `seq`, the probe line that follows a reading and, with `tx_seq`, the
    `tx_done` of that transmission; record the outcome in `case`. Returns the Reading, "busy", or None when the
    outcome was neither. A round that asks again after `radio_busy` passes the same `done_box` (a list) every time: the
    `tx_done` is seen once, by whichever ask is open when it arrives, and the later asks find it there. Events of
    other kinds (a flood of `rx_frame` while the radio hears a carrier) are skipped one by one."""
    deadline = peer.clock() + REPLY_WINDOW_S
    answer = line = None
    done = done_box[0] if done_box else None
    while (message := peer.receive(max(deadline - peer.clock(), 0))) is not None:
        if message.fields.get("cmd_seq") == seq and message.name in ("rssi", "error"):
            answer = message
            deadline = min(deadline, peer.clock() + LINE_WINDOW_S)
        elif message.name == "log" and LINE.search(str(message.fields.get("text", ""))):
            line = LINE.search(str(message.fields["text"]))
        elif tx_seq is not None and message.name == "tx_done" and message.fields.get("cmd_seq") == tx_seq:
            done = message
            if done_box is not None:
                done_box[:] = [message]
        if answer is not None and (answer.name == "error" or (line is not None and (tx_seq is None or done))):
            break  # an error ends it at once: the `tx_done` of a refused ask is found by the next one
    if answer is None or (answer.name == "error" and answer.fields.get("code") != "radio_busy"):
        case.other += 1
        return None
    if answer.name == "error":
        case.busy += 1
        return "busy"
    if line is None or (tx_seq is not None and done is None):
        case.other += 1  # a reading without its line: the board is not the measuring build
        return None
    t, pass_us, prev_us = (int(g) for g in line.groups())
    after = (t - done.fields["t_main_end_us"]) % WRAP if done is not None else None
    reading = Reading(t, pass_us, prev_us, after, answer.fields["rssi_dbm"])
    case.readings.append(reading)
    return reading


def retune_case(peer, kind, radio, rounds) -> Case:
    case = Case("retune")
    first, second = RADIOS[kind]["freqs"]
    for n in range(rounds):
        here, there = (first, second) if n % 2 == 0 else (second, first)
        peer.request("rx_on", {"radio": radio, "freq_hz": here, "force": False}, "ack")
        peer.pause(RETUNE_SETTLE_S)
        peer.drain(0.01)
        _, seq = send_together(peer, [("rx_on", {"radio": radio, "freq_hz": there, "force": False}),
                                      ("get_rssi", {"radio": radio})])
        collect(peer, case, seq)
    return case


def long_case(peer, kind, radio, rounds) -> Case:
    case = Case("long")
    freq = RADIOS[kind]["freqs"][0]
    for _ in range(rounds):
        peer.request("rx_on", {"radio": radio, "freq_hz": freq, "force": False}, "ack")
        peer.pause(LONG_LISTEN_S)
        peer.drain(0.01)
        collect(peer, case, peer.send("get_rssi", {"radio": radio}))
    return case


def calibrate_tx(peer, kind, radio, freq) -> float:
    """The host time from sending a `tx` to receiving its `tx_done`, in seconds. Exits when none comes."""
    t0 = peer.clock()
    seq = peer.send("tx", tx_fields(kind, radio, freq))
    if peer.wait_for(3.0, lambda m: m.name == "tx_done" and m.fields.get("cmd_seq") == seq) is None:
        sys.exit("rssi_reply: the calibration `tx` was not answered with a `tx_done`")
    return peer.clock() - t0


def send_case(peer, kind, radio, rounds, target_us: int = SEND_TARGET_US) -> Case:
    """Readings asked right after a transmission ends, whatever the host's latency.

    A host cannot time a command to a few hundred µs over USB, and its latency is unknown, so the timing is a feedback
    loop on the board's own clock. Each round sends a `tx` and, `wait_s` later, a `get_rssi`. A `radio_busy` answer says the
    command arrived while the transmission was still on, so the wait grows by a step; a reading says when, on the
    board's clock, it was answered relative to the transmission's end (`tx_done`), and the wait is corrected by the
    difference to `target_us`. The loop therefore homes in on the end of the transmission and the commands that land
    just behind it are the readings the case wants: how many did is printed with the table. A round does not end on
    `radio_busy`: read_after_tx() asks again at once until the port answers a reading, which is the first one the port takes
    after the transmission, so every round gives a reading and the table says how long the port answered `radio_busy`."""
    case = Case("send")
    freq = RADIOS[kind]["freqs"][0]
    peer.request("rx_on", {"radio": radio, "freq_hz": freq, "force": False}, "ack")
    peer.pause(RETUNE_SETTLE_S)
    calibration_s = calibrate_tx(peer, kind, radio, freq)
    wait_s = calibration_s / 2  # the round trip is two latencies and the airtime; the loop does the rest
    for _ in range(rounds):
        peer.drain(0.05)
        tx_seq = peer.send("tx", tx_fields(kind, radio, freq))
        target = peer.clock() + wait_s
        while (left := target - peer.clock()) > 0:
            if left > SPIN_S:
                time.sleep(left - SPIN_S)  # sleep until the last stretch, which is spun for its precision
        outcome = read_after_tx(peer, case, radio, tx_seq)
        if outcome == "busy" or (isinstance(outcome, Reading) and outcome.busy_before > 0):
            wait_s += BUSY_STEP_S  # the first ask came while the transmission was still on: later next time
        elif isinstance(outcome, Reading) and outcome.after_tx_us is not None:
            error_us = outcome.after_tx_us - target_us
            wait_s = max(0.0, wait_s - CORRECTION * error_us / 1e6)
    return case


def read_after_tx(peer, case: Case, radio: int, tx_seq: int, done: conformance.Message | None = None):
    """The first reading the port takes after the transmission `tx_seq`: a `get_rssi`, and after every `radio_busy` answer
    another one at once, until the port answers a reading (at most SEND_BUSY_CAP asks). The reading records how many
    `radio_busy` answers came before it and, as every send reading does, when it was answered against the transmission's
    end. Returns the Reading, the string "busy" when the cap was reached, or None when an ask got no usable answer."""
    done_box: list = [done] if done is not None else []  # a caller that has seen the `tx_done` hands it in
    busy = 0
    while busy < SEND_BUSY_CAP:
        outcome = collect(peer, case, peer.send("get_rssi", {"radio": radio}), tx_seq, done_box)
        if outcome != "busy":
            if isinstance(outcome, Reading):
                outcome.busy_before = busy
            return outcome
        busy += 1
    case.gave_up += 1
    return "busy"


def scan_case(peer, kind, radio, rounds) -> Case:
    """A reading during an `rx_scan` with the shortest allowed dwell over both frequencies."""
    case = Case("scan")
    freqs = list(RADIOS[kind]["freqs"])
    for _ in range(rounds):
        scan = {"radio": radio, "dwell_us": SHORTEST_DWELL_US, "hold_us": 0, "freqs_hz": freqs}
        peer.send("rx_scan", scan)  # acked; only a refusal is an error, which the case would show as no reading
        peer.pause(SCAN_RUN_S)
        peer.drain(0.01)
        collect(peer, case, peer.send("get_rssi", {"radio": radio}))
        peer.request("idle", {"radio": radio}, "ack")
    return case


class Carrier:
    """A carrier on a frequency, from a reference board or from `--ref-cmd`.

    A reference board's carrier is a train of frames that ends by itself after CARRIER_MS, and the board takes one
    transmission at a time: the driver places a carrier asked for while another is on the air after that one's end.
    start() waits for the previous carrier to be over, SEQUENTIAL_SPACING_US after its end, before it asks for the
    next, so that a later round does not hear the earlier one."""

    def __init__(self, args, driver=None):
        self.hook = self.driver = None
        self.free_at_us = 0.0  # the driver's clock: when the board may start the next carrier
        self.shot = None  # the reference driver's shot of the last carrier
        self.started_s = 0.0  # the host clock when a --ref-cmd carrier's start returned
        if driver is not None:
            self.driver = driver
        elif args.ref_cmd:
            self.hook = conformance.CarrierHook(shlex.split(args.ref_cmd))
        self.threshold_dbm = conformance._vector("tx_cca")["cca_threshold_dbm"]
        self.level_dbm = self.threshold_dbm + CARRIER_ABOVE_DB
        if self.driver is not None:
            self.driver.min_lead_us = CARRIER_LEAD_US
            self.driver._ensure_power(self.level_dbm)  # now, so that no power step is left for the way to a carrier

    def start(self, freq_hz: int) -> None:
        """A carrier on `freq_hz`, on the air when this returns."""
        if self.hook:
            self.hook.start(freq_hz)
            self.started_s = time.monotonic()
            return
        self.driver.sleep_us(self.free_at_us - self.driver.now_us())
        end_us = self.driver.carrier(freq_hz, self.level_dbm, CARRIER_MS * 1000)
        self.free_at_us = end_us + self.driver.SEQUENTIAL_SPACING_US
        # The shot just scheduled: sent at once (it is within the dispatch horizon), so in flight, or still pending.
        shots = [s for s in [self.driver._inflight[1] if self.driver._inflight else None, *self.driver._pending] if s]
        self.shot = shots[-1] if shots else None

    def on_air(self, asked_s: float, answered_s: float) -> bool:
        """Whether the carrier of the last start() was on the air for the whole span from `asked_s` to `answered_s` (host
        clock). A reference board's window is the shot's own, taken on the board's clock and moved to the host's with the
        driver's clock estimate after the train is over, when the board's `tx_done` has corrected it: whatever the
        estimate was when the carrier was scheduled, this is where the carrier really was. A `--ref-cmd` carrier is on
        from the return of its `start` until the case calls stop()."""
        if self.hook:
            return asked_s >= self.started_s
        if self.shot is None:
            return False
        self.driver.sleep_us(self.shot.end_us + ON_AIR_SETTLE_US - self.driver.now_us())
        offset_us = self.driver._clock_offset()
        return (self.shot.first_us - offset_us) / 1e6 <= asked_s and answered_s <= (self.shot.end_us - offset_us) / 1e6

    def check(self, case, reading, asked_s: float) -> None:
        """Marks `reading` of a carrier case as taken without the carrier when it was not on the whole time."""
        now_s = self.driver.clock() if self.driver is not None else time.monotonic()
        if isinstance(reading, Reading) and not self.on_air(asked_s, now_s):
            reading.carrier_on = False
            case.no_carrier += 1

    def stop(self) -> None:
        if self.hook:
            self.hook.stop()  # a reference board's carrier ends by itself

    def describe(self) -> str:
        """What the carrier was, for reasoning about its level (a reference board: the driver's own settings)."""
        if self.hook:
            return "carrier: from --ref-cmd; its level at the board is the operator's"
        d = self.driver
        want = max(d.tx_power_range[0], min(d.tx_power_range[1], self.level_dbm + d.path_loss_db))
        frame_us = conformance.air.frame_times(0, len(d.CARRIER_TEMPLATE))[2]
        period_us = frame_us + d.CARRIER_RAMP_US
        return (f"carrier: reference board asked for {want} dBm ({self.level_dbm} dBm wanted at the DUT plus "
                f"--path-loss-db {d.path_loss_db}), the radio's step gave {want + d.power_overshoot_db} dBm; "
                f"{len(d.CARRIER_TEMPLATE)}-byte frames of {frame_us:.0f} µs every {period_us:.0f} µs "
                f"(on the air {100 * frame_us / period_us:.0f} % of the time), for {CARRIER_MS} ms per round. "
                f"The loss between the antennas is the applied power minus the settled median; pass that as "
                f"--path-loss-db to land the carrier {CARRIER_ABOVE_DB} dB above the threshold.")


def settled_carrier_case(peer, kind, radio, rounds, carrier: Carrier) -> Case:
    """The control: the same carrier read on a channel the radio has listened on for a long time (no retune, no send),
    which is what a fresh reading sees whatever the carrier's level at this bench distance."""
    case = Case("settled_carrier", carrier.threshold_dbm)
    freq = RADIOS[kind]["freqs"][0]
    for _ in range(rounds):
        peer.request("rx_on", {"radio": radio, "freq_hz": freq, "force": False}, "ack")
        peer.pause(LONG_LISTEN_S)
        carrier.start(freq)
        # A fixed pause, not a drain: the radio listens on the carrier's frequency and reports every carrier frame as
        # an `rx_frame` event, so the link is never quiet and a drain would last until the carrier ends.
        peer.pause(CARRIER_PAUSE_S)
        asked = time.monotonic()
        carrier.check(case, collect(peer, case, peer.send("get_rssi", {"radio": radio})), asked)
        carrier.stop()
    return case


def driver_state(driver) -> str:
    """What the reference driver was doing, for a failure: its power, lead, clock samples and what it still holds."""
    samples = len(driver._offsets)
    age = driver.clock() - driver._offsets[-1][0] if samples else float("nan")
    return (f"  driver state: power asked {driver._power_want} dBm (overshoot {driver.power_overshoot_db} dB, range "
            f"{driver.tx_power_range}), path loss {driver.path_loss_db} dB, lead {driver.min_lead_us} µs, {samples} clock "
            f"samples (newest {age:.2f} s old), {len(driver._pending)} shot(s) pending, "
            f"{'one in flight' if driver._inflight else 'none in flight'}")


def explain(limit: str) -> str:
    """An AirLimit's text with a refused field named: "out_of_range 8" of a `tx` is its `t_main_start_us`."""
    found = re.search(r"refused a tx: out_of_range (\d+)", limit)
    if found:
        fields = [f["id"] for f in bridle.KSY["types"][bridle.body_types()["tx"]]["seq"]]
        index = int(found.group(1))
        name = fields[index] if index < len(fields) else "?"
        return (f"{limit} (field {index} of `tx` is `{name}`: the reference board found it not 1 ms to 1.1 s ahead, or "
                "its first strobe frame already due; the lead is CARRIER_LEAD_US)")
    return limit


def retune_carrier_case(peer, kind, radio, rounds, carrier: Carrier) -> Case:
    case = Case("retune_carrier", carrier.threshold_dbm)
    first, second = RADIOS[kind]["freqs"]
    for n in range(rounds):
        here, there = (first, second) if n % 2 == 0 else (second, first)
        peer.request("rx_on", {"radio": radio, "freq_hz": here, "force": False}, "ack")
        peer.pause(RETUNE_SETTLE_S)
        carrier.start(there)  # on the air before the command, so the very first reading must see it
        peer.drain(0.01)  # the radio listens on `here`, not on the carrier's frequency, so the link goes quiet
        asked = time.monotonic()
        _, seq = send_together(peer, [("rx_on", {"radio": radio, "freq_hz": there, "force": False}),
                                      ("get_rssi", {"radio": radio})])
        carrier.check(case, collect(peer, case, seq), asked)
        carrier.stop()
    return case


RETUNE_DELAYS_S = (0.0, 0.0005, 0.001, 0.002, 0.005, 0.02)  # retune_delay: the host's waits between reading A and B
PAIR_GAP_DB = 10  # retune_delay: a pair whose readings differ by more had one reading in a gap of the carrier
PAIR_LOW_DB = 2  # retune_delay: a pair whose A is at least this far below B (and within PAIR_GAP_DB) counts as low


def pair_summary(pairs: list[tuple[Reading, Reading]]) -> dict:
    """The settle figure of the retune_delay pairs over every wait, in A - B (reading with the retune minus the one
    after the wait): the pairs within PAIR_GAP_DB, their mean and median, how many read PAIR_LOW_DB to PAIR_GAP_DB
    low, and how many were set apart as a reading in a gap of the carrier (|A - B| above PAIR_GAP_DB)."""
    diffs = [a.level_dbm - b.level_dbm for a, b in pairs]
    kept = [d for d in diffs if abs(d) <= PAIR_GAP_DB]
    return {
        "pairs": len(kept),
        "set_apart": len(diffs) - len(kept),
        "mean_db": statistics.mean(kept) if kept else None,
        "median_db": statistics.median(kept) if kept else None,
        "low": sum(-PAIR_GAP_DB <= d <= -PAIR_LOW_DB for d in kept),
    }


def retune_delay_case(peer, kind, radio, rounds, carrier: Carrier) -> Case:
    """The level against the delay after a retune: reading A in the same write as the `rx_on` that retunes, reading B
    in its own write after a host wait (cycled through RETUNE_DELAYS_S). The carrier is on the new frequency before
    the command, so A and B read the same level once the receiver is settled; a reading taken too early is lower.
    B's delay is the board's own time from A's reply to B's reply (the probe lines), which the host's wait only sets
    roughly."""
    case = Case("retune_delay", carrier.threshold_dbm)
    first, second = RADIOS[kind]["freqs"]
    for n in range(rounds):
        here, there = (first, second) if n % 2 == 0 else (second, first)
        wait_s = RETUNE_DELAYS_S[n % len(RETUNE_DELAYS_S)]
        peer.request("rx_on", {"radio": radio, "freq_hz": here, "force": False}, "ack")
        peer.pause(RETUNE_SETTLE_S)
        carrier.start(there)
        peer.drain(0.01)
        asked = time.monotonic()
        _, seq = send_together(peer, [("rx_on", {"radio": radio, "freq_hz": there, "force": False}),
                                      ("get_rssi", {"radio": radio})])
        a = collect(peer, case, seq)
        peer.pause(wait_s)
        b = collect(peer, case, peer.send("get_rssi", {"radio": radio}))
        if isinstance(a, Reading) and isinstance(b, Reading):
            case.pairs.append((round(wait_s * 1e6), a, b))
            case.readings.remove(b)  # the pair is reported on its own; the readings list keeps A, the retune's reading
        carrier.check(case, a, asked)  # after B: the span checked runs from A's ask to B's answer
        carrier.stop()
    return case


def send_carrier_case(peer, kind, radio, rounds, carrier: Carrier) -> Case:
    case = Case("send_carrier", carrier.threshold_dbm)
    freq = RADIOS[kind]["freqs"][0]
    peer.request("rx_on", {"radio": radio, "freq_hz": freq, "force": False}, "ack")
    for _ in range(rounds):
        carrier.start(freq)
        peer.pause(CARRIER_PAUSE_S)  # fixed, not a drain: the carrier's frames arrive as `rx_frame` events all the time
        tx_seq = peer.send("tx", tx_fields(kind, radio, freq))
        done = peer.wait_for(3.0, lambda m: m.name == "tx_done" and m.fields.get("cmd_seq") == tx_seq)
        if done is None:
            case.other += 1
        else:
            asked = time.monotonic()
            carrier.check(case, read_after_tx(peer, case, radio, tx_seq, done), asked)
        carrier.stop()
    return case


def report(cases: list[Case]) -> int:
    """Print the table and return the largest `prev` of any case (0 when nothing was read)."""
    worst = 0
    for case in cases:
        print(f"{case.name}: {len(case.readings)} readings, {case.busy} busy, {case.other} without a line")
        if case.readings:
            print(f"  pass (from the pass that took the command): {summarize([r.pass_us for r in case.readings])}")
            print(f"  prev (from the pass before it):             {summarize([r.prev_us for r in case.readings])}")
            worst = max(worst, max(r.prev_us for r in case.readings))
        if case.threshold_dbm is not None:
            print(f"  carrier not on the air for the whole reading: {case.no_carrier} (counted apart, not judged)")
        if case.threshold_dbm is not None and any(r.carrier_on for r in case.readings):
            levels = [r.level_dbm for r in case.readings if r.carrier_on]
            print(f"  level (dBm), carrier on: median {statistics.median(levels):.0f}, min {min(levels)}, max {max(levels)}")
            print(f"  below the tx_cca threshold ({case.threshold_dbm} dBm): {case.blind}")
            if case.settled_dbm is not None:
                print(f"  blind against the settled carrier (more than {SETTLED_MARGIN_DB} dB below its median "
                      f"{case.settled_dbm:.0f} dBm): {case.blind_vs_settled}")
        if case.pairs:
            print("  level of reading B (own write, after the host's wait) minus reading A (with the retune), dBm, "
                  "and B's delay on the board's clock (µs), by the host's wait:")
            for wait_us in sorted({w for w, _, _ in case.pairs}):
                # A's carrier check spans both readings (it runs after B), so a pair the carrier did not cover is left out.
                rows = [(a, b) for w, a, b in case.pairs if w == wait_us and a.carrier_on]
                if not rows:
                    print(f"    wait {wait_us:>6} µs: no pair with the carrier on the air for both readings")
                    continue
                gap = statistics.median((b.level_dbm - a.level_dbm) for a, b in rows)
                delay = statistics.median(((b.reply_t - a.reply_t) % WRAP) for a, b in rows)
                print(f"    wait {wait_us:>6} µs: {len(rows):>3} pairs, B - A median {gap:+.0f} dB, "
                      f"B after A median {delay:.0f} µs, A median {statistics.median(a.level_dbm for a, _ in rows):.0f} dBm")
            summary = pair_summary([(a, b) for _, a, b in case.pairs if a.carrier_on])
            if summary["pairs"]:
                print(f"  all waits, A - B over the {summary['pairs']} pairs within {PAIR_GAP_DB} dB: "
                      f"mean {summary['mean_db']:+.2f} dB, median {summary['median_db']:+.1f} dB, "
                      f"{summary['low']} pairs {PAIR_LOW_DB} to {PAIR_GAP_DB} dB low; "
                      f"{summary['set_apart']} pairs set apart (a reading in a gap of the carrier)")
        after_busy = [r.after_tx_us for r in case.readings if r.busy_before > 0 and r.after_tx_us is not None]
        if case.name.startswith("send") and (case.busy or case.gave_up or after_busy):
            print(f"  asked again at once after `radio_busy`: {len(after_busy)} readings followed at least one (the busy "
                  f"answers came before the reading, {case.busy} in all), {case.gave_up} rounds gave up after "
                  f"{SEND_BUSY_CAP} asks")
        if after_busy:
            print(f"  time after the end of the transmission of the readings that followed a `radio_busy` (µs, board clock): "
                  f"{summarize(after_busy)}")
            print("  busy answers before the reading, per such reading: "
                  f"{summarize([r.busy_before for r in case.readings if r.busy_before > 0])}")
        near = [r for r in case.readings if r.after_tx_us is not None and r.after_tx_us < 1000]
        if case.name == "send":
            print(f"  asked within 1 ms after the end of the transmission: {len(near)}"
                  + (f", prev max {max(r.prev_us for r in near)}" if near else ""))
    print(f"measured maximum of prev over every reading: {worst} µs")
    return worst


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="rssi_reply.py", description=__doc__.split("\n\n")[0])
    target = parser.add_mutually_exclusive_group()
    target.add_argument("--port", help="the board's serial port")
    target.add_argument("--exec", nargs=argparse.REMAINDER, dest="exec_argv",
                        help="a program that speaks Bridle on its stdin and stdout; takes the rest of the line")
    parser.add_argument("--baud", type=int, default=bench.benchkit.DEFAULT_BAUD)
    parser.add_argument("--trace", type=Path, help="write the conversation as a trace (spec §12.1)")
    parser.add_argument("--boot-timeout-s", type=float, default=bench.benchkit.BOOT_TIMEOUT_S,
                        help="how long a board gets to answer `ready`, the reference board included (a board that "
                             "re-enumerates over USB needs seconds)")
    parser.add_argument("--no-reset", action="store_true", help="ask `hello` instead of resetting the board")
    parser.add_argument("--radio", choices=sorted(RADIOS), required=True)
    parser.add_argument("--rounds", type=int, default=200, help="readings per case")
    parser.add_argument("--send-target-us", type=int, default=SEND_TARGET_US,
                        help="send: how long after the end of the transmission the loop aims the reply, in µs")
    parser.add_argument("--ref-port", help="802.15.4 radio only: a second board whose radio sends the carrier")
    parser.add_argument("--ref-cmd", help="802.15.4 radio only: a command called as `CMD FREQ_HZ start|stop` that "
                                          "holds a carrier on the air")
    parser.add_argument("--path-loss-db", type=int, default=35, help="--ref-port: the loss between the antennas")
    parser.add_argument("--dry-run", action="store_true", help="print the commands, open nothing")
    args = parser.parse_args(argv[1:])
    if args.dry_run:
        for step in plan(args):
            print(json.dumps(step))
        return 0
    if not (args.port or args.exec_argv):
        parser.error("one of --port, --exec or --dry-run is needed")
    if (args.ref_port or args.ref_cmd) and args.radio != "802154":
        parser.error("a carrier case is for the 802.15.4 radio: the reference board has no gfsk_raw radio")
    if args.ref_port and args.ref_cmd:
        parser.error("--ref-port and --ref-cmd are alternatives")
    conformance.BOOT_TIMEOUT_S = args.boot_timeout_s  # the reference driver's configure() reads it
    driver = None
    if args.ref_port:
        driver = conformance.RefRadioAirDriver(
            conformance.Peer(conformance.SerialLink(args.ref_port, args.baud)), path_loss_db=args.path_loss_db)
        try:
            driver.configure()
        except conformance.AirLimit as limit:
            sys.exit(f"rssi_reply: the reference board on {args.ref_port} cannot be used: {explain(str(limit))}")
    peer = bench.open_peer(args)
    if driver is not None:
        # The runner's own arrangement: whenever the DUT's link is waited on, the reference board's is read too. A
        # board nobody reads for a while hands its events over late, and the driver's clock is built from when it
        # hears them.
        peer.link = conformance.PumpedLink(peer.link, driver)
    try:
        ready = bench.benchkit.boot_ready(peer, not args.no_reset, args.boot_timeout_s)
        print(bench.benchkit.describe_ready(ready))
        radio = set_up(peer, args.radio, ready)
        print(f"measuring the {RADIOS[args.radio]['name']} radio ({radio}), {args.rounds} readings per case")
        cases = [retune_case(peer, args.radio, radio, args.rounds),
                 send_case(peer, args.radio, radio, args.rounds, args.send_target_us),
                 long_case(peer, args.radio, radio, args.rounds),
                 scan_case(peer, args.radio, radio, args.rounds)]
        if args.ref_port or args.ref_cmd:
            carrier = Carrier(args, driver)
            settled = settled_carrier_case(peer, args.radio, radio, args.rounds, carrier)
            cases += [settled, retune_carrier_case(peer, args.radio, radio, args.rounds, carrier),
                      send_carrier_case(peer, args.radio, radio, args.rounds, carrier),
                      retune_delay_case(peer, args.radio, radio, args.rounds, carrier)]
            if settled.readings:
                baseline = statistics.median(r.level_dbm for r in settled.readings if r.carrier_on) \
                    if any(r.carrier_on for r in settled.readings) else None
                for case in cases[-4:]:
                    case.settled_dbm = baseline
            print(carrier.describe())
        report(cases)
    except bench.benchkit.BenchError as failure:
        sys.exit(f"rssi_reply: {failure}")
    except conformance.AirLimit as limit:
        sys.exit(f"rssi_reply: the reference board: {explain(str(limit))}" + (f"\n{driver_state(driver)}" if driver else ""))
    finally:
        if args.trace:
            args.trace.write_text("\n".join(bench.trace_lines(peer.recording)) + "\n")
        peer.link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
