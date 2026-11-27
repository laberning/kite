#!/usr/bin/env python3
"""Self-test of scripts/check-include-graph.py: each rule catches its violation, and what the rules
allow passes. Run via `make include-graph`."""

from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

_spec = importlib.util.spec_from_file_location("check_include_graph",
                                               Path(__file__).resolve().parent / "check-include-graph.py")
graph = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(graph)

CASES = [
    # (path, include line, violates)
    ("src/core/codec/cobs.cpp", '#include "core/codec/cobs.h"', False),
    ("src/core/codec/messages.h", '#include "bridle_protocol.h"', False),
    ("src/core/kite_core.cpp", '#include "hal/radio_hal.h"', False),
    ("src/core/kite_core.cpp", "#include <cstdint>", False),
    ("src/core/kite_core.cpp", "#include <Arduino.h>", True),
    ("src/core/kite_core.cpp", '#include "ports/nrf52840/radio.h"', True),
    ("src/core/kite_core.cpp", "#include <nrfx_timer.h>", True),
    ("src/core/kite_core.cpp", '#include "models/nrf52840_802154.h"', True),
    ("src/core/kite_core.cpp", "#include <chrono>", True),
    ("src/core/kite_core.cpp", "#include <thread>", True),
    ("src/core/kite_core.cpp", "#include <cassert>", False),
    ("src/core/byte_ring.h", "#include <atomic>", False),
    ("src/ports/nrf52840/uarte_link.h", '#include "core/byte_ring.h"', False),
    ("src/ports/nrf52840/uarte_link.cpp", "#include <Arduino.h>", False),
    ("src/hal/radio_hal.h", '#include "hal/core_events.h"', False),
    ("src/hal/radio_hal.h", '#include "bridle_protocol.h"', False),
    ("src/hal/radio_hal.h", "#include <cstdint>", False),
    ("src/hal/radio_hal.h", '#include "core/time.h"', True),
    ("src/hal/radio_hal.h", '#include "models/nrf52840_802154.h"', True),
    ("src/hal/platform_hal.h", "#include <Arduino.h>", True),
    ("src/models/nrf52840_802154.h", '#include "hal/radio_hal.h"', False),
    ("src/models/nrf52840_802154.cpp", '#include "core/profile_802154.h"', False),
    ("src/models/nrf52840_802154.cpp", '#include "ports/nrf52840/radio.h"', True),
    ("src/models/nrf52840_802154.cpp", "#include <nrfx.h>", True),
    ("src/ports/sx1262/radio_sx1262.cpp", '#include "hal/spi_bus.h"', False),
    ("src/ports/sx1262/radio_sx1262.cpp", '#include "models/sx1262_gfsk.h"', False),
    ("src/ports/sx1262/radio_sx1262.cpp", '#include "core/critical_section.h"', False),
    ("src/ports/sx1262/radio_sx1262.cpp", '#include "ports/nrf52840/spim_bus.h"', True),
    ("src/ports/nrf52840/spim_bus.cpp", '#include "ports/sx1262/radio_sx1262.h"', True),
    ("src/ports/nrf52840/spim_bus.cpp", '#include "hal/spi_bus.h"', False),
    ("sim/sim_gfsk_radio.cpp", '#include "ports/sx1262/radio_sx1262.h"', True),
    ("src/hal/spi_bus.h", '#include "models/sx1262_gfsk.h"', True),
    ("sim/sim_radio.cpp", '#include "models/nrf52840_802154.h"', False),
    ("src/ports/nrf52840/radio.cpp", '#include "models/nrf52840_802154.h"', False),
    ("src/ports/nrf52840/radio.cpp", '#include "hal/radio_hal.h"', False),
    ("src/ports/nrf52840/radio.cpp", '#include "ports/sx1262/sx1262.h"', True),
    ("src/boards/itsybitsy_nrf52840.h", "#include <cstdint>", False),
    ("src/boards/itsybitsy_nrf52840.h", '#include "ports/nrf52840/radio.h"', True),
    ("sim/sim_radio.cpp", '#include "hal/radio_hal.h"', False),
    ("sim/sim_radio.cpp", '#include "ports/nrf52840/radio.h"', True),
    ("src/main.cpp", '#include "ports/nrf52840/radio.h"', False),
]


def main() -> int:
    failures = [f"{path}: {line} -> expected {'a violation' if bad else 'no violation'}"
                for path, line, bad in CASES if bool(graph.violations(path, line + "\n")) != bad]
    for f in failures:
        print(f"check_include_graph_test: {f}", file=sys.stderr)
    if failures:
        return 1
    print(f"check_include_graph_test: OK ({len(CASES)} cases)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
