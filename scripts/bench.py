#!/usr/bin/env python3
"""Bench helpers for Kite on hardware: listen on a channel (or scan the three io channels), or send a known
frame or the strobe, and keep the conversation as a trace (spec §12.1) that `bridle-session check` can lint.

    scripts/bench.py listen --port /dev/ttyACM0 [--freq HZ | --scan [--dwell-us US] [--hold-us US]] [--sfd 0x56]
                            [--seconds N] [--log] [--trace FILE]
        Boot Kite, set its 802.15.4 radio up as Home IO Control does (spec vector `set_params_io2g4`),
        with `rx_start` and bad-FCS frames reported, and print every event until Ctrl-C or N seconds.
        Use it to see which frames a VELUX remote (SFD 0x56) or other 2.4 GHz traffic produces. With
        `--scan` the radio runs the idle scan of vector `rx_scan_io2g4_idle` over channels 15, 20 and 25 (the
        vector's dwell and hold, or the ones given) and every event says which channel it came from: that
        shows which channel a remote's EXECUTE uses.
    scripts/bench.py send --port /dev/ttyACM0 (--payload HEX | --strobe) [--freq HZ] [--sfd 0x56]
                           [--cca-threshold DBM] [--repeat N [--pause-ms MS]] [--log] [--trace FILE]
        Boot and set up Kite, then transmit: the payload as one frame, or the wake strobe of vector
        `tx_io2g4_wake_strobe`. Print its `tx_done`. Compare what Kite says with what a second receiver heard:
        the SFD, the FCS, the payload, the counters and the timing. With `--cca-threshold` the
        transmission goes behind the clear-channel check at that level (dBm): a busy channel prints
        the `channel_busy` error with the measured level and no `tx_done`. `--repeat N` sends N times
        without booting again, `--pause-ms` apart, and ends with a count of `tx_done` and `channel_busy`:
        one board repeating the strobe is a foreign train that lasts, the other repeating behind the check
        meets it at many phases.

`--exec CMD...` replaces `--port`: a program that speaks Bridle on its stdin and stdout.
The commands and the framing are the Bridle package's, never written again here; the io-aware
bench commands (a status read, an EXECUTE) are Home IO Control's `scripts/bench/io2g4.py`, because Kite and its
tools know no io frame and hold no crypto.
Dependencies: PyYAML, and pyserial for --port.
"""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

from bridle import benchkit, bridle, conformance

BOOT_TIMEOUT_S = benchkit.BOOT_TIMEOUT_S
DEFAULT_FREQ_HZ = bridle.CH20
TX_DONE_TIMEOUT_S = 5.0
EXAMPLE_PAYLOAD = bridle.EXAMPLE_PSDU
SCAN_ANSWER_TIMEOUT_S = 0.2  # `rx_scan` is answered only when refused

# The helpers other bench scripts (bench868.py) share. They end the run with a message where benchkit raises.
open_peer = benchkit.open_peer
trace_lines = benchkit.trace_lines


def _exit_on(failure: benchkit.BenchError) -> None:
    sys.exit(f"bench: {failure}")


def boot_ready(peer: conformance.Peer, reset: bool = True) -> conformance.Message:
    """Reset the co-processor (or, without `reset`, only ask it `hello`), print what `ready` says and
    return it; exit if none arrives."""
    try:
        ready = benchkit.boot_ready(peer, reset, BOOT_TIMEOUT_S)
    except benchkit.BenchError as failure:
        _exit_on(failure)
    print(benchkit.describe_ready(ready))
    return ready


def boot(peer: conformance.Peer, reset: bool = True) -> dict:
    """`boot_ready()`, and the first 802.15.4 radio's descriptor; exit if there is none."""
    ready = boot_ready(peer, reset)
    try:
        return benchkit.radio_of(ready)
    except benchkit.BenchError as failure:
        _exit_on(failure)


def refuse_on_error(command: str, errors: list[conformance.Message]) -> None:
    """Exit with the reason when `command` was answered with an error."""
    try:
        benchkit.refuse_on_error(command, errors)
    except benchkit.BenchError as failure:
        _exit_on(failure)


def set_up(peer: conformance.Peer, radio: dict, sfd: int, freq_hz: int, listen: bool, log: bool = False) -> None:
    """Configure the radio as Home IO Control does (but with `sfd`), report frame starts and bad-FCS
    frames (and `log` events with `log`) and, when listening, receive."""
    try:
        benchkit.set_up(peer, radio, sfd, freq_hz, listen=listen,
                        event_mask={"rx_start": True, "rx_fcs_bad": True, "log": log})
    except benchkit.BenchError as failure:
        _exit_on(failure)


def channel_of(freq_hz: int) -> int | None:
    """The 802.15.4 channel (11 to 26) of a channel centre in Hz, None for any other frequency."""
    channel, rest = divmod(freq_hz - 2_405_000_000, 5_000_000)
    return channel + 11 if rest == 0 and 11 <= channel + 11 <= 26 else None


def show(message: conformance.Message) -> None:
    """One event as a line: the time, the name, the fields, and for an event on a frequency its channel."""
    channel = channel_of(message.fields.get("freq_hz", 0))
    print(f"{message.at:12.3f}  {message.name}  {message.fields}" + (f"  (channel {channel})" if channel else ""))


def print_events(peer: conformance.Peer, seconds: float) -> None:
    """Print every event until Ctrl-C, or until `seconds` have passed (0: no limit)."""
    deadline = time.monotonic() + seconds if seconds else None
    try:
        while deadline is None or time.monotonic() < deadline:
            benchkit.keep_alive(peer)  # a quiet listen still sends a command often enough to keep the host link
            message = peer.receive(0.2)
            if message is not None and message.name != "stats":  # the answer to the keep-alive
                show(message)
    except KeyboardInterrupt:
        pass


