CC ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Werror
# many tests here only assert(): with NDEBUG they pass without testing (#2384)
ifneq ($(findstring -DNDEBUG,$(CC) $(CFLAGS)),)
$(error -DNDEBUG switches the assert() tests off)
endif
PROJECT_DIR := ../..
STREAM_LAYOUT_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-stream-layout-test
RATE_CONTROL_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-rate-control-test
AVC_DEQUEUE_TEST_BIN := $(PROJECT_DIR)/build/tests/avc-dequeue-test
AL_RC_NEWTON_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-al-rc-newton-test
READY_EVENT_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-ready-event-test
ACODEC_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-acodec-test
# the same AENC/ADEC module with the other SoCs' vendor behaviour
# (T23 runs in tests/t23)
ACODEC_SOC_TEST_BINS := $(PROJECT_DIR)/build/tests/acodec-test-t20 \
	$(PROJECT_DIR)/build/tests/acodec-test-t21 \
	$(PROJECT_DIR)/build/tests/acodec-test-t40 \
	$(PROJECT_DIR)/build/tests/acodec-test-t41
FRAME_PIN_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-frame-pin-test
AO_SENDFRAME_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-ao-sendframe-test
AO_CACHE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-ao-cache-test
AI_STALE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-ai-stale-test
HEVC_HEADERS_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-hevc-headers-test
AEC_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-aec-test
NV12_ROTATE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-nv12-rotate-test
# #1193: vendor-oracle vectors for is_support_simd128 (per SoC) and ipu_csc_nv12_to_rgba
SIMD128_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-simd128-test
IPU_CSC_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-ipu-csc-test
LAMBDA_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-lambda-test
HWRC_TARGET_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-hwrc-target-test
AI_LIFECYCLE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-ai-lifecycle-test
ALSA_PCM_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-alsa-pcm-test
FAKE_AUDIO_PROCESS_DIR := $(PROJECT_DIR)/build/tests/fake-audio-process
FAKE_AUDIO_PROCESS := $(FAKE_AUDIO_PROCESS_DIR)/libaudioProcess.so
OSD_DRAW_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-osd-draw-test
OSD_THICK_BENCH_BIN := $(PROJECT_DIR)/build/tests/t31-osd-thick-bench
P2_JPEG_SOURCE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-p2-jpeg-source-test
P2_RC_MODE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-p2-rc-mode-test
P2_BUFSHARE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-p2-bufshare-test
GETFD_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-getfd-restart-test
FIFO_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-fifo-test
P2_HOLD_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-p2-hold-test
MASK_RGB2YUV_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-mask-rgb2yuv-test
AL_RC_TRACE_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-al-rc-trace-test
AL_RC_OVERLOAD_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-al-rc-overload-test
AL_RC_LONGRUN_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-al-rc-longrun-test
LOG_LIMIT_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-log-limit-test
LOG_LEVEL_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-log-level-test
LOG_LEVEL_DBG_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-log-level-dbg-test
ISP_AE_ATTR_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-isp-ae-attr-test
VIDEO_DROP_TEST_BIN := $(PROJECT_DIR)/build/tests/video-drop-test
VBM_DELAY_TEST_BIN := $(PROJECT_DIR)/build/tests/vbm-delay-test
ROI_CLAMP_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-roi-clamp-test
FIXED_CONTRAST_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-fixed-contrast-test
# custom AE / AWB library path, T31 and T23 builds of isp_tseries.c
CUSTOM_ALGO_TEST_BINS := $(PROJECT_DIR)/build/tests/custom-algo-test-t31 $(PROJECT_DIR)/build/tests/custom-algo-test-t23
# ISP API state handling (#2339 / #2340), one build per SoC
ISP_STATE_TEST_BINS := $(foreach s,t20 t21 t23 t30 t31,$(PROJECT_DIR)/build/tests/isp-state-test-$(s))
EVAL_INFO_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-eval-info-test
BIN_PATH_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-bin-path-test
LOG_SINK_TEST_BIN := $(PROJECT_DIR)/build/tests/t31-log-sink-test
# #342: the shared DMIC (T31 build and the OSS3 T41 build)
DMIC_SWITCH_TEST_BINS := $(PROJECT_DIR)/build/tests/dmic-switch-test-t31 \
	$(PROJECT_DIR)/build/tests/dmic-switch-test-t41
# #2243 / #2244: OSS3 DMIC disable ioctl and the T32/T33 HPF set-up
# #2245: disable calls during a stalled oss2 read (T30 / T31)
DMIC_STALL_TEST_BINS := $(PROJECT_DIR)/build/tests/dmic-stall-test-t30 \
	$(PROJECT_DIR)/build/tests/dmic-stall-test-t31

DMIC_OSS3_TEST_BINS := $(PROJECT_DIR)/build/tests/dmic-oss3-test-t40 \
	$(PROJECT_DIR)/build/tests/dmic-oss3-test-t41 \
	$(PROJECT_DIR)/build/tests/dmic-oss3-test-t32 \
	$(PROJECT_DIR)/build/tests/dmic-oss3-test-t33

.PHONY: check check-main check-timing clean sanitize p2-jpeg-source bench

# check = check-main + check-timing.  The top-level `make check` runs check-main in its parallel part and
# check-timing (DMIC switch AEC-frame window: timing-sensitive under host load, #2262) alone in its serial part (#2348).
check: check-main
	@$(MAKE) --no-print-directory check-timing

