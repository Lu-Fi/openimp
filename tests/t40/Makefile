CC ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Werror
PROJECT_DIR := ../..
STREAM_LAYOUT_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-stream-layout-test

DENOISE_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-denoise-test

P2_BUFSHARE_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-p2-bufshare-test
P2_HEVC_IDR_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-p2-hevc-idr-test
.PHONY: check clean abi-layout

CAMERA_INPUT_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-camera-input-test
DELSENSOR_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-delsensor-release-test

IVS_SRC := $(PROJECT_DIR)/src/t31
IVS_FRAMEWORK_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-ivs-framework-test

QUERY_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-query-test
SEI_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-sei-test
OSD_CB_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-osd-callback-test
# OSD IPU open / error recovery and close with the last group (O-10)
OSD_IPU_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-osd-ipu-retry-test
DGAIN_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-audio-dgain-test
VOLUME_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-audio-volume-test
VOLUME41_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-audio-volume-test
CHAIN_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-audio-chain-test
CHAIN41_TEST_BIN := $(PROJECT_DIR)/build/tests/t41-audio-chain-test
I2D_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-i2d-test
# frame time stamp from the DQBUF capture time (#1667)
P1_TS_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-p1-ts-test

check: $(P1_TS_TEST_BIN) $(QUERY_TEST_BIN) $(SEI_TEST_BIN) $(OSD_CB_TEST_BIN) $(OSD_IPU_TEST_BIN) $(DGAIN_TEST_BIN) $(VOLUME_TEST_BIN) $(VOLUME41_TEST_BIN) $(CHAIN_TEST_BIN) $(CHAIN41_TEST_BIN) $(P2_BUFSHARE_TEST_BIN) $(P2_HEVC_IDR_TEST_BIN) $(STREAM_LAYOUT_TEST_BIN) $(DENOISE_TEST_BIN) $(CAMERA_INPUT_TEST_BIN) $(DELSENSOR_TEST_BIN) $(IVS_FRAMEWORK_TEST_BIN) $(I2D_TEST_BIN) p3-controls isp-osd abi-layout frame-ts frame-rc vendor-cmd fs-wait p2-pace audio-capture audio-aec algo1739 irq-host enc-settings hwrc-vendor rmem-flush rmem-lock t40-completion coherent-reuse audio-aec-race audio-ao-fx osd-exit-cycle vendor-hdr-guard avc-profile avc-create-entropy audio-enable-param audio-fx-lock audio-hpf-stock audio-pubattr
	sh check_p1_ts.sh
	$(P1_TS_TEST_BIN)
	$(QUERY_TEST_BIN)
	$(SEI_TEST_BIN)
	$(OSD_CB_TEST_BIN)
	$(OSD_IPU_TEST_BIN)
	$(DGAIN_TEST_BIN)
	$(VOLUME_TEST_BIN)
	$(VOLUME41_TEST_BIN)
	$(CHAIN_TEST_BIN)
	$(CHAIN41_TEST_BIN)
	$(P2_BUFSHARE_TEST_BIN)
	$(P2_HEVC_IDR_TEST_BIN)
	$(STREAM_LAYOUT_TEST_BIN)
	$(DENOISE_TEST_BIN)
	$(CAMERA_INPUT_TEST_BIN)
	$(DELSENSOR_TEST_BIN)
	sh framechan_open.sh
	$(IVS_FRAMEWORK_TEST_BIN)
	$(I2D_TEST_BIN)

# IVS framework and move algorithm with the T40 1.3.1 ABI (IMPFrameInfo 0x30,
# pool at 0x20, timestamp at 0x28); the test source is shared with tests/t23.
$(IVS_FRAMEWORK_TEST_BIN): ../t23/ivs_framework_test.c $(IVS_SRC)/openimp_t31_ivs.c \
	$(IVS_SRC)/openimp_t31_ivs_move.c $(IVS_SRC)/openimp_ivs_move_v2.c $(IVS_SRC)/openimp_t31_ivs_abi.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(IVS_SRC) \
		../t23/ivs_framework_test.c $(IVS_SRC)/openimp_t31_ivs.c \
		$(IVS_SRC)/openimp_t31_ivs_move.c $(IVS_SRC)/openimp_ivs_move_v2.c -pthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

