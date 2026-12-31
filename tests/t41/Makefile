CC ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Werror
# many tests here only assert(): with NDEBUG they pass without testing (#2384)
ifneq ($(findstring -DNDEBUG,$(CC) $(CFLAGS)),)
$(error -DNDEBUG switches the assert() tests off)
endif
PROJECT_DIR := ../..
# Vendor T41 1.2.0 headers for p3-controls.  Without T41_HEADERS it was skipped
# silently (#351), so auto-detect the thingino-raptor-hal tree of a local build.
# isp-osd/rawvic need the 1.2.5/1.2.6 API (IMP_ISP_Tuning_DestroyOsdRgn, ...), which 1.2.0
# lacks (#352): T41_ISP_HEADERS = T41_HEADERS, else the 1.2.6 en headers of ingenic-sdk-tg.
T41_ISP_SDK ?= /mnt/NVMe/git/ingenic-sdk-tg/T41_TOMCAT_20260204/T41_TOMCAT_20260204/SDK_20260204/ISVP-T41-1.2.6-20260204.x/ISVP-T41-1.2.6-20260204/software/board/Ingenic-SDK-T41.x/Ingenic-SDK-T41/media/en/include
T41_ISP_HEADERS := $(or $(T41_HEADERS),$(wildcard $(T41_ISP_SDK)/imp),)
ifeq ($(T41_HEADERS),)
ifneq ($(T41_ISP_HEADERS),)
T41_ISP_HEADERS := $(T41_ISP_SDK)
endif
endif
T41_P3_HEADERS := $(or $(T41_HEADERS),$(lastword $(sort $(wildcard $(PROJECT_DIR)/../../thingino-out/*/build/thingino-raptor-hal-*/ingenic-headers/T41/1.2.0/en $(HOME)/thingino-out/*/build/thingino-raptor-hal-*/ingenic-headers/T41/1.2.0/en /mnt/NVMe/git/thingino-out/*/build/thingino-raptor-hal-*/ingenic-headers/T41/1.2.0/en))))
# Missing headers fail the step (#2225 rule, #2479); T40_VENDOR_HEADERS_OPTIONAL=1
# keeps the warning on hosts that cannot have them, never where `make check` is the gate.
define t41_vendor_hdr_missing
	@echo "$(if $(T40_VENDOR_HEADERS_OPTIONAL),WARNING,ERROR): $(1) test SKIPPED: no vendor headers (set T41_HEADERS to the vendor $(2) en headers, #2225)"
	@$(if $(T40_VENDOR_HEADERS_OPTIONAL),true,false)
endef
COMMAND_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-command-layout-test
RATE_CONTROL_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-rate-control-test
EP1_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-ep1-layout-test
HEVC_SCL_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-hevc-scaling-test
SCL_VENDOR_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-scaling-vendor-test
SCL_VENDOR_T40_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-scaling-vendor-t40-test
STREAM_LAYOUT_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-stream-layout-test
TUNING_AWB_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-tuning-awb-test
TUNING_POLICY_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-tuning-policy-test
TUNING_STARTUP_TEST_BIN := $(PROJECT_DIR)/build/tests/tuning-startup-test
JPEG_DCT_TEST_BIN := $(PROJECT_DIR)/build/tests/jpeg-dct-test
CORE_LEASE_TEST_BIN := $(PROJECT_DIR)/build/tests/core-lease-test
IVS_FRAMEWORK_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-ivs-framework-test
IVS_SRC := $(PROJECT_DIR)/src/t31
RMEM_FIT_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-rmem-fit-test
RMEM_FIT_T40_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-rmem-first-fit-test
JPEG_QL_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-jpeg-ql-test
SNAP_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-snap-test
I2D_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-i2d-test
JPEG_PITCH_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-jpeg-pitch-test
JPEG_RANGE_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-jpeg-range-test
IVDC_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-ivdc-test
HELIX_OPTIN_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-helix-ivdc-optin-test
HELIX_NOWAIT_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-helix-ivdc-nowait-test
TEST_BINS := $(IVS_FRAMEWORK_TEST_BIN) $(CORE_LEASE_TEST_BIN) $(COMMAND_TEST_BIN) $(RATE_CONTROL_TEST_BIN) $(EP1_TEST_BIN) $(HEVC_SCL_TEST_BIN) $(SCL_VENDOR_TEST_BIN) $(SCL_VENDOR_T40_TEST_BIN) \
	$(STREAM_LAYOUT_TEST_BIN) $(TUNING_AWB_TEST_BIN) $(TUNING_STARTUP_TEST_BIN) $(TUNING_POLICY_TEST_BIN) $(JPEG_DCT_TEST_BIN) \
	$(RMEM_FIT_TEST_BIN) $(RMEM_FIT_T40_TEST_BIN) $(JPEG_QL_TEST_BIN) $(SNAP_TEST_BIN) $(I2D_TEST_BIN) $(JPEG_PITCH_TEST_BIN) $(JPEG_RANGE_TEST_BIN) $(IVDC_TEST_BIN) $(HELIX_OPTIN_TEST_BIN) $(HELIX_NOWAIT_TEST_BIN)

