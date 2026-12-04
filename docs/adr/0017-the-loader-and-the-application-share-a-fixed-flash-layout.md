# ADR 0017: The loader and the application share a fixed flash layout

**Status:** Accepted · **Recorded:** 2026-12

## Context

The loader ([ADR 0018](0018-the-loader-serves-the-update-messages-and-never-hangs.md)) sits between the boards' UF2
bootloader and the application, and it can never be replaced over the link: only a UF2 over USB writes it. Where it
sits, how much flash it keeps and where the application starts are therefore fixed for ever by the first release that
carries it, and a release must not mix layouts.

The Adafruit UF2 bootloader starts the application at the first byte behind the SoftDevice: `0x26000` with S140 6.1.1
(ItsyBitsy, Feather) and `0x27000` with S140 7.3.0 (both XIAO boards), and the application area of the Arduino core's
linker scripts ends at `0xED000` (the core's user data area follows, then the bootloader at `0xF4000`). After a UF2 install it does not check a CRC of the application. A loader at the
application start hands over to an application behind it by storing the application's vector table with
`sd_softdevice_vector_table_base_set()` and jumping; with S140 7.3.0 this was run on the XIAO, and Kite behind a loader
passed the USB link checks and the air checks there. S140 6.1.1 has the same call; the hand-over on the ItsyBitsy and the
Feather is built and has not been run.

To ask for the loader across a reset the application needs a register that survives a soft reset and that nothing in
front of the loader uses. The nRF52840 has two retained registers. The bootloader's source (Adafruit nRF52 bootloader,
the tags 0.5.0, 0.6.2, 0.7.0, 0.8.0, 0.9.1 and 0.9.2, `src/main.c` and the rest of `src/`) reads and clears
`POWER->GPREGRET` for its own entry magics ("go to UF2", "go to serial", "OTA", "skip") and never names `GPREGRET2`; the SoftDevice API
headers only describe the register. The Adafruit Arduino core writes `GPREGRET` too (`enterUf2Dfu()`).

## Decision

**Flash, from the end of the SoftDevice, on every board:**

| Area | S140 6.1.1 (ItsyBitsy, Feather) | S140 7.3.0 (both XIAO boards) | Size |
|---|---|---|---|
| Loader (and its vector table) | `0x26000` | `0x27000` | 32 KB reserved |
| State page | `0x2E000` | `0x2F000` | one 4 KB page |
| Application | `0x2F000` | `0x30000` | to `0xED000` |

- **The numbers are written once**, as constants in `loader/layout.h`. The loader's code, the host tests and the build
  read them there: the build gives them to the linker as symbols (`scripts/pio_layout.py`), so the linker scripts carry
  no address and the loader's and the application's images cannot disagree. Every application environment is linked
  behind the loader.
- **The reserve is 32 KB.** The rule: keep 32 KB while the measured loader is at most 16 KB, otherwise take the
  4 KB step that leaves at least twice its size. The measured loaders are 7 148 (ItsyBitsy), 7 144 (XIAO), 7 152 (XIAO
  with the Wio-SX1262) and 7 148 bytes (Feather), about 22 % of the reserve. `make loader-size` prints the sizes against
  the reserve and fails when a loader is over half of it, so the loader can grow to 16 KB without anyone deciding the
  layout again, and not further.
- **The state page** is one flash page, right behind the loader's reserve, and holds only the record of the valid
  application (written by the loader, or by the install tool for the first image).
- **The application asks for the loader through `POWER->GPREGRET2`**, value `0x4C`. The loader reads and clears it
  before anything else. `GPREGRET` stays the bootloader's.
- **A build behind the loader reports device capability `loader_entry`**; a build that is not linked behind one does not.

## Consequences

- A loader defect is repaired by a UF2 over USB only. The 32 KB reserve means a loader several times today's size fits
  without moving the application.
- The application area is 774 KB (XIAO) or 778 KB (ItsyBitsy, Feather); Kite is 92 to 101 KB.
- The `.uf2` of an application environment alone covers only the application, so it starts only on a board that already
  has the loader. A first install is the combined UF2 that `make loader-uf2` writes: loader, application and the state
  record of that application in one file, so the board starts Kite at the first boot.
- The bootloader's source is read at its tags, not on the boards: a board with a bootloader that uses `GPREGRET2`
  would lose the request, and `enter_loader` would then start the application again. Whether the request reaches the
  loader on each board is a bench check.
- The loader starts an application only when its bytes hash to the state record at every boot (ADR 0018), so an
  image written without its record never starts. Every install therefore writes all three areas: the combined UF2
  (`make loader-uf2`) and the serial DFU package of `make upload`, which holds the loader, the state record and the
  application as one image from the loader's start (`scripts/pio_combined_dfu.py`, `--sd-req` of the board's
  SoftDevice). An application on its own is not uploaded.