# Vendor headers for p3-controls / isp-osd / osd-exit-cycle: T40 1.3.1 / T41 1.2.6 en of
# ingenic-sdk-tg (or T40_HEADERS / T41_HEADERS).  They are part of the
# gate: missing headers fail the step (#2225 rule).  T40_VENDOR_HEADERS_OPTIONAL=1
# turns that into a warning for hosts that cannot have the headers; never set
# it where `make check` is the gate.
OSD_EXIT_SDK := /mnt/NVMe/git/ingenic-sdk-tg
OSD_EXIT_T40_H := $(or $(T40_HEADERS),$(patsubst %/imp,%,$(wildcard $(OSD_EXIT_SDK)/sdk/ISVP-T40-1.3.1-20240803/ISVP-T40-1.3.1-20240803/sdk/Ingenic-SDK-T40-1.3.1-20240803-en/sdk/include/imp)))
OSD_EXIT_T41_H := $(or $(T41_HEADERS),$(patsubst %/imp,%,$(wildcard $(OSD_EXIT_SDK)/T41_TOMCAT_20260204/T41_TOMCAT_20260204/SDK_20260204/ISVP-T41-1.2.6-20260204.x/ISVP-T41-1.2.6-20260204/software/board/Ingenic-SDK-T41.x/Ingenic-SDK-T41/media/en/include/imp)))
define t40_vendor_hdr_missing
	@echo "$(if $(T40_VENDOR_HEADERS_OPTIONAL),WARNING,ERROR): $(1) test SKIPPED: no vendor headers (set $(2) to the vendor $(3) en headers, #2225)"
	@$(if $(T40_VENDOR_HEADERS_OPTIONAL),true,false)
endef

.PHONY: p3-controls
P3_CONTROLS_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-p3-controls-test

# ISP tuning controls with the vendor T40 control numbers (request envelope,
# pass-through, CCM conversion).  Needs the vendor T40 1.3.1 headers.
p3-controls:
ifneq ($(OSD_EXIT_T40_H),)
	mkdir -p "$(dir $(P3_CONTROLS_TEST_BIN))"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 -I$(OSD_EXIT_T40_H) \
		p3_controls_test.c $(PROJECT_DIR)/src/t40/openimp_p3_controls.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread \
		-o "$(P3_CONTROLS_TEST_BIN)"
	$(P3_CONTROLS_TEST_BIN)
else
	$(call t40_vendor_hdr_missing,t40 p3 controls,T40_HEADERS,T40 1.3.1)
endif

.PHONY: isp-osd
ISP_OSD_TEST_BIN := $(PROJECT_DIR)/build/tests/t40-isp-osd-test

# ISP-drawn OSD region table and the 0x080000a2 driver control (vendor T40
# libimp 1.3.x).  Needs the vendor T40 1.3.1 headers.
isp-osd:
ifneq ($(OSD_EXIT_T40_H),)
	mkdir -p "$(dir $(ISP_OSD_TEST_BIN))"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 -I$(OSD_EXIT_T40_H) \
		-I$(PROJECT_DIR)/src isp_osd_test.c $(PROJECT_DIR)/src/t40/openimp_t40_isp_osd.c \
		-pthread -o "$(ISP_OSD_TEST_BIN)"
	$(ISP_OSD_TEST_BIN)
else
	$(call t40_vendor_hdr_missing,t40 isp osd,T40_HEADERS,T40 1.3.1)
endif

# IMP_System_Exit/Init cycles with an undestroyed ISP OSD region: OSDExit
# must call IMP_OSD_Exit_ISP on T40 and T41 (O-34).  Headers: see isp-osd.
OSD_EXIT_TEST_BIN := $(PROJECT_DIR)/build/tests/osd-exit-cycle-test
.PHONY: osd-exit-cycle
osd-exit-cycle:
	@mkdir -p "$(dir $(OSD_EXIT_TEST_BIN))"
	@set -e; for p in T40 T41; do \
		if [ $$p = T40 ]; then h="$(OSD_EXIT_T40_H)"; else h="$(OSD_EXIT_T41_H)"; fi; \
		if [ -z "$$h" ]; then \
			echo "$(if $(T40_VENDOR_HEADERS_OPTIONAL),WARNING,ERROR): osd exit cycle $$p test SKIPPED: no vendor headers (set $${p}_HEADERS, #2225)"; \
			$(if $(T40_VENDOR_HEADERS_OPTIONAL),continue,exit 1); fi; \
		$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-comment -D_GNU_SOURCE -DPLATFORM_$$p \
			'-D_Static_assert(c,m)=' -I"$$h" -I$(PROJECT_DIR)/src osd_exit_cycle_test.c \
			$(PROJECT_DIR)/src/t40/openimp_p0.c $(PROJECT_DIR)/src/t40/openimp_t40_isp_osd.c \
			-pthread -o "$(OSD_EXIT_TEST_BIN)-$$p"; \
		"$(OSD_EXIT_TEST_BIN)-$$p"; \
	done