P3_CONTROLS_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-p3-controls-test

P2_BUFSHARE_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-p2-bufshare-test
YUV_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-yuv-encode-test
YUV_T40_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-yuv-encode-test
PUSH_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-push-self-test
PUSH_T40_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-push-self-test
CODES_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-encoder-codes-test
CODES_T40_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-encoder-codes-test
GOP1_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-gop1-glue-test
IVDC_CREATE_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-ivdc-create-test
POLL0_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-poll-nolimit-test
POLL0_T40_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-poll-nolimit-test
GETFD_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-getfd-restart-test
GETFD_T40_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-getfd-restart-test
.PHONY: check clean poll-nolimit getfd-restart rawvic rawrow p3-controls p3-ao-mute p3-gain audio-ext fs-inject isp-osd bin-path fs-pool osd-luma osd-ts osd-rgnattr

check: $(TEST_BINS) $(P2_BUFSHARE_TEST_BIN) $(YUV_TEST_BIN) $(YUV_T40_TEST_BIN) $(PUSH_TEST_BIN) $(PUSH_T40_TEST_BIN) \
	$(CODES_TEST_BIN) $(CODES_T40_TEST_BIN) $(GOP1_TEST_BIN) $(IVDC_CREATE_TEST_BIN) $(POLL0_TEST_BIN) $(POLL0_T40_TEST_BIN) $(GETFD_TEST_BIN) $(GETFD_T40_TEST_BIN)
	$(YUV_TEST_BIN)
	$(YUV_T40_TEST_BIN)
	$(CODES_TEST_BIN)
	$(CODES_T40_TEST_BIN)
	$(GOP1_TEST_BIN)
	$(IVDC_CREATE_TEST_BIN)
	$(POLL0_TEST_BIN)
	$(POLL0_T40_TEST_BIN)
	$(GETFD_TEST_BIN)
	$(GETFD_T40_TEST_BIN)
	$(PUSH_TEST_BIN)
	$(PUSH_T40_TEST_BIN)
	sh push_release_mutants.sh "$(CC)"
	$(MAKE) audio-ext
	$(MAKE) fs-inject
	$(MAKE) bin-path
	$(MAKE) fs-pool
	$(MAKE) p3-controls
	$(MAKE) isp-osd
	$(MAKE) osd-luma
	$(MAKE) osd-ts
	$(MAKE) osd-rgnattr
	$(MAKE) rawvic
	$(MAKE) rawrow
	# CappedVBR/CappedQuality run the Allegro core (tests/t40 frame-rc)
	grep -q 't31_hevc_headers t31_al_rc' $(PROJECT_DIR)/build-t41.sh
	$(MAKE) p3-ao-mute
	$(MAKE) p3-gain
	$(RMEM_FIT_TEST_BIN)
	$(RMEM_FIT_T40_TEST_BIN)
	$(IVS_FRAMEWORK_TEST_BIN)
	$(CORE_LEASE_TEST_BIN)
	sh ./enc_recovery_guard.sh $(PROJECT_DIR)
	$(COMMAND_TEST_BIN)
	sh ./enc_destroy_guard.sh $(PROJECT_DIR)
	sh ./vendor_headers_build_guard.sh $(PROJECT_DIR)
	$(RATE_CONTROL_TEST_BIN)
	sh ./hdr_prewrite_guard.sh $(PROJECT_DIR)
	$(EP1_TEST_BIN)
	$(HEVC_SCL_TEST_BIN)
	$(SCL_VENDOR_TEST_BIN)
	$(SCL_VENDOR_T40_TEST_BIN)
	$(STREAM_LAYOUT_TEST_BIN)
	$(TUNING_AWB_TEST_BIN)
	$(TUNING_STARTUP_TEST_BIN)
	$(TUNING_POLICY_TEST_BIN)
	$(JPEG_DCT_TEST_BIN)
	$(JPEG_QL_TEST_BIN)
	$(SNAP_TEST_BIN)
	$(I2D_TEST_BIN)
	$(JPEG_PITCH_TEST_BIN)
	$(JPEG_RANGE_TEST_BIN)
	$(IVDC_TEST_BIN)
	$(HELIX_OPTIN_TEST_BIN)
	$(HELIX_NOWAIT_TEST_BIN)
	$(P2_BUFSHARE_TEST_BIN)

# IMP_Encoder_SetJpegeQl tables in the T41 software JPEG (the test source is
# shared with tests/t23; -no-pie keeps the 32-bit buffer addresses valid).
$(JPEG_QL_TEST_BIN): ../t23/jpeg_ql_test.c $(PROJECT_DIR)/src/hw_encoder.c \
	$(PROJECT_DIR)/src/hw_encoder.h $(PROJECT_DIR)/include/imp/imp_encoder.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src ../t23/jpeg_ql_test.c \
		$(PROJECT_DIR)/src/hw_encoder.c -no-pie -lm -o "$@"

