# === Makefile for Kite =========================================================
# The same targets and habits as Home IO Control: `make check` before presenting a change,
# `make format` before committing. The host-build block below is copied from
# Home IO Control's Makefile and may diverge where the firmware needs it.
.DEFAULT_GOAL := check


# === Bridle release ===========================================================
# The generated C++ headers of one Bridle release are committed (src/bridle/, tests/bridle/) and named by
# BRIDLE_VERSION; scripts/bridle-update.sh is the only thing that writes them. The Python tools (bench
# scripts, conformance runner, session tools) come from the release's wheel, pinned in
# scripts/requirements-dev.txt, into a venv under build/tools/. For a local Bridle build,
# BRIDLE_WHEEL=<path of the wheel from the Bridle checkout's `make release`> installs the same file (the hash
# must equal BRIDLE_VERSION's); without it, the sibling checkout's ../bridle/dist/ is used when its wheel is that file.
TOOLS_VENV := build/tools/venv
PY := $(TOOLS_VENV)/bin/python
BRIDLE_WHEEL ?=

$(TOOLS_VENV)/.stamp: scripts/requirements-dev.txt BRIDLE_VERSION
	@rm -rf $(TOOLS_VENV) && python3 -m venv $(TOOLS_VENV)
	@want=$$(sed -n 's/^wheel_sha256=//p' BRIDLE_VERSION); wheel="$(BRIDLE_WHEEL)"; \
	if [ -n "$$wheel" ]; then \
	  [ "$$(sha256sum "$$wheel" | cut -d' ' -f1)" = "$$want" ] || { echo "BRIDLE_WHEEL is not the wheel BRIDLE_VERSION names"; exit 1; }; \
	else \
	  for c in ../bridle/dist/bridle_protocol-*.whl; do \
	    [ -f "$$c" ] && [ "$$(sha256sum "$$c" | cut -d' ' -f1)" = "$$want" ] && wheel="$$c"; \
	  done; \
	fi; \
	if [ -n "$$wheel" ]; then grep -v '^bridle-protocol @' scripts/requirements-dev.txt | $(TOOLS_VENV)/bin/pip install -q -r /dev/stdin "$$wheel"; \
	else $(TOOLS_VENV)/bin/pip install -q -r scripts/requirements-dev.txt \
	  || { echo "tools: the pinned Bridle wheel cannot be downloaded (pass BRIDLE_WHEEL=<wheel> to install a local Bridle build)"; exit 1; }; fi
	@touch $@

tools: $(TOOLS_VENV)/.stamp

# The committed headers and the wheel pin are the ones BRIDLE_VERSION names (no network).
bridle-check:
	@scripts/bridle-update.sh --check

clean-tools:
	rm -rf $(TOOLS_VENV)


# === QA targets ===============================================================
# The generated Bridle headers (src/bridle, tests/bridle) are not Kite's formatting: Home IO Control formats the same
# files differently, so they are left as generated.
CPP_FILES = $(shell find src tests sim loader -type f \( -name '*.cpp' -o -name '*.h' \) -not -path 'src/bridle/*' -not -path 'tests/bridle/*' 2>/dev/null)

# clang-format on .h/.cpp only: it silently corrupts Python.
format:
	clang-format -i $(CPP_FILES)

format-check:
	clang-format --dry-run --Werror $(CPP_FILES)

yamllint:
	yamllint .github/workflows/ .yamllint

# The portable core, the HAL and the chip models under the host flags; the firmware adds only the
# ports and main.cpp. The simulator and the tests are not tidied: they are host-only code.
# src/bridle and tests/bridle are generated: the header filter names Kite's own directories only.
clang-tidy:
	clang-tidy --quiet --warnings-as-errors='*' --header-filter='src/(core|hal|models)/' $(CORE_SRCS) $(MODEL_SRCS) -- $(HOST_CXXFLAGS)

include-graph:
	@python3 scripts/check-include-graph.py
	@python3 scripts/check_include_graph_test.py

