CC ?= cc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function \
	-Wno-cast-function-type
PROJECT_DIR := ../..
BUILD := $(PROJECT_DIR)/build/tests
ISP_TUNING_TEST_BIN := $(BUILD)/t23-isp-tuning-test
ACODEC_TEST_BIN := $(BUILD)/t23-acodec-test
ZERO_COPY_TEST_BIN := $(BUILD)/t23-helix-zero-copy-test
FAKE_HELIXD_BIN := $(BUILD)/t23-fake-helixd
IVS_SRC := $(PROJECT_DIR)/src/t31
IVS_DEPS := $(IVS_SRC)/openimp_t31_ivs_move.c $(IVS_SRC)/openimp_t31_ivs_move.h \
	$(IVS_SRC)/openimp_ivs_move_v2.c $(IVS_SRC)/openimp_ivs_move_v2.h \
	$(IVS_SRC)/openimp_t31_ivs_abi.h
IVS_DIGEST_T31 := $(BUILD)/t23-ivs-digest-t31abi
IVS_DIGEST_T23 := $(BUILD)/t23-ivs-digest-t23abi
IVS_FRAMEWORK := $(BUILD)/t23-ivs-framework-test
IVS_MOVE_V2 := $(BUILD)/t23-ivs-move-v2-test
JPEG_QL := $(BUILD)/t23-jpeg-ql-test
HELIX_DESCRIPTOR := $(BUILD)/t23-helix-descriptor-test
HELIX_STREAM := $(BUILD)/t23-helix-stream-test
RMEM_LAYOUT := $(BUILD)/t23-rmem-layout-test
OSD_PACK := $(BUILD)/t23-osd-pack-test
# OSD / IVS review findings (#2342): System_Exit, codes, bounds, ISP OSD
REVIEW2342 := $(BUILD)/t23-review2342-test
JPEGDEC_CLI := $(BUILD)/t23-jpegdec-cli
AUDIO_ABI := $(BUILD)/t23-audio-abi-test
P2_ROI := $(BUILD)/t23-p2-roi-test
HEVC_POLICY := $(BUILD)/t23-hevc-policy-test
FRAMELOSS := $(BUILD)/t23-frameloss-test
P2_MULTISECTION := $(BUILD)/t23-p2-multisection-test
IVDC := $(BUILD)/t23-ivdc-test
IVDC_PACE := $(BUILD)/t23-ivdc-pace-test
ENC_RATE := $(BUILD)/t23-enc-rate-test
FAIR_LOCK := $(BUILD)/t23-p2-fair-lock-test
HELIX_NATIVE_SOURCES := $(PROJECT_DIR)/src/t30/t30_helix_encoder.c \
	$(PROJECT_DIR)/src/t21/t21_h264_descriptor.c \
	$(PROJECT_DIR)/src/t30/h264enc/cabac.c \
	$(PROJECT_DIR)/src/t30/h264enc/common.c \
	$(PROJECT_DIR)/src/t30/h264enc/set.c \
	$(PROJECT_DIR)/src/t30/h264enc/slice.c \
	$(PROJECT_DIR)/src/t40/t31_rate_control.c \
	$(PROJECT_DIR)/src/eprc/eprc.c \
	$(PROJECT_DIR)/src/eprc/eprc_mbrc.c \
	$(PROJECT_DIR)/src/fisheye/fisheye.c $(PROJECT_DIR)/src/watermark/watermark.c \
	$(PROJECT_DIR)/src/hskip/hskip.c $(PROJECT_DIR)/src/hskip/hskip_black.c \
	$(PROJECT_DIR)/src/t23/openimp_t23_ivdc.c
# The IMP headers pin the 32-bit MIPS ABI with _Static_assert; the Helix
# bridge host build (x86_64, both ends of the IPC built alike) only checks
# the bridge's input path, so those layout checks are compiled out there.
HELIX_INCLUDES := -DPLATFORM_T23 '-D_Static_assert(c,m)=' -Wno-unused-result \
	-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src

.PHONY: check clean hevc-policy device t23tune