check-timing: $(DMIC_SWITCH_TEST_BINS)
	for bin in $(DMIC_SWITCH_TEST_BINS); do $$bin || exit 1; done

check-main: $(STREAM_LAYOUT_TEST_BIN) $(RATE_CONTROL_TEST_BIN) $(AVC_DEQUEUE_TEST_BIN) \
	$(READY_EVENT_TEST_BIN) $(ACODEC_TEST_BIN) $(ACODEC_SOC_TEST_BINS) \
	$(FRAME_PIN_TEST_BIN) \
	$(AO_SENDFRAME_TEST_BIN) $(AO_CACHE_TEST_BIN) $(AI_STALE_TEST_BIN) $(HEVC_HEADERS_TEST_BIN) $(AEC_TEST_BIN) $(NV12_ROTATE_TEST_BIN) $(SIMD128_TEST_BIN) $(IPU_CSC_TEST_BIN) \
	$(LAMBDA_TEST_BIN) $(HWRC_TARGET_TEST_BIN) $(AI_LIFECYCLE_TEST_BIN) $(ALSA_PCM_TEST_BIN) $(FAKE_AUDIO_PROCESS) $(OSD_DRAW_TEST_BIN) $(P2_JPEG_SOURCE_TEST_BIN) \
	$(P2_RC_MODE_TEST_BIN) $(P2_BUFSHARE_TEST_BIN) $(GETFD_TEST_BIN) $(P2_HOLD_TEST_BIN) $(FIFO_TEST_BIN) $(MASK_RGB2YUV_TEST_BIN) $(AL_RC_TRACE_TEST_BIN) $(AL_RC_OVERLOAD_TEST_BIN) $(AL_RC_LONGRUN_TEST_BIN) $(AL_RC_NEWTON_TEST_BIN) \
	$(LOG_LIMIT_TEST_BIN) $(LOG_LEVEL_TEST_BIN) $(LOG_LEVEL_DBG_TEST_BIN) $(ISP_AE_ATTR_TEST_BIN) $(VIDEO_DROP_TEST_BIN) $(VBM_DELAY_TEST_BIN) $(ROI_CLAMP_TEST_BIN) \
	$(FIXED_CONTRAST_TEST_BIN) $(EVAL_INFO_TEST_BIN) $(BIN_PATH_TEST_BIN) $(LOG_SINK_TEST_BIN) \
	$(DMIC_OSS3_TEST_BINS) $(DMIC_STALL_TEST_BINS) $(CUSTOM_ALGO_TEST_BINS) $(ISP_STATE_TEST_BINS) \
	companion-stage
	$(STREAM_LAYOUT_TEST_BIN)
	for bin in $(DMIC_OSS3_TEST_BINS); do $$bin || exit 1; done
	for bin in $(DMIC_STALL_TEST_BINS); do $$bin || exit 1; done
	$(AL_RC_TRACE_TEST_BIN) traces
	$(AL_RC_OVERLOAD_TEST_BIN)
	$(AL_RC_LONGRUN_TEST_BIN)
	$(AL_RC_NEWTON_TEST_BIN)
	sh ./ep3_runtime_guard.sh $(PROJECT_DIR)
	$(RATE_CONTROL_TEST_BIN)
	$(AVC_DEQUEUE_TEST_BIN)
	$(READY_EVENT_TEST_BIN)
	$(ACODEC_TEST_BIN)
	for bin in $(ACODEC_SOC_TEST_BINS); do $$bin || exit 1; done
	$(FRAME_PIN_TEST_BIN)
	$(AO_SENDFRAME_TEST_BIN)
	$(AO_CACHE_TEST_BIN)
	$(AI_STALE_TEST_BIN)
	$(HEVC_HEADERS_TEST_BIN)
	$(AEC_TEST_BIN)
	$(NV12_ROTATE_TEST_BIN)
	$(LAMBDA_TEST_BIN)
	$(HWRC_TARGET_TEST_BIN)
	$(ROI_CLAMP_TEST_BIN)
	LD_LIBRARY_PATH=$(abspath $(FAKE_AUDIO_PROCESS_DIR)) $(AI_LIFECYCLE_TEST_BIN)
	$(ALSA_PCM_TEST_BIN)
	$(OSD_DRAW_TEST_BIN)
	$(P2_JPEG_SOURCE_TEST_BIN)
	$(P2_RC_MODE_TEST_BIN)
	$(P2_BUFSHARE_TEST_BIN)
	$(GETFD_TEST_BIN)
	$(P2_HOLD_TEST_BIN)
	sh ./bind_cell_test.sh $(PROJECT_DIR)
	$(FIFO_TEST_BIN)
	$(MASK_RGB2YUV_TEST_BIN)
	$(LOG_LIMIT_TEST_BIN)
	$(LOG_LEVEL_TEST_BIN)
	$(LOG_LEVEL_DBG_TEST_BIN)
	$(ISP_AE_ATTR_TEST_BIN)
	$(VIDEO_DROP_TEST_BIN)
	$(VBM_DELAY_TEST_BIN)
	$(FIXED_CONTRAST_TEST_BIN)
	for bin in $(CUSTOM_ALGO_TEST_BINS); do $$bin || exit 1; done
	for bin in $(ISP_STATE_TEST_BINS); do $$bin || exit 1; done
	$(EVAL_INFO_TEST_BIN)
	$(BIN_PATH_TEST_BIN)
	$(LOG_SINK_TEST_BIN)