script-test: tools
	@python3 scripts/pio_version_test.py
	@python3 scripts/pio_upload_wait_test.py
	@python3 scripts/upload_test.py
	@python3 scripts/makefile_test.py
	@$(PY) scripts/release_files_test.py
	@python3 scripts/upload_uf2_test.py
	@$(PY) scripts/combined_uf2_test.py
	@$(PY) scripts/state_record_test.py
	@python3 scripts/layout_header_test.py
	@python3 scripts/loader_size_test.py
	@python3 scripts/loader_version_test.py
	@$(PY) scripts/bench_test.py
	@$(PY) scripts/bench868_test.py
	@$(PY) scripts/rssi_reply_test.py
	@$(PY) scripts/session_replay_test.py
	@$(PY) scripts/fuzz_seeds_test.py
	@python3 scripts/check_doxygen_test.py
	@python3 scripts/check_docs_test.py

docs-link-check:
	@python3 scripts/check-docs-links.py

docs-prose-check:
	@python3 scripts/check-docs-prose.py

doxygen-check:
	@python3 scripts/check-doxygen.py


# === Host unit tests (copied from home_io_control, adapted) ===================
CORE_SRCS := $(shell find src/core -name '*.cpp')
# Chip models (plain data and pure functions) and the simulator library (everything in sim/ except
# its executable's main.cpp) build into the host tests with the core.
MODEL_SRCS := $(shell find src/models -name '*.cpp' 2>/dev/null)
SIM_SRCS := $(filter-out sim/main.cpp,$(shell find sim -name '*.cpp' 2>/dev/null))
# The SX1262 port is chip logic over hal::SpiBus, so it builds and is tested on the host; only the bus
# it runs over (src/ports/nrf52840/spim_bus) is register code.
SX1262_PORT_SRCS := $(shell find src/ports/sx1262 -name '*.cpp' 2>/dev/null)
# The loader's portable logic (loader/: everything but the nRF52840 code) is plain C++ over a Flash and a link, so it
# builds into the host tests and the simulator with the core; the files that name the chip are firmware only.
LOADER_SRCS := loader/loader.cpp loader/loader_core.cpp loader/sha256.cpp loader/state_record.cpp
TEST_SRCS := $(sort $(shell find tests/unit tests/sim tests/loader -name '*_test.cpp' 2>/dev/null))
INCLUDES := -Isrc -Isrc/bridle -I. -Itests -Itests/bridle

HOST_VARIANT ?= default
HOST_BUILD_DIR := build/host/$(HOST_VARIANT)
HOST_OBJ_DIR := $(HOST_BUILD_DIR)/obj
HOST_EXTRA_FLAGS ?=
# -std=c++17: the core is portable C++17 and builds for the firmware under the same rules.
# -Werror: every host warning fails the build, as in Home IO Control; CI's runner is pinned.
HOST_CXXFLAGS := -std=c++17 -Wall -Wextra -Wpedantic -Werror $(INCLUDES) $(HOST_EXTRA_FLAGS)

HOST_SRCS := $(CORE_SRCS) $(MODEL_SRCS) $(SX1262_PORT_SRCS) $(LOADER_SRCS) $(SIM_SRCS) $(TEST_SRCS)
HOST_OBJS := $(patsubst %.cpp,$(HOST_OBJ_DIR)/%.o,$(HOST_SRCS))
HOST_DEPS := $(HOST_OBJS:.o=.d)
HOST_TEST_BIN := $(HOST_BUILD_DIR)/test_kite

FORCE:

# A stamp is a file that holds a list and is rewritten only when the list changes, so what depends on it is remade
# when the list changes and only then. Make alone compares times only: a changed flag makes no object newer, and a
# source or test file that leaves a binary's object list (deleted, renamed) makes nothing newer than the binary, so
# the old binary, which still holds the removed code, would run again. Each stamp names its list in a target-specific
# STAMP_LIST; this one rule writes every stamp. Two kinds per object tree:
# - the compile flags (cxxflags.stamp): every object depends on it, so a flags change rebuilds the objects;
# - the objects a binary links (<binary>.objs.stamp): the binary depends on it, so a changed list relinks it.
%.stamp: FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(STAMP_LIST) | cmp -s - $@ || printf '%s\n' $(STAMP_LIST) > $@

