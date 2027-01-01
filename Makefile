PREFIX ?= /usr/local
PLATFORM ?= T31
# T20/T21/T23/T30: OPENIMP_SW_JPEG=1 (make t21 OPENIMP_SW_JPEG=1) builds the
# software JPEG fallback next to the Helix hardware encoder; default 0.
ifdef OPENIMP_SW_JPEG
export OPENIMP_SW_JPEG
endif
# OPENIMP_DEBUG=1 (make t31 OPENIMP_DEBUG=1) keeps LOG_DEBUG and the developer
# traces in the build; default 0 compiles them out (smaller libimp.so).
ifdef OPENIMP_DEBUG
export OPENIMP_DEBUG
endif
# OPENIMP_SIZE_OPT=0 (make t31 OPENIMP_SIZE_OPT=0) builds everything at -O2;
# default 1 builds at -Os and keeps -O2 for the hot paths (docs/SIZE.md).
ifdef OPENIMP_SIZE_OPT
export OPENIMP_SIZE_OPT
endif
# OPENIMP_T23_HELIX_BRIDGE=1 (make t23 OPENIMP_T23_HELIX_BRIDGE=1) builds the
# OEM Helix worker bridge into the T23 libimp (default 0, docs/SIZE.md).
ifdef OPENIMP_T23_HELIX_BRIDGE
export OPENIMP_T23_HELIX_BRIDGE
endif

.PHONY: all t20 t21 t23 t30 t31 t32 t40 t41 check check-steps export-check release-check clean install apitest

all:
	./build-for-device.sh $(PLATFORM)

t20:
	./build-t20.sh

t21:
	./build-t21.sh

t23:
	./build-t23.sh

t30:
	./build-t30.sh

t31:
	./build-t31.sh

# T32 platform (in development, #286): QEMU-checked, no camera yet
t32:
	./build-t32.sh

# T33 platform (in development, #390): QEMU-only, built on the T32 sources
t33:
	./build-t33.sh

t40:
	./build-t40.sh

t41:
	./build-t41.sh

# Every step runs (no stop at the first failure); the last line is "check summary: N passed, M failed" (one step = one CHECK_STEPS entry).
CHECK_STEPS := \
	"status-check" \
	"-f tests/core/su_base_shutdown.mk check" \
	"-f tests/core/su_base_wkup.mk check" \
	"-f tests/core/su_sysutils.mk check" \
	"-f tests/core/imp_log.mk check" \
	"-f tests/core/p2_fair_lock_cancel.mk check" \
	"-f tests/core/p2_fps_ratio.mk check" \
	"-f tests/core/time64_shim.mk check" \
	"-f tests/core/vui_range.mk check" \
	"-f tests/core/ep2_range.mk check" \
	"-f tests/core/rate_step.mk check" \
	"-f tests/su_time/su_time.mk check" \
	"-f tests/t30/ts_delta.mk check" \
	"-C tests/abi check" \
	"-C tests/eprc check" \
	"-C tests/rc_t20 check" \
	"-C tests/rc_t10 check" \
	"-C tests/hskip check" \
	"-C tests/demask check" \
	"-C tests/fisheye check" \
	"-C tests/watermark check" \
	"-C tests/t20 check" \
	"-C tests/t23 check" \
	"-C tests/t30 check-jpeg" \
	"-C tests/t30 check-main" \
	"-C tests/t30 check-timing" \
	"-C tests/t31 check-main" \
	"-C tests/t31 check-timing" \
	"-C tests/t32 check-main" \
	"-C tests/t32 check-timing" \
	"-C tests/t32 check-drv" \
	"-C tests/t33 check" \
	"-C tests/t40 check" \
	"-C tests/t41 check" \
	"-C tests/testpattern check" \
	"-C tests/fallback check" \
	"-C tests/rc3_gate check" \
	"-C tests/device check" \
	"-C tests/tdwatch check"

# tests/t30, t31, t32: `check` = check-main + check-timing (t30 also check-jpeg), separate steps here.
# Steps run CHECK_JOBS at a time (default nproc, max 8; CHECK_JOBS=1 = serial as before); CHECK_SERIAL steps (timing-sensitive
# tests: lock order, push threads, AEC frame windows, enc-lock waits; #2221, #2262, #2348) run one by one after the parallel part.
# Per-step log block in CHECK_STEPS order + "=== step <st>: PASS|FAIL <s> s", a duration table, then the summary.
# A test that waits for another thread: poll the event with a stall deadline, never sleep-then-check; prove it with
# tools/quota_stress.sh 8 2% <bin> (a CPU-quota cgroup shows the flake a quiet host hides, #2389).
# Waits that assume N frames per wall-clock window: tools/starve_stress.sh 10 <bin> (nice 19 on 2 busy CPUs, #2410).
CHECK_SERIAL ?= -C tests/t30 check-timing|-C tests/t31 check-timing|-C tests/t32 check-timing|-f tests/core/p2_fair_lock_cancel.mk check|-C tests/tdwatch check
# CHECK_JOBS is also the -j of a jobserver the steps share, so the test binaries of one step build in parallel too
# (the test runs inside a step stay in recipe order).
CHECK_JOBS ?= $(shell n=$$(nproc 2>/dev/null || echo 4); [ "$$n" -gt 8 ] && n=8; echo $$n)

check:
	@$(MAKE) --no-print-directory -j$(CHECK_JOBS) check-steps