def start_scan(peer: conformance.Peer, radio: dict, dwell_us: int | None, hold_us: int | None) -> dict:
    """Start the idle scan of vector `rx_scan_io2g4_idle` on `radio`, with the dwell and hold given instead of the
    vector's; exit with the reason if the co-processor refuses. Returns the `rx_scan` fields sent."""
    fields = {**conformance._vector("rx_scan_io2g4_idle"), "radio": radio["radio"]}
    fields.update({key: value for key, value in (("dwell_us", dwell_us), ("hold_us", hold_us)) if value is not None})
    seq = peer.send("rx_scan", fields)
    # Only a refusal answers `rx_scan`, and frames may arrive at once: they are shown, not swallowed as `request()` would.
    deadline = peer.clock() + SCAN_ANSWER_TIMEOUT_S
    while (message := peer.receive(max(deadline - peer.clock(), 0))) is not None:
        if message.name == "error" and message.fields.get("cmd_seq") == seq:
            refuse_on_error("rx_scan", [message])
        show(message)
    return fields


def listen(peer: conformance.Peer, radio: dict, args: argparse.Namespace) -> None:
    if args.scan:
        freqs = conformance._vector("rx_scan_io2g4_idle")["freqs_hz"]
        set_up(peer, radio, args.sfd, freqs[0], listen=False, log=args.log)
        scan = start_scan(peer, radio, args.dwell_us, args.hold_us)
        print(f"scanning {', '.join(str(f) for f in scan['freqs_hz'])} Hz with SFD {args.sfd:#04x}, dwell "
              f"{scan['dwell_us']} us, hold {scan['hold_us']} us; Ctrl-C to stop")
    else:
        set_up(peer, radio, args.sfd, args.freq, listen=True, log=args.log)
        print(f"listening on {args.freq} Hz with SFD {args.sfd:#04x}; Ctrl-C to stop")
    print_events(peer, args.seconds)


def send(peer: conformance.Peer, radio: dict, args: argparse.Namespace) -> None:
    set_up(peer, radio, args.sfd, args.freq, listen=False, log=args.log)
    fields = {"radio": radio["radio"], "freq_hz": args.freq, "then_rx": False, "payload": args.payload or EXAMPLE_PAYLOAD}
    if args.cca_threshold is not None:
        fields["cca_threshold_dbm"] = args.cca_threshold
    if args.strobe:
        strobe = conformance._vector("tx_io2g4_wake_strobe")
        fields.update({"strobe": strobe["strobe"], "payload": strobe["payload"]})
    sent = busy = 0
    for attempt in range(args.repeat):
        if attempt:
            time.sleep(args.pause_ms / 1000)
        seq = peer.send("tx", fields)
        # Every command gets exactly one reply (spec §2.2), so the first one naming the tx ends the wait: a
        # `channel_busy` does not wait out the timeout for a tx_done that cannot follow.
        reply = peer.wait_for(TX_DONE_TIMEOUT_S, lambda m: m.fields.get("cmd_seq") == seq)
        if reply is None:
            sys.exit("bench: no tx_done")
        show(reply)
        if reply.name == "tx_done":
            sent += 1
        elif reply.fields.get("code") == "channel_busy" and args.repeat > 1:
            busy += 1
        else:
            sys.exit("bench: no tx_done")
    if args.repeat > 1:
        print(f"{sent} tx_done, {busy} channel_busy of {args.repeat}")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="bench.py", description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("listen", "send"):
        p = sub.add_parser(name)
        benchkit.add_link_arguments(p)
        p.add_argument("--freq", type=int, help="Hz, a channel centre (default channel 20)")
        p.add_argument("--sfd", type=lambda s: int(s, 0), default=0x56, help="start-of-frame delimiter (default 0x56)")
        p.add_argument("--log", action="store_true", help="also report `log` events (a development build sends them all)")
    listen_parser, send_parser = sub.choices["listen"], sub.choices["send"]
    listen_parser.add_argument("--seconds", type=float, default=0.0, help="stop after this long (default: Ctrl-C)")
    listen_parser.add_argument("--scan", action="store_true",
                               help="scan channels 15, 20 and 25 as the idle scan does, instead of listening on --freq")
    listen_parser.add_argument("--dwell-us", type=int, help="with --scan: time on each channel (default: the vector's)")
    listen_parser.add_argument("--hold-us", type=int, help="with --scan: time to stay after a frame (default: the vector's)")
    send_parser.add_argument("--payload", help="PSDU without FCS, hex (default: the spec's example)")
    send_parser.add_argument("--strobe", action="store_true", help="the wake strobe of the spec's long train")
    send_parser.add_argument("--cca-threshold", type=int, metavar="DBM",
                             help="transmit behind the clear-channel check: a level at or above DBM is busy")
    send_parser.add_argument("--repeat", type=int, default=1, metavar="N",
                             help="send N times without booting again; a channel_busy is counted, not an error")
    send_parser.add_argument("--pause-ms", type=int, default=0, metavar="MS", help="with --repeat: pause between sends")
    args = parser.parse_args(argv[1:])
    if args.command == "listen" and not args.scan and (args.dwell_us is not None or args.hold_us is not None):
        parser.error("--dwell-us and --hold-us need --scan")
    if args.command == "listen" and args.scan and args.freq is not None:
        parser.error("--scan visits channels 15, 20 and 25; --freq names one channel")
    args.freq = DEFAULT_FREQ_HZ if args.freq is None else args.freq
    peer = open_peer(args)
    try:
        radio = boot(peer, not args.no_reset)
        (listen if args.command == "listen" else send)(peer, radio, args)
    finally:
        if args.trace:
            benchkit.write_trace(args.trace, peer.recording)
        peer.link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
