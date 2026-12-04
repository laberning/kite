"""The loader's state record in its flash form (loader/state_record.h), for the tools that install an application.

A board's loader starts an application only when its state page holds a complete record of it. A UF2 that installs
the loader and an application together therefore carries that record too (`scripts/combined_uf2.py`), or the board
would come up in loader mode with an application it takes for invalid. The layout is the one of
`loader/state_record.cpp`; `tests/loader/state_record_test.cpp` and `scripts/state_record_test.py` hold the same
golden bytes, so the two cannot drift apart unseen.
"""

import struct

#: First word of a record, "KLDR", and the version of its layout.
MAGIC = 0x52444C4B
LAYOUT_VERSION = 1
#: The last word of a record: it is written after every other word, so a record without it was not finished.
COMMIT = 0xC0DE600D
#: Bytes of a record, and of the fields the checksum covers (everything before the checksum word).
RECORD_BYTES = 88
CHECKED_BYTES = RECORD_BYTES - 8
VERSION_BYTES = 32


def crc16_kermit(data):
    """CRC-16/KERMIT (initial value 0, reflected polynomial 0x8408), the codec's checksum that the record carries. Written
    out here so the tool needs nothing but Python (PlatformIO runs it); the golden record below ties it to the loader's."""
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return crc


def encode_record(body_bytes, proto_major, proto_minor, version, sha256):
    """The 88 bytes of the record for an application of @p body_bytes bytes, reporting protocol
    @p proto_major.@p proto_minor and firmware version @p version (ASCII, at most 32 bytes), whose SHA-256 is
    @p sha256 (32 bytes)."""
    version = version.encode("ascii")
    if len(version) > VERSION_BYTES:
        raise ValueError(f"the firmware version is {len(version)} bytes; the record keeps {VERSION_BYTES}")
    if len(sha256) != 32:
        raise ValueError("a SHA-256 is 32 bytes")
    fixed = struct.pack("<IIIBBBB32s32s", MAGIC, LAYOUT_VERSION, body_bytes, proto_major, proto_minor, len(version), 0,
                        sha256, version.ljust(VERSION_BYTES, b"\0"))
    assert len(fixed) == CHECKED_BYTES
    return fixed + struct.pack("<II", crc16_kermit(fixed), COMMIT)