# IMP_Encoder_GetChnEvalInfo record layout (IMPEncoderStreamInfo of the header)
$(EVAL_INFO_TEST_BIN): eval_info_test.c $(PROJECT_DIR)/src/t40/t31_eval_info.h
	mkdir -p "$(dir $@)"
	$(CC) -std=c99 -O2 -Wall -Wextra -Werror -DPLATFORM_T31 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src/t40 eval_info_test.c -o "$@"

# FrameSource delay FIFO helpers (SetMaxDelay/SetDelay/GetTimedFrame)
$(VBM_DELAY_TEST_BIN): vbm_delay_test.c $(PROJECT_DIR)/src/vbm_delay.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src vbm_delay_test.c -o "$@"

# IMP_ISP_Tuning_SetVideoDrop monitor (all SoCs), with a 50 ms tick
$(VIDEO_DROP_TEST_BIN): video_drop_test.c $(PROJECT_DIR)/src/core/video_drop.c \
	$(PROJECT_DIR)/src/video_drop.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DOPENIMP_VIDEO_DROP_TICK_MS=50 \
		-I$(PROJECT_DIR)/src video_drop_test.c \
		$(PROJECT_DIR)/src/core/video_drop.c -pthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

# isp_tseries.c with the 32-bit ABI asserts off (host build), a fake ioctl and
# unresolved symbols tolerated (none is reached by the test)
$(PROJECT_DIR)/build/tests/custom-algo-test-%: custom_algo_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c $(PROJECT_DIR)/src/isp/isp_t23_tuning.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -Wno-cast-function-type -Wno-missing-field-initializers -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_$(shell echo $* | tr a-z A-Z) -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		custom_algo_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c \
		-Wl,--wrap=ioctl,--unresolved-symbols=ignore-all -lpthread -o "$@"