check-steps:
	@+CHECK_JOBS='$(CHECK_JOBS)' CHECK_SERIAL='$(CHECK_SERIAL)' MAKE='$(MAKE)' bash tools/check_steps.sh $(CHECK_STEPS)

# Device test app (tools/apitest): make apitest PLATFORM=T31 TOOLCHAIN_PREFIX=<host/bin/mipsel-linux> APITEST_HEADERS=<ingenic-headers root>
# [DESTDIR=<dir>] builds build/<soc>/openimp-apitest against the libimp built before (T10: PLATFORM=T20 APITEST_SOC=T10) and, with
# DESTDIR set, installs it as $(DESTDIR)$(PREFIX)/bin/openimp-apitest.  See tools/apitest/README.md.
apitest:
	PLATFORM=$(PLATFORM) APITEST_SOC=$(APITEST_SOC) TOOLCHAIN_PREFIX=$(TOOLCHAIN_PREFIX) APITEST_HEADERS=$(APITEST_HEADERS) tools/apitest/build-device.sh
ifneq ($(DESTDIR),)
	install -D -m 755 "build/$(shell printf '%s' '$(PLATFORM)' | tr '[:upper:]' '[:lower:]')/openimp-apitest" "$(DESTDIR)$(PREFIX)/bin/openimp-apitest"
endif

# Built libimp.so exports vs vendor export lists vs streamer-used IMP_ names (tools/export-check/README.md)
# Status data (docs/status/*): schema validation + FEATURE_MATRIX.md is what the data produces (needs PyYAML)
status-check:
	python3 tools/status_data.py --check
	python3 tools/gen_feature_matrix_html.py --check
	python3 tools/apitest/check_coverage.py
	python3 tools/gen_api_wiki.py --check
	python3 tools/gen_port_loop.py --check
	python3 tools/gen_soc_status.py --check

# Host only (needs the soak sampler logs and the camera STATUS files, not CI): daily soak summary, then regenerate the matrix
status-soak:
	python3 tools/status_soak.py
	python3 tools/gen_feature_matrix_html.py

# Chip status pages to a local directory (issues from GitHub, OTX_ISP = open-tx-isp checkout): make status-chips OUT=/tmp/site/status OTX_ISP=../open-tx-isp
status-chips:
	python3 tools/gen_soc_status.py $(OUT) $(if $(OTX_ISP),--otx $(OTX_ISP))

.PHONY: status-chips status-check status-soak api-wiki mp-wiki

# API reference pages of the wiki (ISP, FrameSource, Encoder) from include/, docs/api_evidence.json and docs/api_reference/*.yaml
# into a wiki checkout: make api-wiki WIKI_DIR=<openimp.wiki checkout>   (needs PyYAML; tools/gen_api_wiki.py)
api-wiki:
	@test -n "$(WIKI_DIR)" || { echo "usage: make api-wiki WIKI_DIR=<wiki checkout dir>"; exit 2; }
	python3 tools/gen_api_wiki.py --out "$(WIKI_DIR)"

# Wiki page Module-Parameters-All (every module parameter of every SoC, from module_param*() in an open-tx-isp checkout, default ../open-tx-isp):
# make mp-wiki WIKI_DIR=<openimp.wiki checkout> [OPEN_TX_ISP=<open-tx-isp worktree of origin/next>]   (tools/gen_module_params_wiki.py)
# Regenerate after every open-tx-isp merge round, like api-wiki.
mp-wiki:
	@test -n "$(WIKI_DIR)" || { echo "usage: make mp-wiki WIKI_DIR=<wiki checkout dir> [OPEN_TX_ISP=<open-tx-isp checkout>]"; exit 2; }
	python3 tools/gen_module_params_wiki.py --out "$(WIKI_DIR)" $(if $(OPEN_TX_ISP),--repo "$(OPEN_TX_ISP)")

export-check:
	./tools/export-check.sh

# Release gate (slow): make check, build every SoC, export-check in strict mode (tools/release-check.sh)
release-check:
	./tools/release-check.sh

clean:
	$(RM) -r build/t20 build/t21 build/t23 build/t30 build/t31 build/t32 build/t40 build/t41

install: all
	install -d "$(DESTDIR)$(PREFIX)/include/imp"
	install -d "$(DESTDIR)$(PREFIX)/include/openimp"
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -d "$(DESTDIR)$(PREFIX)/lib"
	install -m 644 include/imp/*.h "$(DESTDIR)$(PREFIX)/include/imp/"
	install -m 644 include/openimp/*.h "$(DESTDIR)$(PREFIX)/include/openimp/"
# a T41 library built with OPENIMP_T41_OSD_RGN_ATTR=432 gets that default in the installed header (#2315, #2311)
	$(if $(filter 432,$(OPENIMP_T41_OSD_RGN_ATTR)),sed -i 's/^#define OPENIMP_T41_OSD_RGN_ATTR 256$$/#define OPENIMP_T41_OSD_RGN_ATTR 432/' \
		"$(DESTDIR)$(PREFIX)/include/imp/imp_osd.h" "$(DESTDIR)$(PREFIX)/include/imp/openimp_abi.h")
	install -m 755 "build/$(shell printf '%s' '$(PLATFORM)' | tr '[:upper:]' '[:lower:]')/libimp.so" \
		"$(DESTDIR)$(PREFIX)/lib/libimp.so"
	install -m 755 "build/$(shell printf '%s' '$(PLATFORM)' | tr '[:upper:]' '[:lower:]')/openimp-tuningd" \
		"$(DESTDIR)$(PREFIX)/bin/openimp-tuningd"
