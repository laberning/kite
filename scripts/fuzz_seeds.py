#!/usr/bin/env python3
"""Writes seed files for a libFuzzer target from the Bridle release's vectors.yaml: `fuzz_seeds.py OUTDIR [FORMAT]`.

FORMAT `codec` (default): every wire frame of every vector, valid and invalid, as one file.
FORMAT `dispatcher`: the input format of tests/fuzz/fuzz_dispatcher.cpp, records `op len payload`. A
valid command of the host becomes a record `6` (a command the harness frames, so its CRC is right):
its msg_type and body. Every other vector, invalid frames included, becomes a record `0` (the wire bytes
as they come on link 0), cut to 255 bytes. On top come a few scripts that drive the `gfsk_raw` radio the
way the scenarios do (a setup, a listen, a frame, time), so the fuzzer starts inside that code. Needs
PyYAML."""

import sys
from pathlib import Path

import yaml

# The reference codec: message types come from the .ksy, not from here.
from bridle import bridle

REPO_ROOT = Path(__file__).resolve().parent.parent

OP_LINK0_BYTES = 0
OP_TIME = 2  # let time pass, in units of 16 µs
OP_AIR = 3  # a frame on the air
OP_COMMAND = 6  # link 0, framed by the harness
MAX_RECORD = 255
GFSK_RADIO = 1  # the gfsk_raw radio of the dual-band device
AIR_GFSK_FLAG = 0x20  # bit 5 of an air record's first byte: the frame is gfsk_raw


def record(op: int, payload: bytes) -> bytes:
    payload = payload[:MAX_RECORD]
    return bytes([op, len(payload)]) + payload


def dispatcher_seed(vec: dict) -> bytes:
    if vec["valid"] and vec["direction"] == "host_to_coproc":
        decoded = bytes.fromhex(vec["decoded_hex"])  # msg_type, seq, body, crc
        return record(OP_COMMAND, decoded[:1] + decoded[2:-2])
    return record(OP_LINK0_BYTES, bytes.fromhex(vec["wire_hex"]))


def gfsk_air(channel: int, preamble_units: int, with_sync: bool, payload: bytes) -> bytes:
    """An air record for a `gfsk_raw` frame: channel index (0..2 are the io 868 MHz channels), start offset 0,
    a preamble of 1 + 4 · `preamble_units` bytes, whether the sync word follows, and the payload."""
    return record(OP_AIR, bytes([AIR_GFSK_FLAG | channel, 0, preamble_units, int(with_sync)]) + payload)


def advance(units_of_16_us: int) -> bytes:
    return record(OP_TIME, units_of_16_us.to_bytes(2, "little"))


def gfsk_scripts(vectors: list[dict]) -> dict[str, bytes]:
    """Seeds that set up the gfsk_raw radio from the spec's vectors and then listen, scan, send or meet a preamble
    with no sync word, so the fuzzer's first mutations land in the new profile."""
    host = {v["name"]: bytes.fromhex(v["decoded_hex"]) for v in vectors
            if v["valid"] and v["direction"] == "host_to_coproc"}

    def command(name: str) -> bytes:
        decoded = host[name]  # msg_type, seq, body, crc
        return record(OP_COMMAND, decoded[:1] + decoded[2:-2])

    rx_on = command("rx_on_force")  # radio 1 on 868.95 MHz
    setup = command("set_params_io868")
    payload = bytes(range(0xA0, 0xA0 + 48))
    long_wait = advance(0xFFFF)  # about a second
    return {
        "gfsk_listen_and_receive": setup + rx_on + gfsk_air(1, 2, True, payload) + advance(2000),
        "gfsk_preamble_without_sync": setup + rx_on + gfsk_air(1, 40, False, b"") + long_wait,
        "gfsk_scan": command("set_params_io868") + command("rx_scan_io868_idle") + gfsk_air(0, 255, True, payload) +
                     advance(0xFFFF) + gfsk_air(2, 255, True, payload) + advance(0xFFFF),
        "gfsk_tx_long_preamble": setup + command("tx_io868_long_preamble") + long_wait,
    }


def main() -> int:
    out = Path(sys.argv[1])
    fmt = sys.argv[2] if len(sys.argv) > 2 else "codec"
    if fmt not in ("codec", "dispatcher"):
        print(f"fuzz_seeds.py: unknown format {fmt!r}", file=sys.stderr)
        return 2
    out.mkdir(parents=True, exist_ok=True)
    vectors = yaml.safe_load(bridle.data_path("vectors.yaml").read_text())["vectors"]
    for vec in vectors:
        seed = bytes.fromhex(vec["wire_hex"]) if fmt == "codec" else dispatcher_seed(vec)
        (out / vec["name"]).write_bytes(seed)
    extra = gfsk_scripts(vectors) if fmt == "dispatcher" else {}
    for name, seed in extra.items():
        (out / name).write_bytes(seed)
    print(f"fuzz_seeds.py: {len(vectors)} {fmt} seeds in {out}" + (f", {len(extra)} gfsk scripts" if extra else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