# The code under test passes pointers through 32-bit words, as on MIPS:
# build without PIE so the test's data lies below 4 GiB.
check: $(ISP_TUNING_TEST_BIN) $(ACODEC_TEST_BIN) $(ZERO_COPY_TEST_BIN) \
	$(FAKE_HELIXD_BIN) $(IVS_DIGEST_T31) $(IVS_DIGEST_T23) \
	$(IVS_FRAMEWORK) $(IVS_MOVE_V2) $(JPEG_QL) $(HELIX_DESCRIPTOR) $(HELIX_STREAM) \
	$(RMEM_LAYOUT) $(OSD_PACK) $(REVIEW2342) $(AUDIO_ABI) $(P2_ROI) $(JPEGDEC_CLI) $(FRAMELOSS) $(P2_MULTISECTION) $(IVDC) $(IVDC_PACE) $(ENC_RATE) $(FAIR_LOCK)
	$(P2_ROI)
	sh check_capture_ts.sh
	$(P2_MULTISECTION)
	$(FRAMELOSS) frameloss_vectors.txt
	@if python3 -c 'import PIL' 2>/dev/null; then python3 jpegdec_check.py $(JPEGDEC_CLI); \
	else echo 'jpegdec_check: Pillow not installed, skipped'; fi
	$(HELIX_DESCRIPTOR)
	$(RMEM_LAYOUT)
	$(OSD_PACK)
	$(REVIEW2342)
	$(AUDIO_ABI)
	$(MAKE) hevc-policy
	$(HELIX_STREAM) encode $(BUILD)/t23-helix.h264 $(BUILD)/t23-helix.ref
	$(HELIX_STREAM) rc
	$(HELIX_STREAM) hskip ../hskip/hskip_vectors_t21.txt
	$(HELIX_STREAM) crop $(BUILD)/t23-helix-crop.h264
	@if command -v ffprobe >/dev/null 2>&1; then \
		test "$$(ffprobe -v error -flags unaligned -show_entries frame=width,height \
			-of csv=p=0 $(BUILD)/t23-helix-crop.h264 | tr '\n' ' ')" = \
			"640,360 640,360 640,360 320,200 320,200 320,200 640,360 640,360 640,360 96,40 96,40 96,40 "; \
	fi
	@if command -v ffmpeg >/dev/null 2>&1; then \
		ffmpeg -v error -err_detect explode -y \
			-i $(BUILD)/t23-helix.h264 -fps_mode passthrough -f rawvideo \
			-pix_fmt nv12 $(BUILD)/t23-helix.nv12 && \
		$(HELIX_STREAM) verify $(BUILD)/t23-helix.nv12 \
			$(BUILD)/t23-helix.ref; \
	else \
		echo "ffmpeg not found: T23 Helix stream not decoded"; \
	fi
	$(ISP_TUNING_TEST_BIN)
	$(ACODEC_TEST_BIN)
	$(ZERO_COPY_TEST_BIN) zero-copy "$(abspath $(FAKE_HELIXD_BIN))"
	$(ZERO_COPY_TEST_BIN) copy "$(abspath $(FAKE_HELIXD_BIN))"
	$(ZERO_COPY_TEST_BIN) exit-no-worker "$(abspath $(FAKE_HELIXD_BIN))"
	$(ZERO_COPY_TEST_BIN) recover "$(abspath $(FAKE_HELIXD_BIN))"
	$(ZERO_COPY_TEST_BIN) broken "$(abspath $(FAKE_HELIXD_BIN))"
	$(ZERO_COPY_TEST_BIN) params "$(abspath $(FAKE_HELIXD_BIN))"
	$(IVS_DIGEST_T31) > $(BUILD)/t23-ivs-digest-t31abi.txt
	$(IVS_DIGEST_T23) > $(BUILD)/t23-ivs-digest-t23abi.txt
	cat $(BUILD)/t23-ivs-digest-t23abi.txt
	cmp $(BUILD)/t23-ivs-digest-t31abi.txt $(BUILD)/t23-ivs-digest-t23abi.txt
	# pinned: the result digest of the move / base move code before the
	# claude/ivs-opt speed-ups; any change in what is detected shows here
	grep -q "digest ca3d1021f2a30c82" $(BUILD)/t23-ivs-digest-t31abi.txt
	$(IVS_FRAMEWORK)
	$(IVS_FOREIGN)
	$(IVS_FOREIGN) off
	$(IVS_MOVE_V2)
	$(JPEG_QL)
	$(IVDC)
	$(IVDC_PACE)
	$(ENC_RATE)
	$(FAIR_LOCK)

