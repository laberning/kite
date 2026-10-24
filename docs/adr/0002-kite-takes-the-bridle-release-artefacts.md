# ADR 0002: Kite takes the Bridle release artefacts

**Status:** Accepted · **Recorded:** 2026-10

## Context

The Bridle protocol is specified and released from its own repository, [laberning/bridle](https://github.com/laberning/bridle) ([specification](https://github.com/laberning/bridle/blob/bridle-v0.5.0/README.md)): prose, byte
layout, vectors, scenarios, tools, and per release the generated C++ headers and a Python wheel. Kite implements
the protocol and must test against exactly the published bytes, and a protocol change has to reach Kite without
being edited twice.

## Options considered

- **A git submodule or a copy of the specification source.** Exact, but it brings the whole source package, the
  generator and its toolchain into Kite, and a build step that runs the generator.
- **Generating the headers in every build.** Needs Python and PyYAML inside PlatformIO and the host build.
- **The release's generated headers, committed, and its wheel, pinned** (chosen).

## Decision

- `scripts/bridle-update.sh` takes a release: the headers go to `src/bridle/` and `tests/bridle/`, `BRIDLE_VERSION`
  records the tag, the protocol version, the commit and the hash of every file, and the release's wheel is pinned by URL and SHA-256 in
  `scripts/requirements-dev.txt`. Every file is checked against the release's `SHA256SUMS` first. The update is
  one reviewable commit.
- The headers are generated and never edited in Kite. `make bridle-check` recomputes their hashes and the wheel pin
  against `BRIDLE_VERSION` and compares its protocol with the header's, and the formatter and clang-tidy leave them alone.
- The conformance runner, the session tools and the bench scripts come from the wheel, installed into a venv under
  `build/tools/`. Kite needs neither Java nor the Kaitai compiler.
- A nightly job warns when Bridle has published a newer protocol version (a newer patch release of the same protocol
  is a notice only); it never fails, because the firmware may follow a
  protocol change a little later.

## Consequences

- A firmware branch stays on the protocol version it was built for, whatever Bridle does later.
- The headers are a second copy of generated code in Git history, deliberately: they are what the firmware was
  tested against.
- Building the firmware needs no network and none of the Bridle tools; running the tests, the conformance run and the bench tools
  needs the pinned wheel.