isp_state_defs_t20 := -DPLATFORM_T20 -DPLATFORM_T21
isp_state_srcs_t23 := $(PROJECT_DIR)/src/isp/isp_t23_tuning.c
isp_state_srcs_t30 := $(addprefix $(PROJECT_DIR)/src/t30/,t30_ncu.c t30_ncu_par104.c t30_ncu_par105.c)
$(PROJECT_DIR)/build/tests/isp-state-test-%: isp_state_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c $(PROJECT_DIR)/src/isp/isp_t23_tuning.c $(wildcard $(PROJECT_DIR)/src/isp/*.h)
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-variable -Wno-format-security -Wno-unused-result \
		-Wno-cast-function-type -Wno-missing-field-initializers -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" $(or $(isp_state_defs_$*),-DPLATFORM_$(shell echo $* | tr a-z A-Z)) \
		-I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include isp_state_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c $(PROJECT_DIR)/src/core/imp_log_emit.c $(isp_state_srcs_$*) \
		-Wl,--wrap=ioctl,--wrap=open,--unresolved-symbols=ignore-all -lpthread -lm -o "$@"

$(FIXED_CONTRAST_TEST_BIN): fixed_contrast_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_T31 -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		fixed_contrast_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c \
		-Wl,--wrap=ioctl,--unresolved-symbols=ignore-all -lpthread -o "$@"

$(LOG_SINK_TEST_BIN): log_sink_test.c $(PROJECT_DIR)/src/core/imp_log.c $(PROJECT_DIR)/src/imp_log_fun.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -I$(PROJECT_DIR)/src log_sink_test.c \
		$(PROJECT_DIR)/src/core/imp_log.c $(PROJECT_DIR)/src/core/imp_log_emit.c -lpthread -o "$@"

$(BIN_PATH_TEST_BIN): bin_path_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu11 -O2 -D_FORTIFY_SOURCE=2 -Wno-unused-function -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_T31 -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		bin_path_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c $(PROJECT_DIR)/src/core/imp_log_emit.c $(PROJECT_DIR)/src/core/imp_log.c \
		-Wl,--wrap=ioctl,--unresolved-symbols=ignore-all -lpthread -o "$@"

$(LOG_LIMIT_TEST_BIN): log_limit_test.c $(PROJECT_DIR)/src/trace_control.h \
	$(PROJECT_DIR)/src/imp_log_int.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -D_GNU_SOURCE -I$(PROJECT_DIR)/src log_limit_test.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

$(LOG_LEVEL_TEST_BIN): log_level_test.c $(PROJECT_DIR)/src/trace_control.h \
	$(PROJECT_DIR)/src/imp_log_int.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -D_GNU_SOURCE -I$(PROJECT_DIR)/src log_level_test.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

$(LOG_LEVEL_DBG_TEST_BIN): log_level_test.c $(PROJECT_DIR)/src/trace_control.h \
	$(PROJECT_DIR)/src/imp_log_int.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DOPENIMP_DEBUG=1 -I$(PROJECT_DIR)/src log_level_test.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -o "$@"

$(ISP_AE_ATTR_TEST_BIN): isp_ae_attr_test.c $(PROJECT_DIR)/src/isp/isp_ae_attr.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src isp_ae_attr_test.c -o "$@"

$(MASK_RGB2YUV_TEST_BIN): mask_rgb2yuv_test.c $(PROJECT_DIR)/src/isp/isp_mask_rgb2yuv.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src mask_rgb2yuv_test.c -o "$@"

$(OSD_DRAW_TEST_BIN): osd_draw_test.c osd_draw_old.h \
	$(PROJECT_DIR)/src/t31/openimp_t31_osd_draw.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src osd_draw_test.c -lm -o "$@"

# Old (stock staircase) vs new (uniform band) line drawer on a 1080p frame.
# Not part of `check`: it is a timing measurement, run it on demand.
bench: $(OSD_THICK_BENCH_BIN)
	$(OSD_THICK_BENCH_BIN)

$(OSD_THICK_BENCH_BIN): osd_thick_bench.c osd_draw_old.h \
	$(PROJECT_DIR)/src/t31/openimp_t31_osd_draw.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src osd_thick_bench.c -o "$@"

$(ROI_CLAMP_TEST_BIN): roi_clamp_test.c $(PROJECT_DIR)/src/avpu_roi.h \
	$(PROJECT_DIR)/src/t30/helix_roi.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src roi_clamp_test.c -o "$@"

$(LAMBDA_TEST_BIN): lambda_test.c $(PROJECT_DIR)/src/t40/t40_lambda.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src lambda_test.c -o "$@"

$(HWRC_TARGET_TEST_BIN): hwrc_target_test.c $(PROJECT_DIR)/src/t40/t31_vendor_hwrc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src hwrc_target_test.c -o "$@"

$(STREAM_LAYOUT_TEST_BIN): stream_layout_test.c \
	$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
	$(PROJECT_DIR)/src/t40/t31_stream_layout.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		stream_layout_test.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-o "$@"

$(NV12_ROTATE_TEST_BIN): nv12_rotate_test.c \
	$(PROJECT_DIR)/src/framesource/nv12_rotate.c \
	$(PROJECT_DIR)/src/framesource/nv12_rotate.h \
	$(PROJECT_DIR)/src/framesource/nv12_rotate_mxu2_gen.h \
	$(PROJECT_DIR)/src/core/openimp_mxu2.c \
	$(PROJECT_DIR)/src/core/openimp_mxu2.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -D_GNU_SOURCE -I$(PROJECT_DIR)/src \
		nv12_rotate_test.c \
		$(PROJECT_DIR)/src/framesource/nv12_rotate.c \
		$(PROJECT_DIR)/src/core/openimp_mxu2.c \
		-o "$@" -lpthread

# OpenIMP_AVC_* (src/t40/openimp_avc.c, T21/T23/T31/T41): the Dequeue loop is
# layout-neutral; PLATFORM_T31 keeps the frame ABI asserts host-valid.
$(AVC_DEQUEUE_TEST_BIN): avc_dequeue_test.c $(PROJECT_DIR)/src/t40/openimp_avc.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -DPLATFORM_T31 -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		avc_dequeue_test.c -o "$@"

$(RATE_CONTROL_TEST_BIN): rate_control_test.c \
	$(PROJECT_DIR)/src/t40/t31_rate_control.c \
	$(PROJECT_DIR)/src/t40/t31_rate_control.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		rate_control_test.c \
		$(PROJECT_DIR)/src/t40/t31_rate_control.c \
		-o "$@" -lm

$(AL_RC_TRACE_TEST_BIN): al_rc_trace_test.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		al_rc_trace_test.c \
		$(PROJECT_DIR)/src/t40/t31_al_rc.c \
		-o "$@" -lm

$(AL_RC_NEWTON_TEST_BIN): al_rc_newton_test.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE -Wno-unused-function -I$(PROJECT_DIR)/src \
		al_rc_newton_test.c -lm -o "$@"

$(AL_RC_OVERLOAD_TEST_BIN): al_rc_overload_test.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		al_rc_overload_test.c \
		$(PROJECT_DIR)/src/t40/t31_al_rc.c \
		-o "$@" -lm

$(AL_RC_LONGRUN_TEST_BIN): al_rc_longrun_test.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.c \
	$(PROJECT_DIR)/src/t40/t31_al_rc.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		al_rc_longrun_test.c \
		$(PROJECT_DIR)/src/t40/t31_al_rc.c \
		-o "$@" -lm

$(READY_EVENT_TEST_BIN): ready_event_test.c \
	$(PROJECT_DIR)/src/openimp_ready_event.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		ready_event_test.c -o "$@" -lpthread

$(AEC_TEST_BIN): aec_test.c $(PROJECT_DIR)/src/audio/openimp_aec.c \
	$(PROJECT_DIR)/src/audio/openimp_aec.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/audio \
		aec_test.c $(PROJECT_DIR)/src/audio/openimp_aec.c \
		-lpthread -lm -o "$@"

ACODEC_SOC_DEFS_t20 := -DPLATFORM_T20 -DPLATFORM_T21
ACODEC_SOC_DEFS_t21 := -DPLATFORM_T21
ACODEC_SOC_DEFS_t40 := -DPLATFORM_T40
ACODEC_SOC_DEFS_t41 := -DPLATFORM_T41

$(PROJECT_DIR)/build/tests/acodec-test-%: acodec_test.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_enc_dec.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_codec.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_codec.h \
	$(PROJECT_DIR)/include/imp/imp_audio.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -std=gnu99 $(ACODEC_SOC_DEFS_$*) \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src acodec_test.c \
		$(PROJECT_DIR)/src/audio/openimp_audio_enc_dec.c \
		$(PROJECT_DIR)/src/audio/openimp_audio_codec.c \
		-lpthread -lm -o "$@"

$(ACODEC_TEST_BIN): acodec_test.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_enc_dec.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_codec.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_codec.h \
	$(PROJECT_DIR)/include/imp/imp_audio.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -std=gnu99 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		acodec_test.c \
		$(PROJECT_DIR)/src/audio/openimp_audio_enc_dec.c \
		$(PROJECT_DIR)/src/audio/openimp_audio_codec.c \
		-lpthread -lm -o "$@"

$(FRAME_PIN_TEST_BIN): frame_pin_test.c \
	$(PROJECT_DIR)/src/t40/p2_frame_pin.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		frame_pin_test.c -o "$@" -lpthread

# IMP_AO_SendFrame against a fake OSS2 /dev/dsp (open/ioctl/close wrapped).
# The 32-bit driver-ABI asserts do not hold on the 64-bit host.
$(AO_SENDFRAME_TEST_BIN): ao_sendframe_test.c \
	$(PROJECT_DIR)/src/t31/openimp_t31_audio.c \
	$(PROJECT_DIR)/src/audio/openimp_aec.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -std=gnu99 '-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/audio \
		ao_sendframe_test.c $(PROJECT_DIR)/src/t31/openimp_t31_audio.c \
		$(PROJECT_DIR)/src/audio/openimp_aec.c \
		-Wl,--wrap=open,--wrap=ioctl,--wrap=close -lpthread -ldl -lm -o "$@"

# IMP_AO_CacheSwitch: pre-fill / underrun / flush against a fake /dev/dsp and
# a fake monotonic clock.
$(AO_CACHE_TEST_BIN): ao_cache_test.c \
	$(PROJECT_DIR)/src/t31/openimp_t31_audio.c \
	$(PROJECT_DIR)/src/audio/openimp_ao_cache.h \
	$(PROJECT_DIR)/src/audio/openimp_aec.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -std=gnu99 '-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/audio \
		ao_cache_test.c $(PROJECT_DIR)/src/t31/openimp_t31_audio.c \
		$(PROJECT_DIR)/src/audio/openimp_aec.c \
		-Wl,--wrap=open,--wrap=ioctl,--wrap=close,--wrap=clock_gettime \
		-lpthread -ldl -lm -o "$@"

# Cleared fragments the OSS2 capture driver hands out twice (#266).
$(AI_STALE_TEST_BIN): ai_stale_test.c \
	$(PROJECT_DIR)/src/audio/openimp_ai_stale.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src ai_stale_test.c -o "$@"

# AI/AO device lifecycle (same fake /dev/dsp approach) with a fake
# libaudioProcess.so for the HPF/NS/AGC effects.
AI_LIFECYCLE_SOURCES := ai_lifecycle_test.c \
	$(PROJECT_DIR)/src/t31/openimp_t31_audio.c \
	$(PROJECT_DIR)/src/audio/openimp_aec.c
AI_LIFECYCLE_FLAGS := -std=gnu99 '-D_Static_assert(c,m)=' -Wno-unused-result \
	-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
	-I$(PROJECT_DIR)/src/audio \
	-Wl,--wrap=open,--wrap=ioctl,--wrap=close

$(FAKE_AUDIO_PROCESS): fake_audio_process.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -shared -fPIC \
		fake_audio_process.c -o "$@"

$(AI_LIFECYCLE_TEST_BIN): $(AI_LIFECYCLE_SOURCES)
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $(AI_LIFECYCLE_FLAGS) $(AI_LIFECYCLE_SOURCES) \
		-lpthread -ldl -lm -o "$@"

# ALSA PCM backend (no /dev/dsp, mainline kernel) against a fake /dev/snd PCM.
$(ALSA_PCM_TEST_BIN): alsa_pcm_test.c \
	$(PROJECT_DIR)/src/t31/openimp_alsa_pcm.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $(AI_LIFECYCLE_FLAGS) alsa_pcm_test.c \
		$(PROJECT_DIR)/src/t31/openimp_t31_audio.c \
		$(PROJECT_DIR)/src/audio/openimp_aec.c \
		-lpthread -ldl -lm -o "$@"

# The AI lifecycle under ASan+UBSan and TSan.
sanitize: $(AI_LIFECYCLE_SOURCES) $(FAKE_AUDIO_PROCESS)
	$(CC) -O1 -g -Wall -Wextra -Werror $(AI_LIFECYCLE_FLAGS) \
		-fsanitize=address,undefined -fno-sanitize-recover=undefined \
		$(AI_LIFECYCLE_SOURCES) -lpthread -ldl -lm \
		-o $(AI_LIFECYCLE_TEST_BIN)-asan
	LD_LIBRARY_PATH=$(abspath $(FAKE_AUDIO_PROCESS_DIR)) \
		$(AI_LIFECYCLE_TEST_BIN)-asan
	$(CC) -O1 -g -Wall -Wextra -Werror $(AI_LIFECYCLE_FLAGS) \
		-fsanitize=thread $(AI_LIFECYCLE_SOURCES) -lpthread -ldl -lm \
		-o $(AI_LIFECYCLE_TEST_BIN)-tsan
	LD_LIBRARY_PATH=$(abspath $(FAKE_AUDIO_PROCESS_DIR)) \
		TSAN_OPTIONS=halt_on_error=1 $(AI_LIFECYCLE_TEST_BIN)-tsan

$(HEVC_HEADERS_TEST_BIN): hevc_headers_test.c \
	$(PROJECT_DIR)/src/t40/t31_hevc_headers.c \
	$(PROJECT_DIR)/src/t40/t31_hevc_headers.h \
	$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
	$(PROJECT_DIR)/src/t40/t31_stream_layout.h
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src \
		hevc_headers_test.c \
		$(PROJECT_DIR)/src/t40/t31_hevc_headers.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-o "$@"

$(PROJECT_DIR)/build/tests/dmic-switch-test-%: dmic_switch_test.c \
	$(PROJECT_DIR)/src/t31/openimp_t31_dmic.c
	mkdir -p "$(dir $@)"
	$(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 -D_GNU_SOURCE \
		-DPLATFORM_$(shell echo $* | tr a-z A-Z) -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -Wl,--wrap=open,--wrap=close,--wrap=ioctl \
		dmic_switch_test.c -o "$@" -pthread -ldl

$(PROJECT_DIR)/build/tests/dmic-stall-test-%: dmic_stall_test.c \
	$(PROJECT_DIR)/src/t31/openimp_t31_dmic.c
	mkdir -p "$(dir $@)"
	$(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 -D_GNU_SOURCE \
		-DPLATFORM_$(shell echo $* | tr a-z A-Z) -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -Wl,--wrap=open,--wrap=close,--wrap=ioctl \
		dmic_stall_test.c -o "$@" -pthread -ldl

DMIC_OSS3_DEPS := dmic_oss3_test.c $(PROJECT_DIR)/src/t31/openimp_t31_dmic.c \
	$(PROJECT_DIR)/src/audio/openimp_hpf.h
DMIC_OSS3_CC = $(CC) $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 -D_GNU_SOURCE \
	-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
	-Wl,--wrap=open,--wrap=close,--wrap=ioctl

$(PROJECT_DIR)/build/tests/dmic-oss3-test-t33: $(DMIC_OSS3_DEPS)
	mkdir -p "$(dir $@)"
	$(DMIC_OSS3_CC) -DPLATFORM_T32 -DPLATFORM_T33 dmic_oss3_test.c -o "$@" -pthread -ldl -lm

$(PROJECT_DIR)/build/tests/dmic-oss3-test-%: $(DMIC_OSS3_DEPS)
	mkdir -p "$(dir $@)"
	$(DMIC_OSS3_CC) -DPLATFORM_$(shell echo $* | tr a-z A-Z) dmic_oss3_test.c -o "$@" -pthread -ldl -lm

.PHONY: companion-stage
# #2289: no JPEG-core companion job per H.264 picture unless asked for
companion-stage:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -DPLATFORM_T31 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src companion_stage_test.c \
		$(PROJECT_DIR)/src/openimp_profile.c -pthread \
		-Wl,--unresolved-symbols=ignore-all -o $(PROJECT_DIR)/build/tests/t31-companion-stage-test
	env -u OPENIMP_T31_HW_JPEG -u OPENIMP_T31_COMPANION_STAGE $(PROJECT_DIR)/build/tests/t31-companion-stage-test 0
	env -u OPENIMP_T31_COMPANION_STAGE OPENIMP_T31_HW_JPEG=0 $(PROJECT_DIR)/build/tests/t31-companion-stage-test 0
	OPENIMP_T31_HW_JPEG=0 OPENIMP_T31_COMPANION_STAGE=1 $(PROJECT_DIR)/build/tests/t31-companion-stage-test 1
	env -u OPENIMP_T31_HW_JPEG OPENIMP_T31_COMPANION_STAGE=1 $(PROJECT_DIR)/build/tests/t31-companion-stage-test 0

clean:
	$(RM) $(STREAM_LAYOUT_TEST_BIN) $(RATE_CONTROL_TEST_BIN) \
		$(READY_EVENT_TEST_BIN) $(ACODEC_TEST_BIN) $(ACODEC_SOC_TEST_BINS) $(FRAME_PIN_TEST_BIN) \
		$(AO_SENDFRAME_TEST_BIN) $(AO_CACHE_TEST_BIN) $(HEVC_HEADERS_TEST_BIN) $(AEC_TEST_BIN) $(NV12_ROTATE_TEST_BIN) \
		$(LAMBDA_TEST_BIN) $(HWRC_TARGET_TEST_BIN) $(AI_LIFECYCLE_TEST_BIN) $(ALSA_PCM_TEST_BIN) $(MASK_RGB2YUV_TEST_BIN) $(LOG_LIMIT_TEST_BIN) $(LOG_LEVEL_TEST_BIN) $(LOG_LEVEL_DBG_TEST_BIN) $(LOG_LEVEL_DBG_TEST_BIN) $(ISP_AE_ATTR_TEST_BIN) $(VIDEO_DROP_TEST_BIN) $(VBM_DELAY_TEST_BIN) $(ROI_CLAMP_TEST_BIN) \
		$(AI_LIFECYCLE_TEST_BIN)-asan $(AI_LIFECYCLE_TEST_BIN)-tsan \
		$(FAKE_AUDIO_PROCESS) \
		$(OSD_DRAW_TEST_BIN) $(OSD_THICK_BENCH_BIN) \
		$(P2_JPEG_SOURCE_TEST_BIN) $(P2_RC_MODE_TEST_BIN) $(P2_BUFSHARE_TEST_BIN) $(GETFD_TEST_BIN) $(FIFO_TEST_BIN) $(P2_HOLD_TEST_BIN) $(EVAL_INFO_TEST_BIN) \
		$(DMIC_SWITCH_TEST_BINS) $(DMIC_OSS3_TEST_BINS) $(DMIC_STALL_TEST_BINS)

# A JPEG channel that is the only one on its framesource (timps' jpeg.*
# channel) gets frames from PollingStream (p2_jpeg_frames_from_fanout), and
# one next to a receiving video channel still gets the fan-out; a skipped
# JPEG is replaced by the last one.  -no-pie: the 32-bit stream addresses of
# the p2 ABI must hold the test's (static and small heap) pointers.
$(P2_JPEG_SOURCE_TEST_BIN): p2_jpeg_source_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T31 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 p2_jpeg_source_test.c \
		$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
		$(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -lm -o $@

p2-jpeg-source: $(P2_JPEG_SOURCE_TEST_BIN)
	$(P2_JPEG_SOURCE_TEST_BIN)

# CappedVBR/CappedQuality reach the codec's PSNR cap, read back as given.
$(P2_RC_MODE_TEST_BIN): p2_rc_mode_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T31 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 p2_rc_mode_test.c \
		$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
		$(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -lpthread -lm $(PROJECT_DIR)/src/core/imp_log_emit.c -o $@

# IMP_Encoder_SetbufshareChn: the vendor's argument checks and return codes,
# the stored value over CreateChn / DestroyChn (the same source is built for
# T40 and T41 by their Makefiles).
$(P2_BUFSHARE_TEST_BIN): p2_bufshare_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T31 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 p2_bufshare_test.c \
		$(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -lm -o $@

# #2527: GetFd / Query in a second thread during StopRecvPic .. DestroyChn
$(GETFD_TEST_BIN): ../t30/getfd_restart_test.c p2_bufshare_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T31 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 -I. '-DGETFD_STUBS="p2_bufshare_test.c"' \
		../t30/getfd_restart_test.c \
		$(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -lm -o $@

# #2345: the codec's frame / stream queues
$(FIFO_TEST_BIN): fifo_test.c $(PROJECT_DIR)/src/fifo.c $(PROJECT_DIR)/src/openimp_mono_cond.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-stringop-truncation -I$(PROJECT_DIR)/src fifo_test.c \
		$(PROJECT_DIR)/src/fifo.c -pthread -Wl,--wrap=clock_gettime -o $@

# #942: SetMaxStreamCnt(N) holds exactly N distinct streams (vendor 1.1.6).
$(P2_HOLD_TEST_BIN): p2_hold_test.c \
	$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T31 \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 p2_hold_test.c \
		$(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -lm -o $@

# #1193: is_support_simd128 per SoC (T10 shares the T20 mask) and the IPU CSC
# call against the vendor oracle vectors; the mutation runs must FAIL.
$(SIMD128_TEST_BIN): simd128_test.c simd128_vectors.txt \
	$(PROJECT_DIR)/src/t31/openimp_simd128.h
	mkdir -p "$(dir $@)"
	set -e; for v in "T10 T20:PLATFORM_T20" "T21:PLATFORM_T21" "T23:PLATFORM_T23" "T30:PLATFORM_T30" "T31:PLATFORM_T31"; do \
		socs=$${v%%:*}; plat=$${v##*:}; \
		$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror -D$$plat -I$(PROJECT_DIR)/src/t31 simd128_test.c -o "$@"; \
		"$@" simd128_vectors.txt "$$socs"; \
	done
	mkdir -p "$(dir $@)/mut_simd"
	sed 's/0x789ull/0x709ull/' $(PROJECT_DIR)/src/t31/openimp_simd128.h > "$(dir $@)/mut_simd/openimp_simd128.h"
	$(CC) -std=gnu99 -O1 -DPLATFORM_T21 -I"$(dir $@)/mut_simd" simd128_test.c -o "$(dir $@)/mut_simd/t"
	if "$(dir $@)/mut_simd/t" simd128_vectors.txt T21 >/dev/null 2>&1; then echo "mutation survived"; exit 1; fi

$(IPU_CSC_TEST_BIN): ipu_csc_test.c ipu_csc_vectors.txt \
	$(PROJECT_DIR)/src/t31/openimp_t31_ipu_csc.c
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		ipu_csc_test.c $(PROJECT_DIR)/src/core/imp_log_emit.c -no-pie -lpthread -o "$@"
	"$@" ipu_csc_vectors.txt
	mkdir -p "$(dir $@)/mut_csc"
	for m in 's/IPU_FMT_RGBA        1u/IPU_FMT_RGBA        2u/' 's/p.bg_w = w;/p.bg_w = h;/' 's/p.ch\[0\].buf_p = dst_phys/p.ch[0].buf_p = src_phys/'; do \
		sed "$$m" $(PROJECT_DIR)/src/t31/openimp_t31_ipu_csc.c > "$(dir $@)/mut_csc/mut_csc.c"; \
		sed 's|../../src/t31/openimp_t31_ipu_csc.c|mut_csc.c|' ipu_csc_test.c > "$(dir $@)/mut_csc/mut_test.c"; \
		$(CC) -std=gnu99 -O1 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I"$(dir $@)/mut_csc" "$(dir $@)/mut_csc/mut_test.c" \
			$(PROJECT_DIR)/src/core/imp_log_emit.c -no-pie -lpthread -o "$(dir $@)/mut_csc/mut"; \
		if "$(dir $@)/mut_csc/mut" ipu_csc_vectors.txt >/dev/null 2>&1; then echo "mutation survived: $$m"; exit 1; fi; \
	done

# covers over the frame edges (#2447)
include $(PROJECT_DIR)/tests/osd_cover.mk
$(eval $(call osd_cover,t31,t31/vendor-1.1.6-osd-edge.txt,-DPLATFORM_T31,t31/openimp_t31_services.c))
check-main: osd-cover-t31
# and while the IPU fails (#2452)
$(eval $(call osd_mask_ipu,t31,-DPLATFORM_T31,t31/openimp_t31_services.c,on off))
check-main: osd-mask-ipu-t31
# ISP masks over the picture edges (#2453)
include $(PROJECT_DIR)/tests/isp_mask_clip.mk
$(eval $(call isp_mask_clip,t31,-DPLATFORM_T31,isp/isp_tseries.c,check-main,repo))
# pictures and OSD calls do not wait for the IPU job of another picture (#2457)
$(eval $(call osd_lock,t31,-DPLATFORM_T31))
check: osd-lock-t31

# ISP masks with crop, scaler and mirror (#2488)
ISP_MASK_CROP_BIN := $(PROJECT_DIR)/build/tests/t31-isp-mask-crop-test
.PHONY: isp-mask-crop
check-main: isp-mask-crop
isp-mask-crop: $(ISP_MASK_CROP_BIN)
	$<
	@awk '/^int IMP_FrameSource_EnableChn[^;]*$$/ { in_fn = 1 } in_fn && /fs_set_format\(/ { fmt = NR } \
		in_fn && /fs_isp_window_store\(chnNum, &fmt\)/ { win = NR } \
		in_fn && win && /OpenIMP_ISP_MaskChannelOn\(chnNum\)/ { on = NR } in_fn && /^}/ { exit } \
		END { if (!(fmt && win > fmt && on > win)) { print "FAIL: EnableChn sends the masks before SET_FMT (#2488)"; exit 1 } }' \
		$(PROJECT_DIR)/src/framesource/framesource_tseries.c
$(ISP_MASK_CROP_BIN): isp_mask_crop_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c $(wildcard $(PROJECT_DIR)/src/isp/openimp_isp_mask*.h)
	@mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -D_GNU_SOURCE -O2 -DPLATFORM_T31 '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/isp \
		isp_mask_crop_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c -pthread -lm \
		-Wl,--wrap=open,--wrap=ioctl -Wl,--unresolved-symbols=ignore-all -o "$@"

# #2495: GetStream packs per section
PACK_SECTIONS_SOC := T31
include ../t40/pack_sections.mk
check: pack-sections

# #2721: IMP_System_MemPoolRequest / SetPool on T31 and T23: the buffers lie in the pool (real VBM, encoder, allocator)
POOL_SRC := $(addprefix $(PROJECT_DIR)/src/,kernel_interface.c t40/openimp_p2_encoder.c openimp_profile.c fifo.c \
	t40/t31_stream_layout.c t31/openimp_t31_compat.c core/imp_log_emit.c)
POOL_SRC_T31 := $(addprefix $(PROJECT_DIR)/src/,t31/openimp_t31_extras.c t40/t31_rate_control.c t40/t31_al_rc.c t40/t31_hevc_headers.c)
POOL_SRC_T23 := $(addprefix $(PROJECT_DIR)/src/,t23/openimp_t23_misc.c t23/openimp_t23_persist.c t23/openimp_t23_encoder.c t23/openimp_t23_ivdc.c t30/t30_helix_encoder.c t21/t21_h264_descriptor.c \
	t30/h264enc/common.c t30/h264enc/cabac.c t30/h264enc/set.c t30/h264enc/slice.c t40/t31_rate_control.c eprc/eprc.c eprc/eprc_mbrc.c)
.PHONY: pool-2721
pool-2721: pool_2721_test.c pool_2721_dma.c $(POOL_SRC) $(POOL_SRC_T31) $(POOL_SRC_T23) $(PROJECT_DIR)/src/dma_alloc.c $(PROJECT_DIR)/src/t40/codec-t40.c
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(c,m)=' -DPLATFORM_T31 -D_GNU_SOURCE -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 pool_2721_test.c pool_2721_dma.c $(POOL_SRC) $(POOL_SRC_T31) -no-pie \
		-Wl,--wrap=open,--wrap=ioctl,--unresolved-symbols=ignore-all -pthread -lm -o $(PROJECT_DIR)/build/tests/pool-2721-t31
	timeout 60 $(PROJECT_DIR)/build/tests/pool-2721-t31
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(c,m)=' -DPLATFORM_T23 -D_GNU_SOURCE -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t40 pool_2721_test.c pool_2721_dma.c $(POOL_SRC) $(POOL_SRC_T23) -no-pie \
		-Wl,--wrap=open,--wrap=ioctl,--unresolved-symbols=ignore-all -pthread -lm -o $(PROJECT_DIR)/build/tests/pool-2721-t23
	timeout 60 $(PROJECT_DIR)/build/tests/pool-2721-t23
check: pool-2721