$(ISP_TUNING_TEST_BIN): isp_tuning_test.c \
	$(PROJECT_DIR)/src/isp/isp_t23_tuning.c $(PROJECT_DIR)/src/isp/isp_mid_ref.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -fno-pie -no-pie -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src isp_tuning_test.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread -o "$@"

# The shared AENC/ADEC (src/audio) with the T23 behaviour: G.726 at
# 32 kbit/s, wall-clock stream time stamps. Same test source as tests/t31.
$(ACODEC_TEST_BIN): ../t31/acodec_test.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_enc_dec.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_codec.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_codec.h \
	$(PROJECT_DIR)/include/imp/imp_audio.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T23 -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src ../t31/acodec_test.c \
		$(PROJECT_DIR)/src/audio/openimp_audio_enc_dec.c \
		$(PROJECT_DIR)/src/audio/openimp_audio_codec.c \
		-lpthread -lm -o "$@"

$(ZERO_COPY_TEST_BIN): helix_zero_copy_test.c \
	$(PROJECT_DIR)/src/t23/openimp_t23_helix_bridge.c \
	$(PROJECT_DIR)/src/t23/openimp_t23_helix_bridge.h \
	$(PROJECT_DIR)/src/t23/openimp_t23_helix_ipc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DOPENIMP_T23_HELIX_BRIDGE=1 $(HELIX_INCLUDES) helix_zero_copy_test.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_helix_bridge.c -o "$@" -lpthread

$(FAKE_HELIXD_BIN): fake_helixd.c $(PROJECT_DIR)/src/t23/openimp_t23_helix_ipc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $(HELIX_INCLUDES) fake_helixd.c -o "$@"