# IVS framework and move algorithm with the T41 1.2.0 ABI (IMPFrameInfo
# 0x30, timestamp at 0x28); the test source is shared with tests/t23.
$(IVS_FRAMEWORK_TEST_BIN): ../t23/ivs_framework_test.c $(IVS_SRC)/openimp_t31_ivs.c \
	$(IVS_SRC)/openimp_t31_ivs_move.c $(IVS_SRC)/openimp_ivs_move_v2.c $(IVS_SRC)/openimp_t31_ivs_abi.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(IVS_SRC) \
		../t23/ivs_framework_test.c $(IVS_SRC)/openimp_t31_ivs.c \
		$(IVS_SRC)/openimp_t31_ivs_move.c $(IVS_SRC)/openimp_ivs_move_v2.c -pthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

$(CORE_LEASE_TEST_BIN): core_lease_test.c $(PROJECT_DIR)/src/t40/openimp_core_lease.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $< -pthread -Wl,--wrap=clock_gettime -o "$@"

# Software JPEG of an I2D output (line pitch wider than the width).
$(JPEG_PITCH_TEST_BIN): jpeg_pitch_test.c $(PROJECT_DIR)/src/hw_encoder.c \
	$(PROJECT_DIR)/src/hw_encoder.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src jpeg_pitch_test.c \
		$(PROJECT_DIR)/src/hw_encoder.c -no-pie -lm -o "$@"

# #1276: JPEG over IVDC (VPU1, Helix) is opt-in on the T41
$(HELIX_OPTIN_TEST_BIN): helix_ivdc_optin_test.c $(PROJECT_DIR)/src/t30/helix_jpeg.c $(PROJECT_DIR)/src/t30/helix_jpeg.h
	mkdir -p $(dir $@)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T41 -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-Wl,--wrap=open,--wrap=close,--wrap=ioctl helix_ivdc_optin_test.c \
		$(PROJECT_DIR)/src/t30/helix_jpeg.c $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-lm -pthread -o $@

# #1276: the video path never waits for a running JPEG (VPU1) job
$(HELIX_NOWAIT_TEST_BIN): helix_ivdc_nowait_test.c $(PROJECT_DIR)/src/t30/helix_jpeg.c $(PROJECT_DIR)/src/t30/helix_jpeg.h \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p $(dir $@)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T41 -fno-pie -no-pie \
		-DP2_ENCODER_SOURCE='"$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c"' \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-Wl,--wrap=open,--wrap=close,--wrap=ioctl helix_ivdc_nowait_test.c \
		$(PROJECT_DIR)/src/t30/helix_jpeg.c $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-lm -pthread -o $@