HOST_FLAGS_STAMP := $(HOST_BUILD_DIR)/cxxflags.stamp
HOST_LINK_STAMP := $(HOST_TEST_BIN).objs.stamp
$(HOST_FLAGS_STAMP): STAMP_LIST := $(HOST_CXXFLAGS)
$(HOST_LINK_STAMP): STAMP_LIST := $(HOST_OBJS)

$(HOST_OBJ_DIR)/%.o: %.cpp $(HOST_FLAGS_STAMP)
	@mkdir -p $(dir $@)
	g++ $(HOST_CXXFLAGS) -MMD -MP -c $< -o $@

$(HOST_TEST_BIN): $(HOST_OBJS) $(HOST_LINK_STAMP)
	g++ $(HOST_CXXFLAGS) $(HOST_OBJS) -lgtest -lgtest_main -pthread -o $@

-include $(HOST_DEPS)

host-run: $(HOST_TEST_BIN)
	@echo "Running tests ($(HOST_VARIANT))..."
	@UBSAN_OPTIONS=print_stacktrace=1 ./$(HOST_TEST_BIN)

unit-test:
	@$(MAKE) --no-print-directory -j$(shell nproc) host-run

ASAN_HOST_FLAGS := -fsanitize=address,undefined -fno-sanitize-recover=all -g -O1 -fno-omit-frame-pointer

unit-test-asan:
	@$(MAKE) --no-print-directory -j$(shell nproc) HOST_VARIANT=asan HOST_EXTRA_FLAGS="$(ASAN_HOST_FLAGS)" host-run

# The suite again with the `get_rssi` reply measurement compiled in (src/core/rssi_probe.h), own object tree.
unit-test-probe:
	@$(MAKE) --no-print-directory -j$(shell nproc) HOST_VARIANT=probe HOST_EXTRA_FLAGS="-DKITE_RSSI_PROBE" host-run

# The suite again with the development measurements compiled in (KITE_DEV: the timer callback span), own object tree.
unit-test-dev:
	@$(MAKE) --no-print-directory -j$(shell nproc) HOST_VARIANT=dev HOST_EXTRA_FLAGS="-DKITE_DEV=1" host-run

clean-host:
	rm -rf build/host

clean-sim:
	rm -rf build/sim


# === The simulator and the conformance run ===================================
# kite-sim is the core on the simulated world (sim/), driven over the control channel of spec
# §11.1. It builds in its own object tree with development log levels (KITE_LOG_LEVEL 4), so check C8
# has logs to drop; the unit tests keep the release level.
SIM_BUILD_DIR := build/sim
SIM_BIN := $(SIM_BUILD_DIR)/kite-sim
SIM_TRACE := $(SIM_BUILD_DIR)/conformance.trace
SIM_ALL_SRCS := $(CORE_SRCS) $(MODEL_SRCS) $(LOADER_SRCS) $(SIM_SRCS) sim/main.cpp
SIM_OBJS := $(patsubst %.cpp,$(SIM_BUILD_DIR)/obj/%.o,$(SIM_ALL_SRCS))
SIM_OPT ?= -O2
SIM_CXXFLAGS := -std=c++17 $(SIM_OPT) -Wall -Wextra -Wpedantic -Werror $(INCLUDES) -DKITE_LOG_LEVEL=4 $(SIM_EXTRA_FLAGS)

SIM_FLAGS_STAMP := $(SIM_BUILD_DIR)/cxxflags.stamp
SIM_LINK_STAMP := $(SIM_BIN).objs.stamp
$(SIM_FLAGS_STAMP): STAMP_LIST := $(SIM_CXXFLAGS)
$(SIM_LINK_STAMP): STAMP_LIST := $(SIM_OBJS)

