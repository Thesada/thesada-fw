# thesada-fw. Bare `make` prints this list and changes nothing.
# No fmt target: the repo has no .clang-format to run.
.DEFAULT_GOAL := help
SHELL := bash

PIO  ?= pio
ENV  ?= esp32-owb
PORT ?=
TEST ?=
LUA  ?= $(shell command -v lua5.3 || command -v lua)
BOARD_ENVS := esp32-owb esp32-owb-rescue esp32-owb-debug esp32-s3-debug esp32-s3-debug-rescue esp32-s3-carrier
BENCH_ENVS := $(filter-out esp32-owb esp32-owb-rescue,$(BOARD_ENVS))
PORT_FLAG  := $(if $(PORT),--upload-port $(PORT),)

##@ General

.PHONY: help
help: ## Show this help
	@awk 'BEGIN {FS = ":.*##"; printf "\nusage: make <target> [ENV=esp32-owb] [PORT=/dev/cu.usbmodemXXXX]\n"} \
	  /^[a-zA-Z0-9_.-]+:.*##/ { printf "  \033[36m%-14s\033[0m %s\n", $$1, $$2 } \
	  /^##@/ { printf "\n\033[1m%s\033[0m\n", substr($$0, 5) }' $(MAKEFILE_LIST)

##@ Setup

.PHONY: setup
setup: setup-py setup-sys setup-hooks ## Everything a clean clone needs: Python tools, cppcheck, clang-tidy, Lua, libsodium, git hooks

.PHONY: setup-py
setup-py: ## PlatformIO, intelhex and gcovr via pipx when present (NO_PIPX=1 forces pip)
	@if [ -z "$$NO_PIPX" ] && command -v pipx >/dev/null; then \
	  pipx install platformio && pipx upgrade platformio && pipx inject platformio intelhex \
	    && pipx install gcovr && pipx upgrade gcovr; \
	else \
	  python3 -m pip install --upgrade platformio intelhex gcovr; \
	fi

.PHONY: setup-sys
setup-sys: ## cppcheck, clang-tidy, Lua and libsodium via brew, or apt-get with sudo
	@if command -v brew >/dev/null; then brew install cppcheck llvm lua libsodium; \
	elif command -v apt-get >/dev/null; then sudo apt-get update -qq && sudo apt-get install -y -qq cppcheck clang-tidy lua5.3 libsodium-dev; \
	else echo "setup-sys: install cppcheck, clang-tidy, Lua 5.3+ and libsodium by hand"; exit 1; fi

.PHONY: setup-hooks
setup-hooks: ## Link the git hooks: invariant ledger, commit-msg lint
	@./scripts/hooks/install.sh

##@ Build

.PHONY: build
build: ## Compile one env (ENV=esp32-owb)
	$(PIO) run -e $(ENV)

.PHONY: build-all
build-all: ## Compile every board env, the CI matrix
	$(PIO) run $(foreach e,$(BOARD_ENVS),-e $(e))

.PHONY: build-minimal
build-minimal: ## esp32-owb with every optional module off; proves core builds alone
	@set -e; cp src/thesada_config.h src/thesada_config.h.bak; \
	  trap 'mv -f src/thesada_config.h.bak src/thesada_config.h' EXIT; \
	  sed -E 's,^([[:space:]]*)#define (ENABLE_(TEMPERATURE|ADS1115|BATTERY|PMU|SD|CELLULAR|TELEGRAM|WEBSERVER|SCRIPTENGINE|IDENTITY)),\1// #define \2,' src/thesada_config.h.bak > src/thesada_config.h; \
	  $(PIO) run -e esp32-owb; \
	  mkdir -p build && cp .pio/build/esp32-owb/firmware.bin build/firmware_minimal.bin

.PHONY: dist
dist: ## What a release ships: every env, the minimal build, build/boards/
	$(MAKE) dist-bench
	$(MAKE) dist-owb

.PHONY: dist-owb
dist-owb: ## The shipped half of dist: owb, rescue, minimal, build/boards/ and build/firmware.*
	mkdir -p build/boards
	$(PIO) run -e esp32-owb
	cp .pio/build/esp32-owb/firmware.bin build/boards/firmware-owb.bin
	python3 scripts/generate_manifest.py build/boards/firmware-owb.bin build/boards/firmware-owb.json esp32-owb
	$(PIO) run -e esp32-owb-rescue
	cp .pio/build/esp32-owb-rescue/firmware.bin build/boards/firmware-owb-rescue.bin
	$(MAKE) build-minimal
	cp build/boards/firmware-owb.bin build/firmware.bin
	cp build/boards/firmware-owb.json build/firmware.json