# #2225 rule guard: without headers these tests fail, with the
# opt-out they pass
.PHONY: vendor-hdr-guard
vendor-hdr-guard:
	@for t in p3-controls isp-osd osd-exit-cycle isp-mask-clip-t40 isp-mask-wire-t40 mask-gap; do \
		if $(MAKE) --no-print-directory $$t OSD_EXIT_T40_H= OSD_EXIT_T41_H= \
			T40_VENDOR_HEADERS_OPTIONAL= >/dev/null 2>&1; then \
			echo "FAIL: make $$t passes without vendor headers (#2225)"; exit 1; fi; \
		$(MAKE) --no-print-directory $$t OSD_EXIT_T40_H= OSD_EXIT_T41_H= \
			T40_VENDOR_HEADERS_OPTIONAL=1 >/dev/null 2>&1 || { \
			echo "FAIL: make $$t T40_VENDOR_HEADERS_OPTIONAL=1 fails without headers"; exit 1; }; \
	done; echo "vendor-hdr-guard: missing vendor headers fail p3-controls / isp-osd / osd-exit-cycle / isp-mask-* (#2225)"

# Encoder_Query status block (vendor T40 1.3.1 semantics), host only
$(QUERY_TEST_BIN): query_test.c $(PROJECT_DIR)/src/t40/p2_query.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src query_test.c -o "$@"

# SetChnSeiAttr SEI NAL and the AU check that accepts it, host only
$(SEI_TEST_BIN): sei_test.c $(PROJECT_DIR)/src/t40/t40_sei.h \
	$(PROJECT_DIR)/src/t40/t31_stream_layout.c $(PROJECT_DIR)/src/t40/t31_stream_layout.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -I$(PROJECT_DIR)/src \
		sei_test.c $(PROJECT_DIR)/src/t40/t31_stream_layout.c -o "$@"

# OSD_SetGroupCallback on the shared OSD module (no IPU paths run; the
# rmem/bind helpers stay unresolved on purpose)
$(OSD_CB_TEST_BIN): osd_callback_test.c $(PROJECT_DIR)/src/t23/openimp_t23_osd.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 \
		'-D_Static_assert(c,m)=' -Wno-unused-result -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src osd_callback_test.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_osd.c $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-pthread -Wl,--unresolved-symbols=ignore-all -o "$@"

$(OSD_IPU_TEST_BIN): osd_ipu_retry_test.c $(PROJECT_DIR)/src/t23/openimp_t23_osd.c \
	$(PROJECT_DIR)/src/t23/openimp_t23_osd_ipu.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 \
		'-D_Static_assert(c,m)=' -Wno-unused-result -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src osd_ipu_retry_test.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_osd.c $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-pthread -Wl,--wrap=open,--wrap=close,--wrap=ioctl \
		-Wl,--unresolved-symbols=ignore-all -o "$@"

# AI/AO digital gain, the driver ioctl faked (no audio device)
$(DGAIN_TEST_BIN): audio_dgain_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		audio_dgain_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -o "$@"

# #518/#519: AI/AO software volume (vendor pow curve), the driver ioctl faked
$(VOLUME_TEST_BIN): audio_volume_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		audio_volume_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm -o "$@"

# #585: the same software volume on T41 (vendor 1.2.5)
$(VOLUME41_TEST_BIN): audio_volume_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		audio_volume_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm -o "$@"

# #591: AI record chain order NS, AGC, HPF, howling suppression, volume (vendor T40 1.3.1 / T41 1.2.5)
$(CHAIN_TEST_BIN): audio_chain_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		audio_chain_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm -o "$@"

$(CHAIN41_TEST_BIN): audio_chain_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-function -DPLATFORM_T41 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		audio_chain_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm -o "$@"

# #409: AI capture thread from EnableChn, stub driver with a backlog (T40 + T41 build)
.PHONY: audio-capture
audio-capture: audio_capture_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src audio_capture_test.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl \
			-o "$(PROJECT_DIR)/build/tests/audio-capture-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/audio-capture-test-$$soc" || exit 1; \
	done

# #2272 / #2273: AO AGC/HPF own state applied in SendFrame (not the AI
# chain), AI PollingFrame waits up to the timeout.  T40 + T41.
.PHONY: audio-ao-fx
audio-ao-fx: audio_ao_fx_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src audio_ao_fx_test.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm \
			-o "$(PROJECT_DIR)/build/tests/audio-ao-fx-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/audio-ao-fx-test-$$soc" || exit 1; \
	done

# #2360: AI/AO Enable sends SET_PARAM before ENABLE_STREAM (oss3 zeroes the
# rate on disable; Disable + Enable divided by zero).  T40 + T41.
.PHONY: audio-enable-param
audio-enable-param: audio_enable_param_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src audio_enable_param_test.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm \
			-o "$(PROJECT_DIR)/build/tests/audio-enable-param-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/audio-enable-param-test-$$soc" || exit 1; \
	done