$(SIM_BUILD_DIR)/obj/%.o: %.cpp $(SIM_FLAGS_STAMP)
	@mkdir -p $(dir $@)
	g++ $(SIM_CXXFLAGS) -MMD -MP -c $< -o $@

$(SIM_BIN): $(SIM_OBJS) $(SIM_LINK_STAMP)
	g++ $(SIM_CXXFLAGS) $(SIM_OBJS) -o $@

-include $(SIM_OBJS:.o=.d)

sim:
	@$(MAKE) --no-print-directory -j$(shell nproc) $(SIM_BIN)

# The Bridle conformance runner (`bridle-conformance`) drives the simulator through every check and scenario, and the
# result must be exactly the expected one (a check that turns into a skip fails); the trace it
# leaves is then checked against every rule a trace can show, except `heartbeat`: check C7 leaves the host link
# silent for over 60 s on purpose, to see it expire (spec §2.1), and the runner is the one host whose trace may.
#
# It runs twice: with the loader serving the link the runner is on (every loader check runs), and with a loader that
# serves no link (`--loader-links none`): the run over a link the loader cannot reach, where the runner leaves the
# loader checks out and sends no `enter_loader`.
conformance-sim: sim tools
	@for run in "" "no_loader_"; do \
	  case "$$run" in "") args="";; *) args="--loader-links none";; esac; \
	  $(TOOLS_VENV)/bin/bridle-conformance --expect tests/conformance_sim_$${run}expected.txt --sim $(SIM_BIN) $$args --trace $(SIM_TRACE) || exit 1; \
	  out=$$($(TOOLS_VENV)/bin/bridle-session check $(SIM_TRACE) || true); \
	  bad=$$(printf '%s\n' "$$out" | grep -v '^ok: ' | grep -v ': heartbeat: ' || true); \
	  printf '%s\n' "$$out"; [ -z "$$bad" ] || { echo "conformance-sim: the trace breaks a rule other than heartbeat" >&2; exit 1; }; \
	done


