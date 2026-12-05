# ADR 0019: The release carries the loader, and an update over the wires assumes no CRC check

**Status:** Accepted, amends [ADR 0018](0018-the-loader-serves-the-update-messages-and-never-hangs.md) (the loader reports a version of its own) · **Recorded:** 2026-12

## Context

A board runs the loader of [ADR 0017](0017-the-loader-and-the-application-share-a-fixed-flash-layout.md) in front of Kite, and a host can replace Kite
over the UART (spec §3.3). Three things follow for what Kite ships.

**Two files.** The first install must put the loader and Kite on a board through its bootloader; the update over the wires
sends Kite alone, behind the image header of spec §3.3 (board, version, protocol, length, SHA-256, a reserved signature
field). A release that holds only an application UF2 leaves a board in the loader with no valid application.

**The bootloader's CRC.** The Adafruit UF2 bootloader keeps a settings record. At every start `bootloader_app_is_valid()`
(`lib/sdk11/components/libraries/bootloader_dfu/bootloader.c` of Adafruit_nRF52_Bootloader) computes a CRC-16 over
`bank_0_size` bytes from the application start and compares it with the record, but only when the record's CRC is not 0
(releases 0.5.0 to 0.11.0 have this rule). The loader rewrites that area, so a bootloader that stored a CRC would find the
image changed at the first start after an update over the wires and stay in its update mode, and only a new install over USB
would repair the board. In every release read (0.5.0, 0.6.1, 0.6.2, 0.7.0, 0.8.0, 0.9.2, 0.11.0) the serial update stores
none: `dfu_single_bank.c` sets `m_image_crc` to 0 in `dfu_init()` and never assigns it, and `dfu_activate_app()` passes it as
the application's CRC; 0.11.0's optional `dfu_dual_bank.c` (built only with `DUALBANK_FW=1`) does the same. The UF2 write
(`src/usb/msc_uf2.c`) starts from a zeroed status and stores 0 as well. So the check is off on the supported boards. The XIAO
boards ship a Seeed bootloader derived from the same code.

**The loader's version.** The loader cannot be updated over the wires, so the `fw_version` of its `ready` is a fact about
the code on the board, not about the Kite release that installed it.

## Decision

- **A release has two files per board, made from one build of the application.** `kite-<version>-<board>.uf2` installs the
  loader, the state record of the application and the application; `kite-<version>-<board>.image` is the same application
  behind the Bridle image header (`board` is the name the loader's `ready` reports). The image's SHA-256 is the one in the
  UF2's record. `SHA256SUMS` covers both, and the notes say what each is for. `make release-files` builds them from the
  loader and application builds of `make build-all`.
- **The developer upload stays the serial update.** `make upload` sends the combined image by the bootloader's serial update,
  which leaves the board able to take an update over the wires. `make upload-uf2 UF2_DRIVE=<drive>` copies the combined UF2
  to a mounted bootloader drive and waits for the board to restart; it is the route a release installs by. The double-tap
  that opens the drive stays a gesture.
- **An update over the wires assumes a bootloader that does not check the application's CRC.** Every supported bootloader
  meets this (above), and Kite neither checks nor works around it: `enter_loader` is offered on every build behind the loader.
  The precondition is stated in the user and developer documentation.
- **The loader's `fw_version` is its own.** It is one constant in `loader/loader_version.h`, a plain semantic version starting at
  1.0.0 and raised only when the loader's code changes. A script test holds the pair (version, hash of the loader's sources
  and layout), so a changed loader with the old version fails with a message that says to bump it.

## Consequences

- A user installs by UF2 once; every later update can go over the wires.
- A bootloader that stored a CRC would leave a board unable to start after an update over the wires, and only a new install
  over USB would repair it. No such bootloader is known; if one appears, this record is amended.
- The loader's version stays the same across Kite releases, and a loader change is visible in the diff of the version file and
  the test's pair. The loader's binary no longer depends on the git version of the build.

## Considered options

- **Refuse at update time (a check in the loader or the host).** The loader cannot read more than a settings page and could
  only refuse after the host had entered it; a board that is already in the loader cannot be sent back to a state that was
  never wrong. Rejected for the same reason as the guard below.
- **A guard in the application: leave `loader_entry` out of the capabilities when the bootloader's settings hold a CRC.**
  Rejected. No known bootloader stores a CRC, so the guard would protect against a case that has not been seen, and it
  would know only Adafruit's record layout and settings address, which another bootloader derived from it may change. A
  check that cannot be tested against a real bootloader is worse than a stated precondition.
- **Clear the CRC from the application.** Rewriting the bootloader's settings page from Kite or the loader takes control of
  a record that belongs to the bootloader, and an interrupted rewrite could leave the board without a valid application.
  Rejected; the application only reads.
- **The loader reports the version of the build.** Two boards with the same loader would report different versions, and a
  reader could not tell whether the loader's code changed. Rejected.