# #2362: effects library load failure path, p3_fx_lock around Enable/Disable
# Ns/Agc/Hpf vs the GetFrame chain.  T40 + T41.
.PHONY: audio-fx-lock
audio-fx-lock: audio_fx_lock_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src audio_fx_lock_test.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm \
			-o "$(PROJECT_DIR)/build/tests/audio-fx-lock-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/audio-fx-lock-test-$$soc" || exit 1; \
	done

# #2361: HPF state for the stock libaudioProcess (coefficient pointer at
# +12, vendor _ai/_ao_InitializeFilter layout).  T40 + T41.
.PHONY: audio-hpf-stock
audio-hpf-stock: audio_hpf_stock_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src audio_hpf_stock_test.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm \
			-o "$(PROJECT_DIR)/build/tests/audio-hpf-stock-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/audio-hpf-stock-test-$$soc" || exit 1; \
	done

# #2364: IMP_AI_SetPubAttr vendor checks (chnCnt vs sound mode, n x 10 ms).
.PHONY: audio-pubattr
audio-pubattr: audio_pubattr_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src audio_pubattr_test.c \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm \
			-o "$(PROJECT_DIR)/build/tests/audio-pubattr-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/audio-pubattr-test-$$soc" || exit 1; \
	done

# #1930: IMP_AI_EnableAec cancels a known echo end to end (reference
# pointer in GET_STREAM, frame/reference alignment, libaudioProcess AEC entry
# points over the WebRTC AECM stand-in; ERLE off ~0, on >= 20 dB, near end alone +-3 dB).  T40 + T41.
.PHONY: audio-aec
AEC_STANDIN := $(PROJECT_DIR)/build/tests/libaudioProcess-aec-standin.so
audio-aec: audio_aec_test.c aec_standin_lib.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c \
	$(PROJECT_DIR)/src/t40/openimp_p3_aec.inc $(PROJECT_DIR)/src/audio/openimp_aec.c
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -shared -fPIC \
		-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/audio \
		aec_standin_lib.c $(PROJECT_DIR)/src/audio/openimp_aec.c -lm -o "$(AEC_STANDIN)"
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_$$soc \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
			audio_aec_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm \
			-o "$(PROJECT_DIR)/build/tests/audio-aec-test-$$soc" && \
		AEC_TEST_LIB="$(AEC_STANDIN)" "$(PROJECT_DIR)/build/tests/audio-aec-test-$$soc" || exit 1; \
	done

# #2223 / #2224: AEC process vs free under the AEC lock (two threads, GetFrame
# loop vs EnableAec/DisableAec loop; fails on the unlocked code), stereo
# aecChn lane, vendor SetChnParam range checks, AMIC_DISABLE_AEC after a ring
# failure.  Every P3 SoC (one shared openimp_p3_aec.inc).
.PHONY: audio-aec-race
audio-aec-race: audio_aec_race_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c \
	$(PROJECT_DIR)/src/t40/openimp_p3_aec.inc
	mkdir -p "$(PROJECT_DIR)/build/tests"
	for soc in T40 T41 T32 T33; do \
		def="-DPLATFORM_$$soc"; [ $$soc = T33 ] && def="-DPLATFORM_T32 -DPLATFORM_T33"; \
		$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function $$def \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -rdynamic \
			audio_aec_race_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm \
			-o "$(PROJECT_DIR)/build/tests/audio-aec-race-test-$$soc" && \
		"$(PROJECT_DIR)/build/tests/audio-aec-race-test-$$soc" || exit 1; \
	done