# The recorded host sessions (tests/corpus/sessions/) must match the schema and their own hex, then are replayed into the simulator.
session-replay: sim tools
	$(TOOLS_VENV)/bin/bridle-session validate tests/corpus/sessions/*.yaml
	$(PY) scripts/session_replay.py --sim $(SIM_BIN)

# === Coverage of the portable core ===========================================
# The host tests and the conformance run both execute src/core, so both count: the tests build with
# gcov instrumentation into build/coverage/host, the simulator into build/coverage/sim, and gcovr
# merges what the two wrote. The report (build/coverage/coverage.txt) lists every line of src/core
# that neither ran. Informational, not part of `make check`; COVERAGE_MIN is the line coverage below
# which the target fails.
COVERAGE_DIR := build/coverage
COVERAGE_MIN ?= 90
COVERAGE_FLAGS := --coverage -O0

coverage: tools
	rm -rf $(COVERAGE_DIR) build/host/coverage
	@$(MAKE) --no-print-directory -j$(shell nproc) HOST_VARIANT=coverage HOST_EXTRA_FLAGS="$(COVERAGE_FLAGS)" host-run
	@$(MAKE) --no-print-directory -j$(shell nproc) SIM_BUILD_DIR=$(COVERAGE_DIR)/sim SIM_OPT=-O0 SIM_EXTRA_FLAGS="--coverage" \
	  $(COVERAGE_DIR)/sim/kite-sim
	$(TOOLS_VENV)/bin/bridle-conformance --expect tests/conformance_sim_expected.txt --sim $(COVERAGE_DIR)/sim/kite-sim > /dev/null
	scripts/gcovr.sh --root . --filter 'src/core/' \
	  --merge-mode-functions merge-use-line-max --fail-under-line $(COVERAGE_MIN) \
	  --txt $(COVERAGE_DIR)/coverage.txt --txt-metric line --print-summary \
	  build/host/coverage $(COVERAGE_DIR)/sim
	scripts/gcovr.sh --root . --filter 'src/models/' --filter 'src/ports/sx1262/' --filter 'sim/' \
	  --merge-mode-functions merge-use-line-max --fail-under-line $(COVERAGE_MIN) \
	  --txt $(COVERAGE_DIR)/coverage_models_ports_sim.txt --txt-metric line --print-summary \
	  build/host/coverage $(COVERAGE_DIR)/sim
	@echo "coverage: uncovered lines are listed in $(COVERAGE_DIR)/coverage.txt (src/core) and"
	@echo "          $(COVERAGE_DIR)/coverage_models_ports_sim.txt (src/models, the SX1262 port, sim/)"

# === Fuzzing (copied from home_io_control's FUZZ_RUN rule) =====================
# Time-boxed (FUZZ_TIME seconds), not part of `make check`; weekly in CI.
FUZZ_TIME ?= 60
FUZZ_CXX ?= clang++
FUZZ_CXXFLAGS := -std=c++17 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -g -O1 $(INCLUDES)

# $(1) = binary name, $(2) = seed dir name, $(3) = sources, $(4) = seed format (see scripts/fuzz_seeds.py)
define FUZZ_RUN
	@mkdir -p build/fuzz/$(2) build/fuzz/corpus_$(1)
	@$(PY) scripts/fuzz_seeds.py build/fuzz/$(2) $(4)
	$(FUZZ_CXX) $(FUZZ_CXXFLAGS) $(3) -o build/fuzz/$(1)
	./build/fuzz/$(1) -max_total_time=$(FUZZ_TIME) -print_final_stats=1 build/fuzz/corpus_$(1) build/fuzz/$(2)
endef

fuzz-codec: tools
	$(call FUZZ_RUN,fuzz_codec,seeds_codec,$(CORE_SRCS) tests/fuzz/fuzz_codec.cpp,codec)

# The whole core on the simulator, both links, air traffic and time (tests/fuzz/fuzz_dispatcher.cpp).
fuzz-dispatcher: tools
	$(call FUZZ_RUN,fuzz_dispatcher,seeds_dispatcher,$(CORE_SRCS) $(MODEL_SRCS) $(LOADER_SRCS) $(SIM_SRCS) tests/fuzz/fuzz_dispatcher.cpp,dispatcher)


# === Firmware (PlatformIO through scripts/pio.sh, pinned) =====================
BOARDS := itsybitsy_nrf52840 xiao_nrf52840 xiao_nrf52840_sx1262 feather_nrf52840
BOARD ?= itsybitsy_nrf52840
UF2_FILE = build/loader/kite-loader-$(BOARD).uf2
UF2_DRIVE ?=
# KITE_DEV=1 builds a development firmware: every log level (KITE_LOG_LEVEL 4, so check C8 can see
# `log` events) and the development-only vendor params. Release builds send errors and warnings only.
KITE_DEV ?=
# KITE_LOG_LEVEL=2 with KITE_DEV=1 builds the development firmware at the release log level: the critical
# section measurement (ADR 0005) then times the code that ships, without the info and debug lines'
# formatting, which a level 4 build runs inside the sections.
KITE_LOG_LEVEL ?= 4
# KITE_UART_BAUD=921600 runs the UART below the spec's 1 Mbaud, in a release or a development build: for
# a host or a bench adapter that cannot send a clean 1 Mbaud (ADR 0008). The host must run the same rate.
KITE_UART_BAUD ?=
# KITE_RSSI_SETTLE_US=N sets the SX1262 clear-channel check's settle time (a bench sweep rebuilds with each
# value; the model's constant is the measured one).
KITE_RSSI_SETTLE_US ?=
# KITE_NRF_RSSI_SETTLE_US=N sets how long the nRF52840 802.15.4 receiver listens before a `get_rssi` sample is trusted
# (src/models/nrf52840_802154.h: a bench sweep rebuilds with each value; the model's constant is the measured one).
KITE_NRF_RSSI_SETTLE_US ?=
# KITE_NRF_RSSI_SPIN=1 makes the nRF52840 802.15.4 port's `request_rssi()` spin until the sample is taken, so a sweep of
# KITE_NRF_RSSI_SETTLE_US samples at the settle exactly instead of on the next main-loop pass. For measurement only: it
# lengthens a critical section, needs KITE_RSSI_PROBE=1 (the compiler refuses it without) and is never released.
KITE_NRF_RSSI_SPIN ?=
# KITE_RSSI_PROBE=1 builds the firmware that measures its `get_rssi` reply on its own clock: it logs, at warning level
# (so a release-level build sends it too), one `rssi t=.. pass=.. prev=..` line per reading answered
# (src/core/rssi_probe.h, scripts/rssi_reply.py). Everything else is the build without it.
KITE_RSSI_PROBE ?=
FIRMWARE_FLAGS := $(if $(KITE_DEV),-DKITE_LOG_LEVEL=$(KITE_LOG_LEVEL) -DKITE_DEV=1) $(if $(KITE_UART_BAUD),-DKITE_UART_BAUD=$(KITE_UART_BAUD)) $(if $(KITE_RSSI_SETTLE_US),-DKITE_RSSI_SETTLE_US=$(KITE_RSSI_SETTLE_US)) $(if $(KITE_NRF_RSSI_SETTLE_US),-DKITE_NRF_RSSI_SETTLE_US=$(KITE_NRF_RSSI_SETTLE_US)) $(if $(KITE_NRF_RSSI_SPIN),-DKITE_NRF_RSSI_SPIN=1) $(if $(KITE_RSSI_PROBE),-DKITE_RSSI_PROBE=1)
FIRMWARE_ENV := $(if $(strip $(FIRMWARE_FLAGS)),PLATFORMIO_BUILD_FLAGS="$(strip $(FIRMWARE_FLAGS))")

build:
	$(FIRMWARE_ENV) scripts/pio.sh run -e $(BOARD)

# The loader of each board (platformio.ini `loader_<board>`, Kite ADR 0018): built with every application, so a change that
# breaks either shows in `make build-all`.
LOADER_ENVS := $(addprefix loader_,$(BOARDS))

build-all:
	$(FIRMWARE_ENV) scripts/pio.sh run $(addprefix -e ,$(BOARDS) $(LOADER_ENVS))

build-loaders:
	$(FIRMWARE_ENV) scripts/pio.sh run $(addprefix -e ,$(LOADER_ENVS))

# The size of each loader against its reserve (loader/layout.h); fails when a loader is over half of it.
loader-size: build-loaders
	python3 scripts/loader_size.py $(BOARDS)

# The serial DFU image is the loader, the state record and the application (scripts/pio_combined_dfu.py), so the loader
# builds first; an application on its own is never uploaded. The loader's hex is copied out of .pio/build before the
# upload run: that run has other environment variables (the upload port), so PlatformIO takes it for another project
# and cleans every build directory (scripts/combined_uf2.py, loader_image_path()).
upload:
	$(FIRMWARE_ENV) scripts/pio.sh run -e loader_$(BOARD)
	mkdir -p build/loader
	cp .pio/build/loader_$(BOARD)/firmware.hex build/loader/loader_$(BOARD).hex
	$(FIRMWARE_ENV) scripts/upload.sh $(BOARD)

# The files of a release under build/release/: per board kite-<version>-<board>.uf2 (loader and Kite, the first install)
# and kite-<version>-<board>.image (Kite behind the Bridle image header, what a host sends to update over the wires),
# SHA256SUMS and the release notes. RELEASE_TAG=vX.Y.Z refuses a build whose version is not that tag's (the release workflow sets it).
RELEASE_TAG ?=
# A measuring or development build (KITE_RSSI_PROBE, KITE_NRF_RSSI_SPIN, KITE_DEV: the handler-duration measurements
# are in it) is never a release: make refuses before it builds one.
ifneq ($(filter release-files,$(MAKECMDGOALS)),)
ifneq ($(strip $(KITE_RSSI_PROBE)$(KITE_NRF_RSSI_SPIN)$(KITE_DEV)),)
$(error release-files: KITE_RSSI_PROBE, KITE_NRF_RSSI_SPIN and KITE_DEV are for measuring builds and never released)
endif
endif
release-files: tools build-all
	$(PY) scripts/release_files.py --out build/release --uf2conv $(PIO_PACKAGES)/framework-arduinoadafruitnrf52/tools/uf2conv/uf2conv.py \
	  $(if $(RELEASE_TAG),--expect-tag $(RELEASE_TAG)) $(BOARDS)

# One .uf2 for BOARD that installs the loader, the record of the application and the application (scripts/combined_uf2.py),
# under build/loader/. Flash it by hand to a board in its bootloader (double-tap reset, drag the file onto the drive). The
# application builds first: it installs the Adafruit core package whose converter this takes. The .uf2 of an application
# environment alone starts only on a board that has the loader.
PIO_PACKAGES ?= $(or $(PLATFORMIO_CORE_DIR),$(HOME)/.platformio)/packages
COMBINED_UF2 = $(UF2_FILE)
loader-uf2: tools
	$(FIRMWARE_ENV) scripts/pio.sh run -e $(BOARD) -e loader_$(BOARD)
	$(PY) scripts/combined_uf2.py --board $(BOARD) --uf2conv $(PIO_PACKAGES)/framework-arduinoadafruitnrf52/tools/uf2conv/uf2conv.py \
	  --out $(COMBINED_UF2)

# The .uf2 for the board's bootloader: double-tap reset, then drag it onto the drive that appears.
# Needs no serial port, so it is the way to flash from WSL2. UF2_DRIVE (a mounted bootloader drive,
# e.g. /mnt/e after `sudo mount -t drvfs E: /mnt/e`) copies it there too. It is the combined .uf2 of
# loader-uf2, as `make upload` sends the combined image: an application on its own would not start.
uf2: loader-uf2
	@echo "$(UF2_FILE)"
	@if [ -n "$(UF2_DRIVE)" ]; then cp "$(UF2_FILE)" "$(UF2_DRIVE)/" && echo "copied to $(UF2_DRIVE)"; fi

# The combined .uf2 onto a board in its bootloader, the route a release installs by. It installs the same three parts as
# `make upload`, and neither route stores a CRC for the bootloader to check (ADR 0019). UF2_DRIVE is the mounted
# bootloader drive (double-tap reset first; the gesture stays yours). The script waits until the board has taken the file and restarted.
upload-uf2: loader-uf2
	@test -n "$(UF2_DRIVE)" || { echo "upload-uf2: name the mounted bootloader drive: make upload-uf2 BOARD=$(BOARD) UF2_DRIVE=/mnt/e" >&2; exit 1; }
	scripts/upload_uf2.sh "$(UF2_FILE)" "$(UF2_DRIVE)"

logs:
	scripts/pio.sh device monitor -e $(BOARD)


# === Composite targets ========================================================
# .github/workflows/ci.yml runs `make check`, so every target below runs in CI too.
lint: format-check yamllint clang-tidy include-graph script-test bridle-check docs-link-check docs-prose-check doxygen-check
test: unit-test unit-test-asan unit-test-probe unit-test-dev
check: lint test build-all loader-size conformance-sim session-replay

# The name Home IO Control also accepts.
test-unit: unit-test

.PHONY: sim conformance-sim session-replay coverage clean-sim tools clean-tools bridle-check format format-check yamllint clang-tidy include-graph script-test docs-link-check \
	docs-prose-check doxygen-check host-run unit-test unit-test-asan unit-test-probe unit-test-dev clean-host fuzz-codec fuzz-dispatcher build build-all build-loaders loader-size release-files upload upload-uf2 uf2 loader-uf2 logs lint \
	test check test-unit