.PHONY: dist-bench
dist-bench: ## The bench half of dist: every board env outside owb and rescue, compile only
	$(PIO) run $(foreach e,$(BENCH_ENVS),-e $(e))

.PHONY: compiledb
compiledb: ## compile_commands.json for ENV, for clang-tidy and editors
	$(PIO) run -e $(ENV) -t compiledb

##@ Test

.PHONY: test
test: test-native test-lua test-gates ## Host-side suites: native unit tests, Lua rules harness, gate self-tests

.PHONY: test-native
test-native: ## Unity tests over the pure policy headers and the host-built Lua fork, no board (TEST=test_rollback for one suite)
	$(PIO) test -e $(if $(filter test_lua_stdlibs test_lua_budget_hooks,$(TEST)),native-lua,native) $(if $(TEST),-f $(TEST),)
	$(if $(TEST),,$(PIO) test -e native-lua)

.PHONY: test-native-lua
test-native-lua: ## The Lua fork suites alone (CI runs the other native suites once, in coverage)
	$(PIO) test -e native-lua

.PHONY: test-lua
test-lua: ## Lua rules harness against the mocked bindings
	@test -n "$(LUA)" || { echo "test-lua: no lua5.3 or lua on PATH - run make setup-sys"; exit 1; }
	$(LUA) tests/lua/run_all.lua

.PHONY: test-gates
test-gates: ## Self-test the invariant-ledger gate and the release tag check (CI runs both in the invariant-ledger job), then the manifest signed-bytes encoder, the signed upload headers, the signed OTA dev-mode gate, the dist manifest on a warm cache, the dashboard HTML gate and the SD access gate
	./tests/test_invariant_ledger.sh
	./tests/test_release_target.sh
	python3 tests/test_manifest_sig.py
	python3 tests/test_ota_upload.py
	python3 tests/test_ota_sig_dev.py
	./tests/test_dist_manifest.sh
	./tests/test_dashboard_html.sh
	python3 tests/test_sd_access.py

.PHONY: coverage
coverage: ## Per-file line-coverage floors from scripts/coverage-floors.txt
	./scripts/check-coverage.sh

.PHONY: ci
ci: test lint coverage dist ## Local CI: host tests, lint, coverage floors, every board build

.PHONY: lint
lint: ## cppcheck + clang-tidy on the pure units, the ADS1115 readADC_ ban, then the path-safety, lib-deps, Lua-entry, route-auth, config-mask and dashboard HTML gates
	./scripts/static-check.sh
	./scripts/tidy-check.sh
	./scripts/check-path-safety.sh
	./scripts/check-lib-deps.sh
	./scripts/check-lua-entry.sh
	./scripts/check-route-auth.sh
	./scripts/check-config-mask.sh
	./scripts/check-dashboard-html.sh

.PHONY: tidy
tidy: ## clang-tidy alone (.clang-tidy), via the native test units
	./scripts/tidy-check.sh

.PHONY: deps
deps: ## Compare pinned libraries against the registries (network)
	python3 scripts/check_deps.py

##@ Device

.PHONY: flash
flash: ## Build and upload ENV (PORT optional)
	$(PIO) run -e $(ENV) -t upload $(PORT_FLAG)

.PHONY: flashfs
flashfs: ## Upload data/ as the LittleFS image
	$(PIO) run -e $(ENV) -t uploadfs $(PORT_FLAG)

.PHONY: monitor
monitor: ## Serial console at 115200
	$(PIO) device monitor $(if $(PORT),-p $(PORT),)

.PHONY: run
run: flash monitor ## Flash ENV, then open the serial console

.PHONY: provision
provision: ## First flash of a new board: upload + seed the AP passphrase and claim code (needs PORT)
	@test -n "$(PORT)" || { echo "provision: PORT=/dev/cu.usbmodemXXXX required"; exit 1; }
	./scripts/flash-provision.sh --env $(ENV) --port $(PORT)

##@ Housekeeping

.PHONY: clean
clean: ## Remove build output: .pio, build/, compile_commands.json
	rm -rf .pio build compile_commands.json