# host-only: private ioctl fixture, no camera
$(CAMERA_INPUT_TEST_BIN): camera_input_test.c $(PROJECT_DIR)/src/t40/openimp_p1.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		camera_input_test.c $(PROJECT_DIR)/src/openimp_testpattern.c $(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread -o "$@"

# host-only: IMP_ISP_DelSensor ioctl order (openimp #1437)
$(DELSENSOR_TEST_BIN): delsensor_release_test.c $(PROJECT_DIR)/src/t40/openimp_p1.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		delsensor_release_test.c $(PROJECT_DIR)/src/openimp_testpattern.c $(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread -o "$@"

$(STREAM_LAYOUT_TEST_BIN): stream_layout_test.c \
	$(PROJECT_DIR)/src/t40/t40_stream_layout.c \
	$(PROJECT_DIR)/src/t40/t40_stream_layout.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		stream_layout_test.c \
		$(PROJECT_DIR)/src/t40/t40_stream_layout.c \
		-o "$@"

$(DENOISE_TEST_BIN): denoise_test.c $(PROJECT_DIR)/src/t40/p2_denoise.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src denoise_test.c -o "$@"

clean:
	$(RM) $(STREAM_LAYOUT_TEST_BIN) $(DENOISE_TEST_BIN) $(CAMERA_INPUT_TEST_BIN) $(P3_CONTROLS_TEST_BIN) $(ISP_OSD_TEST_BIN) $(IVS_FRAMEWORK_TEST_BIN)

# Struct sizes and offsets against the vendor T40 1.3.1 headers and OpenIMP's
# own T40 ABI headers.  Compile-only with a 32-bit MIPS compiler; skipped when
# T40_CC is missing.
T40_CC ?= mipsel-linux-gcc
abi-layout:
ifeq ($(shell command -v $(T40_CC) 2>/dev/null),)
	@echo "t40 abi layout test skipped ($(T40_CC) not found; set T40_CC to a 32-bit MIPS compiler)"
else
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(T40_CC) -std=gnu99 -Wall -Wextra -Werror -DPLATFORM_T40 -I$(PROJECT_DIR)/src \
		-c abi_internal_test.c -o "$(PROJECT_DIR)/build/tests/t40-abi-internal.o"
ifneq ($(OSD_EXIT_T40_H),)
	$(T40_CC) -std=gnu99 -Wall -Wextra -Werror -I$(OSD_EXIT_T40_H) \
		-c abi_layout_test.c -o "$(PROJECT_DIR)/build/tests/t40-abi-layout.o"
	@echo "t40 abi layout: vendor headers and OpenIMP headers agree"
else
	$(call t40_vendor_hdr_missing,t40 abi layout,T40_HEADERS,T40 1.3.1)
endif
endif

.PHONY: frame-ts
frame-ts:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 -I$(PROJECT_DIR)/src \
		codec_frame_ts_test.c -o $(PROJECT_DIR)/build/tests/t40-frame-ts-test
	$(PROJECT_DIR)/build/tests/t40-frame-ts-test

# Frame-level rate control: the T31 Allegro core driven as codec-t40.c
# drives it (AU size feedback, no status registers); the T40 build must
# link it, or the library silently ships with unresolved RC symbols.
.PHONY: vendor-cmd
vendor-cmd:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 -I$(PROJECT_DIR)/src \
		vendor_cmd_test.c $(PROJECT_DIR)/src/t40/t40_ep1.c \
		-o $(PROJECT_DIR)/build/tests/t40-vendor-cmd-test
	$(PROJECT_DIR)/build/tests/t40-vendor-cmd-test

.PHONY: irq-host
# E1a-01/E1a-13: the real codec-t40.c on the host with a fake /dev/avpu:
# one shared IRQ waiter for two channels, destroying the first keeps the
# second's completions, an IRQ without owner reaches no (freed) context.
# 64-bit host: the 32-bit ABI asserts are not meaningful here.
irq-host:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src irq_host_test.c -pthread \
		-Wl,--wrap=pthread_create -Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t40-irq-host-test
	timeout 60 $(PROJECT_DIR)/build/tests/t40-irq-host-test

.PHONY: enc-settings
# #2281 (E1a-02): ROI windows/map and the T40 SEI set between CreateChn and
# the first picture survive the lazy AVPU context reset (T40, T41, T31).
enc-settings:
	mkdir -p $(PROJECT_DIR)/build/tests
	for p in T40 T41 T31; do \
		$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src enc_settings_host_test.c -pthread \
			-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/enc-settings-$$p || exit 1; \
		$(PROJECT_DIR)/build/tests/enc-settings-$$p || exit 1; \
	done

.PHONY: hwrc-vendor
# #2382 (E1b-59): T40 EP3 Q20 words 2 / 4 without pMaxPictureSize (vendor
# 1.3.1 PreprocessHwRateCtrl); #2380: T41 run-time maximum on a channel
# created without one is applied (beyond vendor); #2405: run-time
# SetBitRate updates the maximum as the vendor (CBR: target).
hwrc-vendor:
	mkdir -p $(PROJECT_DIR)/build/tests
	for p in T40 T41; do \
		$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src hwrc_vendor_host_test.c $(PROJECT_DIR)/src/t40/t41_hw_rate_control.c \
			$(PROJECT_DIR)/src/t40/t31_al_rc.c -pthread \
			-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/hwrc-vendor-$$p || exit 1; \
		$(PROJECT_DIR)/build/tests/hwrc-vendor-$$p || exit 1; \
	done

.PHONY: rmem-flush
# #2286 (E1a-15): rmem cache syncs stay inside the rmem mapping (T40, T41).
rmem-flush:
	mkdir -p $(PROJECT_DIR)/build/tests
	for p in T40 T41; do \
		$(CC) -std=gnu99 -O2 -Wall -Wextra -Wno-unused-function -D_GNU_SOURCE -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src rmem_flush_test.c \
			-o $(PROJECT_DIR)/build/tests/rmem-flush-$$p || exit 1; \
		$(PROJECT_DIR)/build/tests/rmem-flush-$$p || exit 1; \
	done

.PHONY: rmem-lock
# #2458: the allocator lock is not held across the cache ioctl (T40, T41).
rmem-lock:
	mkdir -p $(PROJECT_DIR)/build/tests
	for p in T40 T41; do \
		$(CC) -std=gnu99 -O2 -Wall -Wextra -Wno-unused-function -D_GNU_SOURCE -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src rmem_lock_test.c -pthread \
			-o $(PROJECT_DIR)/build/tests/rmem-lock-$$p || exit 1; \
		$(PROJECT_DIR)/build/tests/rmem-lock-$$p || exit 1; \
	done

.PHONY: t40-completion
# #2288 (E1a-30): the real codec-t40.c refuses a T40 completion whose 0x8304
# payload count is 0 or larger than the stream buffer (as T31 / T41).
t40-completion:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src t40_completion_test.c $(PROJECT_DIR)/src/t40/t40_stream_layout.c $(PROJECT_DIR)/src/openimp_profile.c -pthread \
		-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t40-completion-test
	timeout 60 $(PROJECT_DIR)/build/tests/t40-completion-test

.PHONY: coherent-reuse
# #2290 (E1a-35): GET_DMA_MMAP buffers of a destroyed channel are reused
# while another pool user keeps /dev/avpu open (T31, T40, T41).
coherent-reuse:
	mkdir -p $(PROJECT_DIR)/build/tests
	for p in T31 T40 T41; do \
		$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src coherent_reuse_test.c \
			$(PROJECT_DIR)/src/device_pool.c $(PROJECT_DIR)/src/openimp_profile.c -pthread \
			-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/coherent-reuse-$$p || exit 1; \
		timeout 60 $(PROJECT_DIR)/build/tests/coherent-reuse-$$p || exit 1; \
		timeout 60 $(PROJECT_DIR)/build/tests/coherent-reuse-$$p free || exit 1; \
	done

.PHONY: fs-hold
check: fs-hold
fs-hold:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O2 -w -DPLATFORM_T40 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		framesource_hold_test.c $(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/core/imp_log_emit.c $(PROJECT_DIR)/src/openimp_testpattern.c -pthread \
		-o $(PROJECT_DIR)/build/tests/t40-fs-hold-test
	$(PROJECT_DIR)/build/tests/t40-fs-hold-test

.PHONY: fs-wait
fs-wait:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O2 -w -DPLATFORM_T40 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		framesource_wait_test.c $(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/core/imp_log_emit.c $(PROJECT_DIR)/src/openimp_testpattern.c -pthread \
		-o $(PROJECT_DIR)/build/tests/t40-fs-wait-test
	$(PROJECT_DIR)/build/tests/t40-fs-wait-test

.PHONY: p2-pace
p2-pace:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror p2_pace_test.c -o $(PROJECT_DIR)/build/tests/t40-p2-pace-test
	$(PROJECT_DIR)/build/tests/t40-p2-pace-test
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -I$(PROJECT_DIR)/src p2_fps_mask_test.c -o $(PROJECT_DIR)/build/tests/p2-fps-mask-test
	$(PROJECT_DIR)/build/tests/p2-fps-mask-test

.PHONY: sw-fallback
check: sw-fallback
# #2283: no grey software H.264 after a failed hardware start (T31, T23, T40)
sw-fallback:
	mkdir -p $(PROJECT_DIR)/build/tests
	set -e; for p in T31 T23 T40; do \
		$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src sw_fallback_host_test.c $(PROJECT_DIR)/src/openimp_profile.c -pthread \
			-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t40-sw-fallback-$$p; \
		echo "PLATFORM_$$p:"; timeout 30 $(PROJECT_DIR)/build/tests/t40-sw-fallback-$$p; \
	done


.PHONY: mempool
check: mempool
mempool:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -Wall -Wextra -Werror -I$(PROJECT_DIR)/src mempool_test.c -pthread \
		-o $(PROJECT_DIR)/build/tests/t40-mempool-test
	$(PROJECT_DIR)/build/tests/t40-mempool-test
	# #2450: the pool ledger and SetPool / GetPool + buffer routing with the T40 codes (sources shared with tests/t41)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -D_GNU_SOURCE -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src ../t41/mempool_ledger_test.c \
		-o $(PROJECT_DIR)/build/tests/t40-mempool-ledger-test
	$(PROJECT_DIR)/build/tests/t40-mempool-ledger-test
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 '-D_Static_assert(c,m)=' -no-pie \
		-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include ../t41/fs_pool_test.c \
		$(PROJECT_DIR)/src/openimp_testpattern.c $(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread \
		-o $(PROJECT_DIR)/build/tests/t40-fs-pool-test
	$(PROJECT_DIR)/build/tests/t40-fs-pool-test

.PHONY: avc-profile
avc-profile:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -I$(PROJECT_DIR)/src \
		avc_profile_test.c -o $(PROJECT_DIR)/build/tests/t40-avc-profile-test
	$(PROJECT_DIR)/build/tests/t40-avc-profile-test

.PHONY: avc-cavlc-splice
check: avc-cavlc-splice
# #2248: CAVLC slice-header splice against vendor values, the real codec-t40.c.
avc-cavlc-splice:
	mkdir -p $(PROJECT_DIR)/build/tests
	for p in T31 T40 T41; do \
		$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src avc_cavlc_splice_test.c \
			$(addprefix $(PROJECT_DIR)/src/t40/t41_,command_builder.c command_layout.c stream_layout.c rate_control.c hw_rate_control.c) -pthread \
			-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/avc-cavlc-splice-$$p || exit 1; \
		timeout 60 $(PROJECT_DIR)/build/tests/avc-cavlc-splice-$$p || exit 1; \
	done

.PHONY: avc-create-entropy
avc-create-entropy:
	mkdir -p $(PROJECT_DIR)/build/tests
	grep -qF 'enc->entropy_mode = (profile_idc == IMP_ENC_AVC_PROFILE_IDC_BASELINE) ? 0u : 1u;' $(PROJECT_DIR)/src/t40/codec-t40.c
	grep -qF 'enc->entropy_mode = (mode == 2) ? 1u : 0u;' $(PROJECT_DIR)/src/t40/codec-t40.c
	for soc in T40 T41; do \
		$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_$$soc '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
			avc_create_entropy_test.c $(PROJECT_DIR)/src/t40/openimp_avc.c \
			-o $(PROJECT_DIR)/build/tests/t40-avc-create-entropy-$$soc && \
		$(PROJECT_DIR)/build/tests/t40-avc-create-entropy-$$soc || exit 1; \
	done

.PHONY: codec-create-cleanup
check: codec-create-cleanup
# #2334 (E1a-07b/c): the real codec-t40.c Create / Destroy leave no fd and (T23 / T30) no live ud_lock behind.
codec-create-cleanup:
	mkdir -p $(PROJECT_DIR)/build/tests
	for p in T40 T41 T31 T30 T23; do \
		$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_$$p \
			-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src codec_create_cleanup_test.c codec_create_cleanup_stubs.c $(PROJECT_DIR)/src/fifo.c -pthread \
			-Wl,--wrap=pthread_mutex_init,--wrap=pthread_mutex_destroy,--wrap=free,--unresolved-symbols=ignore-all \
			-o $(PROJECT_DIR)/build/tests/codec-create-cleanup-$$p || exit 1; \
		timeout 60 $(PROJECT_DIR)/build/tests/codec-create-cleanup-$$p || exit 1; \
	done

.PHONY: frame-rc
frame-rc:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 -I$(PROJECT_DIR)/src \
		frame_rc_test.c $(PROJECT_DIR)/src/t40/t31_al_rc.c -lm \
		-o $(PROJECT_DIR)/build/tests/t40-frame-rc-test
	$(PROJECT_DIR)/build/tests/t40-frame-rc-test
	grep -q 't31_rate_control t31_al_rc' $(PROJECT_DIR)/build-t40.sh

# IMP_Encoder_SetbufshareChn (vendor argument checks, return codes, stored
# value over CreateChn / DestroyChn); the test source is shared with tests/t31.
$(P2_BUFSHARE_TEST_BIN): ../t31/p2_bufshare_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T40 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 ../t31/p2_bufshare_test.c \
		$(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o $@

# #2213: H.265 IDR/TRAIL pack metadata from the codec's frame_type; only
# GetStream on an already completed stream runs, so the unused codec/OSD
# entry points stay unresolved.
$(P2_HEVC_IDR_TEST_BIN): p2_hevc_idr_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T40 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 p2_hevc_idr_test.c \
		$(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -Wl,--unresolved-symbols=ignore-in-object-files \
		-lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o $@

# FrameSource I2D (hardware rotate/flip/mirror), source shared with tests/t41.
$(I2D_TEST_BIN): ../t41/i2d_test.c $(PROJECT_DIR)/src/t40/p1_i2d.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src $< -o "$@"

$(P1_TS_TEST_BIN): p1_ts_test.c $(PROJECT_DIR)/src/t40/openimp_p1_ts.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src -o $@ p1_ts_test.c

# #1739: T40 custom AWB registration (vendor 0xc0045425 with a request buffer, worker, close) against a fake driver
.PHONY: algo1739
ALGO1739_BIN := $(PROJECT_DIR)/build/tests/t40-algo1739-test
algo1739: algo1739_test.c $(PROJECT_DIR)/src/t40/openimp_p1_algo.c algo1739_inc/imp/imp_isp.h
	mkdir -p "$(PROJECT_DIR)/build/tests"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T40 -Ialgo1739_inc -I$(PROJECT_DIR)/src algo1739_test.c -lpthread -o $(ALGO1739_BIN)
	$(ALGO1739_BIN)

# OSD group attributes offPos / scalex / scaley vs vendor 1.3.1 (#2441)
OSD_PLACE_SOC := t40
OSD_PLACE_LIB := 1.3.1
OSD_PLACE_DEFS := -DPLATFORM_T40
include $(PROJECT_DIR)/tests/osd_place.mk
check: osd-place

# #2495: GetStream packs per section (T40 build here, T41 build in tests/t41)
include pack_sections.mk
check: pack-sections

# covers over the frame edges (#2447)
include $(PROJECT_DIR)/tests/osd_cover.mk
$(eval $(call osd_cover,t40,t40/vendor-1.3.1-osd-edge.txt,-DPLATFORM_T40,t23/openimp_t23_osd.c))
check: osd-cover-t40

$(eval $(call osd_lock,t40,-DOSD_T23 -DPLATFORM_T40))
check: osd-lock-t40
# and while the IPU fails (#2452)
$(eval $(call osd_mask_ipu,t40,-DPLATFORM_T40,t23/openimp_t23_osd.c,on))
check: osd-mask-ipu-t40
# ISP masks over the picture edges (#2453)
include $(PROJECT_DIR)/tests/isp_mask_clip.mk
$(eval $(call isp_mask_clip,t40,-DPLATFORM_T40 -DP1_STUB,t40/openimp_p3_controls.c,check,$(OSD_EXIT_T40_H)))
$(eval $(call isp_mask_wire,t40,-DPLATFORM_T40,t40/openimp_p1.c,check,$(OSD_EXIT_T40_H)))

# IMP_Encoder_SetPool (#2454)
ENC_POOL_SOC := t40
ENC_POOL_DEFS := -DPLATFORM_T40
include $(PROJECT_DIR)/tests/enc_pool.mk
check: enc-pool
# no frame without the ISP masks reaches a reader (#2465); 32-bit frame addresses: -no-pie, checked by the test
.PHONY: mask-gap
check: mask-gap
ifeq ($(OSD_EXIT_T40_H),)
mask-gap:
	$(call t40_vendor_hdr_missing,t40 mask gap,T40_HEADERS,T40 1.3.1)
else
mask-gap:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -D_GNU_SOURCE -O2 -DPLATFORM_T40 '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		-I$(OSD_EXIT_T40_H) -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/isp \
		mask_gap_test.c $(PROJECT_DIR)/src/t40/openimp_p3_controls.c $(PROJECT_DIR)/src/openimp_profile.c \
		-pthread -lm -Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t40-mask-gap-test
	$(PROJECT_DIR)/build/tests/t40-mask-gap-test
endif

# #2470: a buffer reported done but never written reaches no reader (source shared with tests/t41)
.PHONY: unwritten-frame
check: unwritten-frame
unwritten-frame:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -D_GNU_SOURCE -O2 -DPLATFORM_T40 '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src ../t41/unwritten_frame_test.c $(PROJECT_DIR)/src/openimp_profile.c \
		-pthread -Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t40-unwritten-frame-test
	$(PROJECT_DIR)/build/tests/t40-unwritten-frame-test

# #2473: a channel start needs no second thread for DQBUF, a lock waiter sleeps
.PHONY: restart-dqbuf
check: restart-dqbuf
restart-dqbuf:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -D_GNU_SOURCE -O2 -DPLATFORM_T40 '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src restart_dqbuf_test.c $(PROJECT_DIR)/src/openimp_profile.c \
		-pthread -Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t40-restart-dqbuf-test
	$(PROJECT_DIR)/build/tests/t40-restart-dqbuf-test

.PHONY: t40-lost-irq
# #2285 / #2292: IRQ without a writeback, lost IRQ, lost completion on T40
t40-lost-irq:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_T40 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src t40_lost_irq_test.c $(PROJECT_DIR)/src/fifo.c $(PROJECT_DIR)/src/t40/t40_stream_layout.c $(PROJECT_DIR)/src/openimp_profile.c -pthread \
		-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t40-lost-irq-test
	timeout 60 $(PROJECT_DIR)/build/tests/t40-lost-irq-test
check: t40-lost-irq