# #1221: T41 IVDC direct mode helpers (vendor libimp T41 1.2.5 values)
$(IVDC_TEST_BIN): ivdc_test.c $(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(PROJECT_DIR)/src/t40/openimp_t41_ivdc.h
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include ivdc_test.c $(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c -o $@

$(JPEG_RANGE_TEST_BIN): jpeg_range_test.c $(PROJECT_DIR)/src/hw_encoder.c \
	$(PROJECT_DIR)/src/hw_encoder.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src jpeg_range_test.c \
		$(PROJECT_DIR)/src/hw_encoder.c -no-pie -lm -o "$@"

$(JPEG_DCT_TEST_BIN): jpeg_dct_test.c $(PROJECT_DIR)/src/jpeg_dct.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $< -lm -o "$@"

$(TUNING_POLICY_TEST_BIN): tuning_policy_test.c $(PROJECT_DIR)/src/openimp_tuning.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T41 -I$(PROJECT_DIR)/include $< -pthread -o "$@"

$(TUNING_STARTUP_TEST_BIN): tuning_startup_test.c $(PROJECT_DIR)/tools/tuning_startup.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/include $< -o "$@"

$(TUNING_AWB_TEST_BIN): tuning_awb_test.c $(PROJECT_DIR)/src/openimp_tuning.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T41 -I$(PROJECT_DIR)/include \
		tuning_awb_test.c -pthread -o "$@"

$(COMMAND_TEST_BIN): command_layout_test.c \
	$(PROJECT_DIR)/src/t40/t41_command_layout.c \
	$(PROJECT_DIR)/src/t40/t41_command_layout.h \
	$(PROJECT_DIR)/src/t40/t41_command_builder.c \
	$(PROJECT_DIR)/src/t40/t41_command_builder.h \
	$(PROJECT_DIR)/src/t40/t41_hw_rate_control.c \
	$(PROJECT_DIR)/src/t40/t41_hw_rate_control.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		command_layout_test.c \
		$(PROJECT_DIR)/src/t40/t41_command_layout.c \
		$(PROJECT_DIR)/src/t40/t41_command_builder.c \
		$(PROJECT_DIR)/src/t40/t41_hw_rate_control.c \
		-o "$@"

# traces/rc_cbr_40.trc: vendor controller states, from oracle/rc_cbr_oracle.py
$(RATE_CONTROL_TEST_BIN): rate_control_test.c \
	$(PROJECT_DIR)/src/t40/t41_rate_control.c \
	$(PROJECT_DIR)/src/t40/t41_rate_control.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		rate_control_test.c \
		$(PROJECT_DIR)/src/t40/t41_rate_control.c \
		-o "$@"

$(EP1_TEST_BIN): ep1_layout_test.c \
	$(PROJECT_DIR)/src/t40/t40_ep1.c \
	$(PROJECT_DIR)/src/t40/t40_ep1.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		ep1_layout_test.c \
		$(PROJECT_DIR)/src/t40/t40_ep1.c \
		-o "$@"

# PIE: 64-bit data addresses above 4 GB show cut pointers (#2413)
$(HEVC_SCL_TEST_BIN): hevc_scaling_test.c \
	$(PROJECT_DIR)/src/t40/t40_ep1.c \
	$(PROJECT_DIR)/src/t40/t40_ep1.h \
	$(PROJECT_DIR)/src/alcodec/EncHwScalingList.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -Wno-unused-parameter -Wno-sign-compare -Wno-unused-variable -Wno-unused-but-set-variable \
		-DPLATFORM_T41 -fPIE -pie -I$(PROJECT_DIR)/src \
		hevc_scaling_test.c \
		$(PROJECT_DIR)/src/t40/t40_ep1.c \
		$(PROJECT_DIR)/src/alcodec/EncHwScalingList.c \
		-o "$@"

# scaling-list tables of T31 / T40 / T41 against traces/scaling_vendor.txt
$(SCL_VENDOR_TEST_BIN) $(SCL_VENDOR_T40_TEST_BIN): scaling_vendor_test.c \
	$(PROJECT_DIR)/src/t40/t40_ep1.c \
	$(PROJECT_DIR)/src/t40/t40_ep1.h \
	$(PROJECT_DIR)/src/alcodec/EncHwScalingList.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -Wno-unused-parameter -Wno-sign-compare \
		-DPLATFORM_$(if $(findstring t40,$(notdir $@)),T40,T41) \
		-fPIE -pie -I$(PROJECT_DIR)/src \
		scaling_vendor_test.c \
		$(PROJECT_DIR)/src/t40/t40_ep1.c \
		$(PROJECT_DIR)/src/alcodec/EncHwScalingList.c \
		-o "$@"

$(STREAM_LAYOUT_TEST_BIN): stream_layout_test.c \
	$(PROJECT_DIR)/src/t40/t41_stream_layout.c \
	$(PROJECT_DIR)/src/t40/t41_stream_layout.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		stream_layout_test.c \
		$(PROJECT_DIR)/src/t40/t41_stream_layout.c \
		-o "$@"

$(SNAP_TEST_BIN): snap_test.c $(PROJECT_DIR)/src/t40/t41_snap.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src $< -o "$@"

# FrameSource I2D (hardware rotate/flip/mirror): geometry, ioctl block,
# NV12 layout (shared with tests/t40).
$(I2D_TEST_BIN): i2d_test.c $(PROJECT_DIR)/src/t40/p1_i2d.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src $< -o "$@"

clean:
	$(RM) $(TEST_BINS)

# The P2 DMA ledger with the T41 split arena and with the T40 first fit.
$(RMEM_FIT_TEST_BIN): rmem_fit_test.c $(PROJECT_DIR)/src/t40/openimp_p2_dma.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -Wno-unused-function -D_GNU_SOURCE -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src $< -o "$@"

$(RMEM_FIT_T40_TEST_BIN): rmem_fit_test.c $(PROJECT_DIR)/src/t40/openimp_p2_dma.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -Wno-unused-function -D_GNU_SOURCE \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src $< -o "$@"

# ISP tuning pass-through (vendor control IDs and envelope).  Needs the
# vendor T41 1.2.0 headers; skipped when T41_HEADERS is not set.
ISP_OSD_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-isp-osd-test

# IMP_OSD_GetRegionLuma (vendor T41 1.1.1) on the shared OSD module against a
# transcription of the vendor loop (no IPU paths run; rmem/bind helpers stay
# unresolved on purpose, as tests/t40 osd_callback_test)
OSD_LUMA_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-osd-luma-test
osd-luma:
	mkdir -p "$(dir $(OSD_LUMA_TEST_BIN))"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T41 \
		'-D_Static_assert(c,m)=' -Wno-unused-result -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src osd_luma_test.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_osd.c $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-pthread -Wl,--unresolved-symbols=ignore-all -o "$(OSD_LUMA_TEST_BIN)"
	$(OSD_LUMA_TEST_BIN)

# #2315 IMPOSDRgnAttr caller layout (Create/Set/Get round trip of every served
# byte, guard after it, internal mosaicAttr): T40 (1772), T41 256 and T41 432
OSD_RGNATTR_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-osd-rgnattr-test
OSD_RGNATTR_CC = $(CC) -std=gnu99 -O2 -Wall -Wextra -Werror \
	'-D_Static_assert(c,m)=' -Wno-unused-result -Wno-unused-function -fno-pie -no-pie \
	-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src osd_rgnattr_test.c \
	$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -Wl,--unresolved-symbols=ignore-all
osd-rgnattr:
	mkdir -p "$(dir $(OSD_RGNATTR_TEST_BIN))"
	$(OSD_RGNATTR_CC) -DPLATFORM_T40 -o "$(OSD_RGNATTR_TEST_BIN)-t40"
	"$(OSD_RGNATTR_TEST_BIN)-t40"
	$(OSD_RGNATTR_CC) -DPLATFORM_T41 -DOPENIMP_T41_OSD_RGN_ATTR=256 -o "$(OSD_RGNATTR_TEST_BIN)-t41-256"
	"$(OSD_RGNATTR_TEST_BIN)-t41-256"
	$(OSD_RGNATTR_CC) -DPLATFORM_T41 -DOPENIMP_T41_OSD_RGN_ATTR=432 -o "$(OSD_RGNATTR_TEST_BIN)-t41-432"
	"$(OSD_RGNATTR_TEST_BIN)-t41-432"

# #889 IMP_OSD_SetRgnAttrWithTimestamp: only RECT/COVER like the vendor (T41/T32/T33 0x80020040,
# T40 -1), type checked before the handle; built for T41 and T40
OSD_TS_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-osd-ts-test
osd-ts:
	mkdir -p "$(dir $(OSD_TS_TEST_BIN))"
	for p in T41 T40; do \
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_$$p \
		'-D_Static_assert(c,m)=' -Wno-unused-result -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src osd_ts_test.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_osd.c $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-pthread -Wl,--unresolved-symbols=ignore-all -o "$(OSD_TS_TEST_BIN)-$$p" && "$(OSD_TS_TEST_BIN)-$$p" || exit 1; done

# ISP-drawn OSD region table and the 0x080000a1/0x080000a2 driver controls
# (vendor T41 libimp 1.2.6).  Needs the vendor T41 headers; skipped without.
isp-osd:
ifneq ($(T41_ISP_HEADERS),)
	mkdir -p "$(dir $(ISP_OSD_TEST_BIN))"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T41 -Wno-comment -I$(T41_ISP_HEADERS) \
		-I$(PROJECT_DIR)/src isp_osd_test.c $(PROJECT_DIR)/src/t40/openimp_t40_isp_osd.c \
		-pthread -o "$(ISP_OSD_TEST_BIN)"
	$(ISP_OSD_TEST_BIN)
else
	$(call t41_vendor_hdr_missing,t41 isp osd,T41 1.2.5/1.2.6)
endif

# IMP_ISP_SetVicDoneCbFunc / IMP_ISP_RAW_RwControl (vendor 1.2.5 codes, ioctls,
# worker threads, cancel while the driver sleeps) on a fake driver (#320).
RAWVIC_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-rawvic-test
rawvic:
ifneq ($(T41_ISP_HEADERS),)
	mkdir -p "$(dir $(RAWVIC_TEST_BIN))"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T41 -Wno-comment -I$(T41_ISP_HEADERS) \
		-DRAWVIC_HOST_TEST -I$(PROJECT_DIR)/src -fno-pie -no-pie rawvic_test.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_rawvic.c -pthread -o "$(RAWVIC_TEST_BIN)"
	$(RAWVIC_TEST_BIN)
else
	$(call t41_vendor_hdr_missing,t41 rawvic,T41 1.2.5/1.2.6)
endif

# IMP_ISP_RAW_RowControl (vendor 1.2.5 codes, payload of control 0x80000a9,
# iraw/oraw blocks, file read) on a fake driver (#1385).
RAWROW_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-rawrow-test
rawrow:
ifneq ($(T41_ISP_HEADERS),)
	mkdir -p "$(dir $(RAWROW_TEST_BIN))"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T41 -Wno-comment -I$(T41_ISP_HEADERS) \
		-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/t40 -fno-pie -no-pie rawrow_test.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_rawrow.c -o "$(RAWROW_TEST_BIN)"
	$(RAWROW_TEST_BIN)
else
	$(call t41_vendor_hdr_missing,t41 rawrow,T41 1.2.5/1.2.6)
endif

p3-controls:
ifneq ($(T41_P3_HEADERS),)
	mkdir -p "$(dir $(P3_CONTROLS_TEST_BIN))"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-comment -DPLATFORM_T41 -I$(T41_P3_HEADERS) \
		p3_controls_test.c $(PROJECT_DIR)/src/t40/openimp_p3_controls.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread \
		-o "$(P3_CONTROLS_TEST_BIN)"
	$(P3_CONTROLS_TEST_BIN)
else
	$(call t41_vendor_hdr_missing,t41 p3 controls,T41 1.2.0)
endif

# without headers these tests fail, with the opt-out they pass
.PHONY: vendor-hdr-guard
check: vendor-hdr-guard
vendor-hdr-guard:
	@for t in isp-osd rawvic rawrow p3-controls isp-mask-clip-t41 isp-mask-wire-t41; do \
		if $(MAKE) --no-print-directory $$t T41_ISP_HEADERS= T41_P3_HEADERS= \
			T40_VENDOR_HEADERS_OPTIONAL= T32_VENDOR_HEADERS_OPTIONAL= >/dev/null 2>&1; then \
			echo "FAIL: make $$t passes without vendor headers (#2225)"; exit 1; fi; \
		$(MAKE) --no-print-directory $$t T41_ISP_HEADERS= T41_P3_HEADERS= \
			T40_VENDOR_HEADERS_OPTIONAL=1 >/dev/null 2>&1 || { \
			echo "FAIL: make $$t T40_VENDOR_HEADERS_OPTIONAL=1 fails without headers"; exit 1; }; \
	done; echo "vendor-hdr-guard: missing vendor headers fail isp-osd / rawvic / rawrow / p3-controls / isp-mask-* (#2225)"

# IMP_Encoder_SetbufshareChn (vendor argument checks, return codes, stored
# value over CreateChn / DestroyChn); the test source is shared with tests/t31.
$(P2_BUFSHARE_TEST_BIN): ../t31/p2_bufshare_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T41 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 ../t31/p2_bufshare_test.c \
		$(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o $@

# unbound encoder (IMP_Encoder_Yuv*, Vbm*, InputJpege, _Ex) on a stub codec
YUV_DEPS := yuv_encode_test.c $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
	$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/include/imp/imp_encoder.h
YUV_FLAGS := -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function \
	'-D_Static_assert(c,m)=' -Wno-unused-result \
	-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/t40
YUV_LIBS := $(PROJECT_DIR)/src/openimp_profile.c \
	$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
	$(PROJECT_DIR)/src/core/imp_log_emit.c -no-pie -lpthread -lm
$(YUV_TEST_BIN): $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 yuv_encode_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(YUV_LIBS) -o $@
$(YUV_T40_TEST_BIN): $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T40 yuv_encode_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(YUV_LIBS) -o $@

# IMP_Encoder_* error codes per (call, condition): T41 vendor 1.2.6 codes, T40 -1
$(CODES_TEST_BIN): encoder_codes_test.c $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 encoder_codes_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(YUV_LIBS) -o $@
$(CODES_T40_TEST_BIN): encoder_codes_test.c $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T40 encoder_codes_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(YUV_LIBS) -o $@

# #2421: GOP length 1 after the vendor validation reaches the codec as 1
$(GOP1_TEST_BIN): gop1_glue_test.c $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 gop1_glue_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(YUV_LIBS) -o $@

# #2384: CreateChn claims misc-ivdc behind the "exists" check, releases on error
$(IVDC_CREATE_TEST_BIN): ivdc_create_test.c $(YUV_DEPS) $(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 ivdc_create_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(YUV_LIBS) -o $@

# #2356: PollingStream(chn, 0) waits without a limit (vendor sem_wait)
$(POLL0_TEST_BIN): poll_nolimit_test.c $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 poll_nolimit_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(YUV_LIBS) -o $@
$(POLL0_T40_TEST_BIN): poll_nolimit_test.c $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T40 poll_nolimit_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(YUV_LIBS) -o $@
poll-nolimit: $(POLL0_TEST_BIN) $(POLL0_T40_TEST_BIN)
	$(POLL0_TEST_BIN)
	$(POLL0_T40_TEST_BIN)

# #2543: one OSD drawing per group and frame for two channels on one FrameSource
.PHONY: osd-shared
check: osd-shared
osd-shared: osd_shared_test.c $(YUV_DEPS)
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 osd_shared_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(YUV_LIBS) -o "$(PROJECT_DIR)/build/tests/t41-osd-shared-test"
	"$(PROJECT_DIR)/build/tests/t41-osd-shared-test"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T40 osd_shared_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(YUV_LIBS) -o "$(PROJECT_DIR)/build/tests/t40-osd-shared-test"
	"$(PROJECT_DIR)/build/tests/t40-osd-shared-test"

# #2527: GetFd / Query in a second thread during StopRecvPic .. DestroyChn
$(GETFD_TEST_BIN): ../t30/getfd_restart_test.c $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 -I. '-DGETFD_STUBS="yuv_encode_test.c"' ../t30/getfd_restart_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(YUV_LIBS) -o $@
$(GETFD_T40_TEST_BIN): ../t30/getfd_restart_test.c $(YUV_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T40 -I. '-DGETFD_STUBS="yuv_encode_test.c"' ../t30/getfd_restart_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(YUV_LIBS) -o $@
getfd-restart: $(GETFD_TEST_BIN) $(GETFD_T40_TEST_BIN)
	$(GETFD_TEST_BIN)
	$(GETFD_T40_TEST_BIN)

# #1283: T41/T40 push model (Encoder-N thread encodes, PollingStream waits)
PUSH_DEPS := push_self_test.c $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
	$(PROJECT_DIR)/src/t40/t4x_unbound.c
$(PUSH_TEST_BIN): $(PUSH_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T41 push_self_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(PROJECT_DIR)/src/hw_encoder.c \
		$(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c $(YUV_LIBS) -o $@
$(PUSH_T40_TEST_BIN): $(PUSH_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(YUV_FLAGS) -DPLATFORM_T40 push_self_test.c \
		$(PROJECT_DIR)/src/t40/t4x_unbound.c $(YUV_LIBS) -o $@

# T41 audio extras: GetFrameAndRaw, Select_Codec, digital gain, EnableAlgo, Hs
audio-ext: audio_ext_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c \
	$(PROJECT_DIR)/src/t23/openimp_t23_audio_ext.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src audio_ext_test.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_audio_ext.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl \
		-o "$(PROJECT_DIR)/build/tests/t41-audio-ext-test"
	$(PROJECT_DIR)/build/tests/t41-audio-ext-test
	# #2280: EnableHs refuses a stock libaudioProcess.so (other hs ABI)
	set -e; B="$(PROJECT_DIR)/build/tests/hs-abi"; mkdir -p "$$B/neo" "$$B/stock"; \
	$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src hs_abi_test.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_audio_ext.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -Wl,--unresolved-symbols=ignore-all -o "$$B/hs-abi-test"; \
	$(CC) -shared -fPIC -O1 hs_fake_lib.c -o "$$B/neo/libaudioProcess.so"; \
	$(CC) -shared -fPIC -O1 -DHS_STOCK hs_fake_lib.c -o "$$B/stock/libaudioProcess.so"; \
	LD_LIBRARY_PATH="$$B/neo" "$$B/hs-abi-test" 0; \
	LD_LIBRARY_PATH="$$B/stock" "$$B/hs-abi-test" -1

# ExternInject channels, Dequeue/QueueBuffer, consumer hooks, Emu stubs
# issue 116: SetDefaultBinPath -> AddSensor sends the record the driver copies
bin-path: bin_path_test.c $(PROJECT_DIR)/src/t40/openimp_p1.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_$$soc \
			'-D_Static_assert(c,m)=' -no-pie \
			-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include bin_path_test.c \
			$(PROJECT_DIR)/src/openimp_testpattern.c $(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread \
			-o "$(PROJECT_DIR)/build/tests/bin-path-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/bin-path-test-$$soc" || exit 1; \
	done

fs-inject: fs_inject_test.c $(PROJECT_DIR)/src/t40/t4x_fs_inject.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_$$soc \
			'-D_Static_assert(c,m)=' \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src fs_inject_test.c \
			$(PROJECT_DIR)/src/t40/t4x_fs_inject.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -no-pie -pthread \
			-o "$(PROJECT_DIR)/build/tests/fs-inject-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/fs-inject-test-$$soc" || exit 1; \
	done

# software-mute IMP_AO_SendFrame from two threads
p3-ao-mute: p3_ao_mute_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		p3_ao_mute_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -o "$(PROJECT_DIR)/build/tests/t41-p3-ao-mute-test"
	$(PROJECT_DIR)/build/tests/t41-p3-ao-mute-test

# IMP_AO/AI_SetGain + GetGain: vendor clamp, codec ioctl, kept read-back (#1175)
p3-gain: p3_gain_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	@for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
			p3_gain_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl \
			-o "$(PROJECT_DIR)/build/tests/p3-gain-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/p3-gain-test-$$soc" || exit 1; \
	done

# T41 media memory pools: the P2 ledger (pool carve, buffers, release, no leak)
# and IMP_FrameSource_SetPool/GetPool + the capture allocation routing
fs-pool: mempool_ledger_test.c alloc_form_test.c fs_pool_test.c $(PROJECT_DIR)/src/t40/openimp_p2_dma.c $(PROJECT_DIR)/src/t40/openimp_p1.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -D_GNU_SOURCE -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src mempool_ledger_test.c \
		-o "$(PROJECT_DIR)/build/tests/t41-mempool-ledger-test"
	"$(PROJECT_DIR)/build/tests/t41-mempool-ledger-test"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -D_GNU_SOURCE -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src alloc_form_test.c \
		-o "$(PROJECT_DIR)/build/tests/t41-alloc-form-test"
	"$(PROJECT_DIR)/build/tests/t41-alloc-form-test"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T41 \
		'-D_Static_assert(c,m)=' -no-pie \
		-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include fs_pool_test.c \
		$(PROJECT_DIR)/src/openimp_testpattern.c $(PROJECT_DIR)/src/t40/openimp_t41_ivdc.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread \
		-o "$(PROJECT_DIR)/build/tests/t41-fs-pool-test"
	"$(PROJECT_DIR)/build/tests/t41-fs-pool-test"

# OSD group attributes offPos / scalex / scaley vs vendor 1.2.5 (#2441)
OSD_PLACE_SOC := t41
OSD_PLACE_LIB := 1.2.5
OSD_PLACE_DEFS := -DPLATFORM_T41
include $(PROJECT_DIR)/tests/osd_place.mk
check: osd-place

# #2495: GetStream packs per section
PACK_SECTIONS_SOC := T41
include ../t40/pack_sections.mk
check: pack-sections

# covers over the frame edges (#2447)
include $(PROJECT_DIR)/tests/osd_cover.mk
$(eval $(call osd_cover,t41,t41/vendor-1.2.5-osd-edge.txt,-DPLATFORM_T41,t23/openimp_t23_osd.c))
check: osd-cover-t41

$(eval $(call osd_lock,t41,-DOSD_T23 -DPLATFORM_T41))
check: osd-lock-t41
# and while the IPU fails (#2452)
$(eval $(call osd_mask_ipu,t41,-DPLATFORM_T41,t23/openimp_t23_osd.c,on))
check: osd-mask-ipu-t41
# ISP masks over the picture edges (#2453)
include $(PROJECT_DIR)/tests/isp_mask_clip.mk
$(eval $(call isp_mask_clip,t41,-DPLATFORM_T41 -DP1_STUB,t40/openimp_p3_controls.c,check,$(T41_P3_HEADERS)))
$(eval $(call isp_mask_wire,t41,-DPLATFORM_T41,t40/openimp_p1.c,check,$(T41_P3_HEADERS)))

# IMP_Encoder_SetPool (#2454)
ENC_POOL_SOC := t41
ENC_POOL_DEFS := -DPLATFORM_T41
ENC_POOL_SRCS := $(addprefix $(PROJECT_DIR)/src/t40/,t41_command_layout.c t41_command_builder.c t41_hw_rate_control.c t41_rate_control.c t41_stream_layout.c openimp_t41_ivdc.c)
include $(PROJECT_DIR)/tests/enc_pool.mk
check: enc-pool

# #2470: a buffer reported done but never written reaches no reader
.PHONY: unwritten-frame
check: unwritten-frame
unwritten-frame: unwritten_frame_test.c $(PROJECT_DIR)/src/t40/openimp_p1.c $(PROJECT_DIR)/src/t40/p1_unwritten.h
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) -std=gnu99 -D_GNU_SOURCE -O2 -DPLATFORM_T41 '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src unwritten_frame_test.c $(PROJECT_DIR)/src/openimp_profile.c \
		-pthread -Wl,--unresolved-symbols=ignore-all -o "$(PROJECT_DIR)/build/tests/t41-unwritten-frame-test"
	"$(PROJECT_DIR)/build/tests/t41-unwritten-frame-test"

# #2306: every reader of a channel gets every frame, on both SoCs of openimp_p1.c
.PHONY: frame-share
check: frame-share
frame-share: frame_share_test.c $(PROJECT_DIR)/src/t40/openimp_p1.c $(PROJECT_DIR)/src/t40/openimp_p1_share.h
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for s in T41 T40; do \
		$(CC) -std=gnu99 -D_GNU_SOURCE -O2 -DPLATFORM_$$s '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src frame_share_test.c $(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/core/imp_log_emit.c $(PROJECT_DIR)/src/openimp_testpattern.c \
			-pthread -Wl,--unresolved-symbols=ignore-all -o "$(PROJECT_DIR)/build/tests/$$s-frame-share-test" && \
		"$(PROJECT_DIR)/build/tests/$$s-frame-share-test" || exit 1; \
	done

# #2513: a command that never completes is given up in GetStream after 2 s
.PHONY: t41-hang
check: t41-hang
t41-hang:
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src t41_hang_test.c $(PROJECT_DIR)/src/fifo.c $(PROJECT_DIR)/src/t40/t41_stream_layout.c $(PROJECT_DIR)/src/openimp_profile.c -pthread \
		-Wl,--unresolved-symbols=ignore-all -o "$(PROJECT_DIR)/build/tests/t41-hang-test"
	timeout 60 "$(PROJECT_DIR)/build/tests/t41-hang-test"

# JPEG over IVDC: no picture can overrun the bitstream buffer (#2667).  No PIE: 32-bit addresses.
JPEG_BOUND_BIN := $(PROJECT_DIR)/build/tests/t41-ivdc-jpeg-bound-test
JPEG_BOUND_CC = $(CC) $(CFLAGS) -std=gnu99 -D_GNU_SOURCE -DPLATFORM_T41 -fno-pie -no-pie \
	-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src
.PHONY: jpeg-bound
jpeg-bound:
	@mkdir -p $(dir $(JPEG_BOUND_BIN))
	$(JPEG_BOUND_CC) -o $(JPEG_BOUND_BIN) ivdc_jpeg_bound_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -lm -pthread
	$(JPEG_BOUND_BIN)
	sh ivdc_jpeg_bound_mutants.sh "$(JPEG_BOUND_CC)"
check: jpeg-bound
