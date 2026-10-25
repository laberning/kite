#!/usr/bin/env python3
"""Replay recorded host sessions (tests/corpus/sessions/, `bridle-session` recordings) into the
simulator: every command the host sent goes to `kite-sim` in order, and what the simulator
answers must match what the recording's co-processor answered.

    scripts/session_replay.py [--sim BIN] [--dry-run] [FILE...]

A recording whose protocol version the host rule (spec §10.2, `bridle.version_accepted`) refuses is not played:
it is reported as `SKIPPED` by name, with the reason, and the run prints how many it skipped, so a release gate
that must have none can fail on the count. Migrate such a recording with `bridle-session migrate`.

A recording from a test of Home IO Control's driver names its radios by index in the fake
co-processor it ran against (one `gfsk_raw` radio as radio 0); the simulator is the dual-band
board, so a command's `radio` is mapped to the simulator's radio with the same profile. Compared per
command: the kind of every reply (`params_ack`, `tx_done`, `error`, ...) and, for `params_ack`, the
applied values. Events that carry no `cmd_seq` (`rx`, `frame_start`) depend on the air, which a
replay does not feed, and are not compared. `--dry-run` prints the commands a replay would send and
opens nothing. Dependency: PyYAML.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
import yaml
from bridle import air, bridle, conformance

DEFAULT_SIM = ROOT / "build" / "sim" / "kite-sim"
DEFAULT_SESSIONS = sorted((ROOT / "tests" / "corpus" / "sessions").glob("*.yaml"))
REPLY_TIMEOUT_S = 2.0  # simulated time: the longest air time of a recorded transmission is about 0.5 s


def host_commands(recording: dict) -> list[dict]:
    """The commands the host sent, in order."""
    return [m for m in recording["messages"] if m["dir"] == "host_to_coproc"]


def profile_of(radios: list[dict], index: int) -> str:
    """The name of the one profile radio `index` of `radios` offers."""
    radio = next(r for r in radios if r["radio"] == index)
    return next(name for name, on in radio["profiles"].items() if on)


def radio_map(recorded: list[dict], simulated: list[dict]) -> dict[int, int]:
    """Recorded radio index -> the simulator's radio index with the same profile."""
    out = {}
    for radio in recorded:
        name = profile_of(recorded, radio["radio"])
        match = [r["radio"] for r in simulated if r["profiles"].get(name)]
        if not match:
            raise ValueError(f"the simulator has no {name} radio")
        out[radio["radio"]] = match[0]
    return out


def remapped(command: dict, mapping: dict[int, int]) -> dict:
    """The command's fields with `radio` pointing at the simulator's radio (device-wide scope stays)."""
    fields = dict(command["fields"])
    if "radio" in fields and fields["radio"] in mapping:
        fields["radio"] = mapping[fields["radio"]]
    return fields


def expected_replies(recording: dict, command: dict) -> list[dict]:
    """The recording's answers to `command`: the co-processor messages with its `cmd_seq`."""
    return [m for m in recording["messages"]
            if m["dir"] == "coproc_to_host" and m.get("fields", {}).get("cmd_seq") == command["seq"]
            and m["msg_type"] != "ready"]


def applied_values(message: dict) -> dict:
    return {p["id"]: p["value"] for p in message["fields"].get("applied", [])}


def compare(command: dict, expected: list[dict], got: list[conformance.Message]) -> list[str]:
    """What differs between the recorded answers and the simulator's, as readable lines."""
    problems = []
    want, have = [m["msg_type"] for m in expected], [m.name for m in got]
    if sorted(want) != sorted(have):
        problems.append(f"{command['msg_type']} (seq {command['seq']}): answered {have}, recorded {want}")
        return problems
    for message in expected:
        if message["msg_type"] != "params_ack":
            continue
        ours = applied_values({"fields": next(m.fields for m in got if m.name == "params_ack")})
        if ours != applied_values(message):
            problems.append(f"params_ack to seq {command['seq']}: applied {ours}, recorded {applied_values(message)}")
    return problems


def refused_by_version(recording: dict) -> str | None:
    """Why the host rule of spec §10.2 refuses to play @p recording (encoded in `protocol`), or None when it plays."""
    major, minor = (int(part) for part in str(recording["protocol"]).split("."))
    if bridle.version_accepted((bridle.PROTO_MAJOR, bridle.PROTO_MINOR), (major, minor)):
        return None
    return f"recorded at protocol {major}.{minor}, the host speaks {bridle.PROTO_VERSION}"


def replay(path: Path, sim_argv: list[str]) -> list[str]:
    recording = yaml.safe_load(path.read_text())
    session = air.SimSession(sim_argv)
    try:
        peer = conformance.Peer(conformance.SimLink(session, 0))
        ready = peer.wait_for(1.0, lambda m: m.name == "ready")
        if ready is None:
            peer.send("hello", {})
            ready = peer.wait_for(REPLY_TIMEOUT_S, lambda m: m.name == "ready")
        if ready is None:
            return [f"{path.name}: the simulator sent no ready"]
        simulated = [i["value"] for i in ready.fields["info"] if i["id"] == "radio"]
        mapping = radio_map(recording["header"]["radios"], simulated)
        problems = []
        for command in host_commands(recording):
            peer.drain(0.0)
            seq = peer.send(command["msg_type"], remapped(command, mapping), command["seq"])
            expected = expected_replies(recording, command)
            got = []
            deadline = peer.clock() + REPLY_TIMEOUT_S
            while len(got) < len(expected) and (m := peer.receive(max(deadline - peer.clock(), 0))) is not None:
                if m.fields.get("cmd_seq") == seq:
                    got.append(m)
            problems += [f"{path.name}: {p}" for p in compare(command, expected, got)]
        return problems
    finally:
        session.close()


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="session_replay.py", description=__doc__.split("\n\n")[0])
    parser.add_argument("files", nargs="*", type=Path)
    parser.add_argument("--sim", type=Path, default=DEFAULT_SIM)
    parser.add_argument("--dry-run", action="store_true", help="print the commands, open nothing")
    args = parser.parse_args(argv[1:])
    files = args.files or DEFAULT_SESSIONS
    if args.dry_run:
        for path in files:
            recording = yaml.safe_load(path.read_text())
            for command in host_commands(recording):
                print(json.dumps({"file": path.name, "msg": command["msg_type"], "seq": command["seq"]}))
        return 0
    problems, skipped = [], []
    for path in files:
        reason = refused_by_version(yaml.safe_load(path.read_text()))
        if reason is not None:
            print(f"{path.name}: SKIPPED ({reason})")
            skipped.append(path.name)
            continue
        found = replay(path, [str(args.sim)])
        print(f"{path.name}: {'OK' if not found else 'FAIL'}")
        problems += found
    print(f"skipped: {len(skipped)}" + (f" ({', '.join(skipped)})" if skipped else ""))
    for problem in problems:
        print(problem, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