# IVS with the T23 ABI: the T23 move / base move results must equal the
# T31 ones bit for bit (same vendor scalar code, only the parameter layout
# differs), and the T23 IVS framework must deliver them through the T23
# capture record and ABI.
$(IVS_DIGEST_T31): ivs_move_digest.c $(IVS_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(IVS_SRC) ivs_move_digest.c \
		$(IVS_SRC)/openimp_t31_ivs_move.c -o "$@"

$(IVS_DIGEST_T23): ivs_move_digest.c $(IVS_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T23 -I$(IVS_SRC) ivs_move_digest.c \
		$(IVS_SRC)/openimp_t31_ivs_move.c -o "$@"

# openimp #1194: the processAsync frame of a foreign interface (rmem copy
# with a valid phyAddr, heap fallback)
IVS_FOREIGN := $(BUILD)/t23-ivs-foreign-copy-test
check: $(IVS_FOREIGN)
$(IVS_FOREIGN): ivs_foreign_copy_test.c $(IVS_SRC)/openimp_t31_ivs.c \
	$(IVS_SRC)/openimp_t31_ivs.h $(IVS_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T23 -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -I$(IVS_SRC) ivs_foreign_copy_test.c \
		$(IVS_SRC)/openimp_t31_ivs.c $(IVS_SRC)/openimp_t31_ivs_move.c \
		$(IVS_SRC)/openimp_ivs_move_v2.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c \
		-pthread -o "$@"

$(IVS_FRAMEWORK): ivs_framework_test.c $(IVS_SRC)/openimp_t31_ivs.c \
	$(IVS_SRC)/openimp_t31_ivs.h $(IVS_DEPS)
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T23 -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -I$(IVS_SRC) ivs_framework_test.c \
		$(IVS_SRC)/openimp_t31_ivs.c $(IVS_SRC)/openimp_t31_ivs_move.c \
		$(IVS_SRC)/openimp_ivs_move_v2.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c \
		-pthread -o "$@"

# IMP_Encoder_SetJpegeQl tables in the software JPEG encoder. hw_encoder.c
# carries helpers other platforms use (-Wno-unused-function is in CFLAGS);
# -no-pie keeps the heap below 4 GiB for its 32-bit buffer addresses.
$(JPEG_QL): jpeg_ql_test.c $(PROJECT_DIR)/src/hw_encoder.c \
	$(PROJECT_DIR)/src/hw_encoder.h $(PROJECT_DIR)/src/jpeg_dct.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -Wno-unused-function -DPLATFORM_T23 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src jpeg_ql_test.c \
		$(PROJECT_DIR)/src/hw_encoder.c -no-pie -o "$@"

# Native Helix H.264 (T21-family command list with the T23 deltas): the
# command list against the OEM T23 register order, and the whole encoder
# against a fake /dev/soc_vpu whose CABAC output a stock decoder checks.
$(HELIX_DESCRIPTOR): helix_descriptor_test.c \
	$(PROJECT_DIR)/src/t21/t21_h264_descriptor.c \
	$(PROJECT_DIR)/src/t21/t21_h264_descriptor.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T23 -I$(PROJECT_DIR)/src \
		helix_descriptor_test.c \
		$(PROJECT_DIR)/src/t21/t21_h264_descriptor.c -o "$@"

# IMP_Encoder_Setframelossthd: the drop rule and the IDR QP against the
# vendor get_idr_frameqp vectors (tools/frameloss_oracle.py)
$(FRAMELOSS): frameloss_test.c $(PROJECT_DIR)/src/t23/t23_frameloss.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src frameloss_test.c -lm -o "$@"

# IVDC kick pacing (openimp #807): vendor frame-count mask, input rate
$(IVDC_PACE): ivdc_pace_test.c $(PROJECT_DIR)/src/t23/openimp_t23_ivdc_pace.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) ivdc_pace_test.c -o "$@"

$(FAIR_LOCK): p2_fair_lock_test.c $(PROJECT_DIR)/src/t40/p2_fair_lock.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src p2_fair_lock_test.c -o "$@" -pthread

$(ENC_RATE): enc_rate_test.c $(PROJECT_DIR)/src/t23/t23_enc_rate.h $(PROJECT_DIR)/src/t40/p2_fps_mask.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src enc_rate_test.c -o "$@"

# IVDC direct mode (openimp #767): misc-ivdc sequence, ring, drop rule
$(IVDC): ivdc_test.c $(PROJECT_DIR)/src/t23/openimp_t23_ivdc.c \
	$(PROJECT_DIR)/src/t23/openimp_t23_ivdc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T23 '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src ivdc_test.c $(PROJECT_DIR)/src/t23/openimp_t23_ivdc.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -Wl,--wrap=open,--wrap=close,--wrap=ioctl \
		-lpthread -o "$@"

$(HELIX_STREAM): helix_stream_test.c $(HELIX_NATIVE_SOURCES) \
	$(PROJECT_DIR)/src/t30/t30_helix_encoder.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $(HELIX_INCLUDES) -U_FORTIFY_SOURCE \
		-D_FORTIFY_SOURCE=0 -Wno-missing-field-initializers \
		helix_stream_test.c $(HELIX_NATIVE_SOURCES) -no-pie \
		-Wl,--wrap=open,--wrap=close,--wrap=ioctl -lm $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

# Reserved-memory layout with the native encoder: OpenIMP's arena and the
# real encoder buffer sizes through timps' idle/re-enable cycles.
REVIEW2342_SRC := $(PROJECT_DIR)/src/t40/openimp_p0.c $(PROJECT_DIR)/src/t23/openimp_t23_osd.c \
	$(PROJECT_DIR)/src/t23/openimp_t23_isp_osd.c $(IVS_SRC)/openimp_t31_ivs.c \
	$(IVS_SRC)/openimp_t31_ivs_move.c $(IVS_SRC)/openimp_ivs_move_v2.c \
	$(PROJECT_DIR)/src/core/imp_log_emit.c
$(REVIEW2342): review2342_test.c $(REVIEW2342_SRC) $(IVS_DEPS) $(IVS_SRC)/openimp_t31_ivs.h \
	$(PROJECT_DIR)/src/t23/openimp_t23_osd_abi.h $(PROJECT_DIR)/src/t23/openimp_t23_osd_ipu.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -D_GNU_SOURCE $(HELIX_INCLUDES) -I$(IVS_SRC) -fno-pie -no-pie -o $@ \
		review2342_test.c $(REVIEW2342_SRC) -pthread \
		-Wl,--wrap=clock_gettime -Wl,--unresolved-symbols=ignore-all

$(OSD_PACK): osd_pack_test.c $(PROJECT_DIR)/src/t23/openimp_t23_osd_pack.h \
	$(PROJECT_DIR)/src/t23/openimp_t23_osd_abi.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/src -o $@ osd_pack_test.c

# IMP_Decoder software JPEG decoder (no OEM worker), compared with libjpeg / ffmpeg by jpegdec_check.py
$(JPEGDEC_CLI): jpegdec_cli.c $(PROJECT_DIR)/src/t23/openimp_t23_jpegdec.c $(PROJECT_DIR)/src/t23/openimp_t23_jpegdec.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src -o $@ jpegdec_cli.c $(PROJECT_DIR)/src/t23/openimp_t23_jpegdec.c

$(AUDIO_ABI): audio_abi_test.c $(PROJECT_DIR)/include/imp/imp_audio.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DPLATFORM_T23 -I$(PROJECT_DIR)/include -o $@ audio_abi_test.c

$(RMEM_LAYOUT): rmem_layout_test.c $(HELIX_NATIVE_SOURCES) \
	$(PROJECT_DIR)/src/rmem_arena.h $(PROJECT_DIR)/src/t30/t30_helix_encoder.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $(HELIX_INCLUDES) -U_FORTIFY_SOURCE \
		-D_FORTIFY_SOURCE=0 -Wno-missing-field-initializers \
		rmem_layout_test.c $(HELIX_NATIVE_SOURCES) -no-pie \
		-Wl,--wrap=open,--wrap=close,--wrap=ioctl -lm $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

# H.265 CreateChn policy: T20/T21/T23 reject, T31/T41-style builds do not.
hevc-policy: hevc_policy_test.c $(PROJECT_DIR)/src/t40/p2_hevc_policy.h
	mkdir -p "$(BUILD)"
	for p in T23 T21 T20; do \
		$(CC) $(CFLAGS) -DEXPECT_REJECT -DPLATFORM_$$p -I$(PROJECT_DIR)/src \
			hevc_policy_test.c -o $(HEVC_POLICY)-$$p && $(HEVC_POLICY)-$$p || exit 1; \
	done
	for p in T30 T31 T40 T41; do \
		$(CC) $(CFLAGS) -DPLATFORM_$$p -I$(PROJECT_DIR)/src \
			hevc_policy_test.c -o $(HEVC_POLICY)-$$p && $(HEVC_POLICY)-$$p || exit 1; \
	done

clean:
	rm -f $(HELIX_DESCRIPTOR) $(HELIX_STREAM) $(RMEM_LAYOUT) $(OSD_PACK) $(REVIEW2342) $(AUDIO_ABI) $(JPEGDEC_CLI) $(BUILD)/t23-helix.h264 \
		$(BUILD)/t23-helix.ref $(BUILD)/t23-helix.nv12
	rm -f $(ISP_TUNING_TEST_BIN) $(ACODEC_TEST_BIN) $(DEVICE_TEST_BIN) \
		$(ZERO_COPY_TEST_BIN) $(FAKE_HELIXD_BIN) $(IVS_DIGEST_T31) \
		$(IVS_DIGEST_T23) $(IVS_FRAMEWORK) $(JPEG_QL) \
		$(BUILD)/t23-ivs-digest-t31abi.txt $(BUILD)/t23-ivs-digest-t23abi.txt

# On-device test (static MIPS binary); see isp_tuning_device_test.c.
CROSS_COMPILE ?= mipsel-linux-
DEVICE_TEST_BIN := $(BUILD)/t23_isp_tuning_device_test

device: $(DEVICE_TEST_BIN)

$(DEVICE_TEST_BIN): isp_tuning_device_test.c \
	$(PROJECT_DIR)/src/isp/isp_t23_tuning.c $(PROJECT_DIR)/src/isp/isp_mid_ref.c
	mkdir -p "$(dir $@)"
	$(CROSS_COMPILE)gcc -static -std=gnu99 -O2 -Wall -Wextra -Werror \
		-Wno-cast-function-type -DPLATFORM_T23 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		isp_tuning_device_test.c -lpthread -o "$@"
	$(CROSS_COMPILE)strip "$@"

# t23tune: on-camera CLI test tool for the new T23 tuning CIDs; see
# t23tune.c.  Same build recipe as the device test.
T23TUNE_BIN := $(BUILD)/t23tune

t23tune: $(T23TUNE_BIN)

$(T23TUNE_BIN): t23tune.c $(PROJECT_DIR)/src/isp/isp_t23_tuning.c
	mkdir -p "$(dir $@)"
	$(CROSS_COMPILE)gcc -static -std=gnu99 -O2 -Wall -Wextra -Werror \
		-Wno-cast-function-type -DPLATFORM_T23 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		t23tune.c -lpthread -o "$@"
	$(CROSS_COMPILE)strip "$@"

# Motion v2 (opt-in, beyond vendor): bit-identity with v2 off / in shadow
# mode and the v2 behaviour, through the IVS framework (T23 ABI).
$(IVS_MOVE_V2): ivs_move_v2_test.c $(IVS_SRC)/openimp_t31_ivs.c \
	$(IVS_SRC)/openimp_t31_ivs.h $(IVS_DEPS) \
	$(PROJECT_DIR)/include/imp/openimp_ivs_move_ex.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T23 -fno-pie -no-pie -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -I$(IVS_SRC) ivs_move_v2_test.c \
		$(IVS_SRC)/openimp_t31_ivs.c $(IVS_SRC)/openimp_t31_ivs_move.c \
		$(IVS_SRC)/openimp_ivs_move_v2.c -pthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

ivs-move-v2: $(IVS_MOVE_V2)
	$(IVS_MOVE_V2)

# SetMultiSectionMode 2: section streams through GetStream/ReleaseStream
# against a stub codec (vendor 1.3.0, t23/t23_multisection.h)
$(P2_MULTISECTION): p2_multisection_test.c $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
		$(PROJECT_DIR)/src/t23/t23_multisection.h \
		$(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/t40/t31_stream_layout.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-parameter \
		$(HELIX_INCLUDES) -I$(PROJECT_DIR)/src/t40 -no-pie \
		p2_multisection_test.c $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
		$(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_ivdc.c -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

# channel settings end with DestroyChn (E2-21)
.PHONY: enc-extras
enc-extras:
	mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
		$(HELIX_INCLUDES) enc_extras_test.c -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-Wl,--unresolved-symbols=ignore-all -no-pie -o $(BUILD)/t23-enc-extras-test
	$(BUILD)/t23-enc-extras-test
check: enc-extras

# SetChnROI / GetChnROI of the T23 encoder against a stub codec (vendor 1.3.0)
$(P2_ROI): p2_roi_test.c $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
		$(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/t40/t31_stream_layout.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
		$(HELIX_INCLUDES) -I$(PROJECT_DIR)/src/t40 -no-pie \
		p2_roi_test.c $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
		$(PROJECT_DIR)/src/openimp_profile.c $(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		$(PROJECT_DIR)/src/t23/openimp_t23_ivdc.c -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

# OSD group attributes offPos / scalex / scaley vs vendor 1.3.0 (#2441)
OSD_PLACE_SOC := t23
OSD_PLACE_LIB := 1.3.0
OSD_PLACE_DEFS := -DPLATFORM_T23
include $(PROJECT_DIR)/tests/osd_place.mk
check: osd-place

# covers over the frame edges (#2447)
include $(PROJECT_DIR)/tests/osd_cover.mk
$(eval $(call osd_cover,t23,t23/vendor-1.3.0-osd-edge.txt,-DPLATFORM_T23,t23/openimp_t23_osd.c))
check: osd-cover-t23

$(eval $(call osd_lock,t23,-DOSD_T23 -DPLATFORM_T23))
check: osd-lock-t23
# and while the IPU fails (#2452)
$(eval $(call osd_mask_ipu,t23,-DPLATFORM_T23,t23/openimp_t23_osd.c,on))
check: osd-mask-ipu-t23
# ISP masks over the picture edges (#2453)
include $(PROJECT_DIR)/tests/isp_mask_clip.mk
$(eval $(call isp_mask_clip,t23,-DPLATFORM_T23,isp/isp_t23_tuning.c,check,repo))
$(eval $(call isp_mask_clip,t23-attr,-DPLATFORM_T23 -DTEST_WHOLE,isp/isp_t23_tuning.c,check,repo))

.PHONY: ivs-foreign-mutants
ivs-foreign-mutants:
	sh ivs_foreign_copy_mutants.sh "$(CC)"

# fast_start=1: refused primed buffers are freed behind the first channel 0 frame, only when the driver says so (#2548)
.PHONY: fast-start-free
check: fast-start-free
fast-start-free:
	CC="$(CC)" sh ./fast_start_free.sh --mutate
