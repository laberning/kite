# Contributing to Kite

Kite follows the habits of [Home IO Control](https://github.com/laberning/home_io_control), so whoever
knows one repository can work in the other.

- Run `make check` before opening a pull request: lint, the host tests (plain and under
  ASan/UBSan) and the firmware build for every board. `make format` formats the C++ sources.
- Every C++ file starts with `@file`, `@brief` and an `@ingroup` from
  [`src/doxygen_groups.h`](src/doxygen_groups.h). Every class, struct, enum, public function and
  struct field carries a `///` comment: what it is, its unit and range, and why it is shaped that
  way. Comments explain why, and describe the current design rather than its history.
- The generated Bridle headers (`src/bridle/`, `tests/bridle/`) and `BRIDLE_VERSION` are never edited here. A
  protocol change goes to [Bridle](https://github.com/laberning/bridle) first; `scripts/bridle-update.sh`
  then brings the new release in as one reviewable commit.
- Commit messages follow Conventional Commits (`feat:`, `fix:`, `docs:`, …).
- A decision that shapes the code gets a record in the [Architecture Decision Records](docs/adr/README.md).
