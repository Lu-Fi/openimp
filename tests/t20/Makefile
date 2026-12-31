# Compile-only layout check: the public headers hold pointer structs whose
# asserts need a 32-bit target, so use a mipsel (or any 32-bit) compiler:
#   make -C tests/t20 check T20_CC=/path/to/mipsel-linux-gcc
# (make presets CC=cc, so a ?= on CC never took effect)
T20_CC ?= mipsel-linux-gcc
CFLAGS ?= -std=gnu99 -O2 -Wall -Wextra -Werror -mabi=32 -march=mips32r2
PROJECT_DIR := ../..
BUILD := $(PROJECT_DIR)/build/tests
OBJ := $(BUILD)/t20-abi-test.o

BYPASS_TEST := $(BUILD)/t20-bypass-test

FLIP_TEST := $(BUILD)/t20-flip-test

DECODER_TEST := $(BUILD)/t20-decoder-test
JPEGDEC_GUARD_TEST := $(BUILD)/t20-jpegdec-guard-test

.PHONY: check clean ivs-bsres-check flicker-glue-check bypass-check flip-check flip-guard-check flip-guard-check decoder-check jpegdec-guard-check onejob-check

ifeq ($(shell command -v $(T20_CC) 2>/dev/null),)
check: flicker-glue-check bypass-check flip-check af-metric-check flip-guard-check decoder-check jpegdec-guard-check onejob-check pushcond-check ivs-bsres-check
	@echo "t20_abi_test: skipped ($(T20_CC) not found; set T20_CC to a 32-bit compiler)"
else
check: $(OBJ) flicker-glue-check bypass-check flip-check af-metric-check flip-guard-check decoder-check jpegdec-guard-check onejob-check pushcond-check ivs-bsres-check
	@echo t20_abi_test: ok
endif

# host test of IMP_ISP_Tuning_SetISPBypass (isp_tseries.c with the 32-bit ABI asserts off, fake ioctl)
bypass-check: $(BYPASS_TEST)
	$(BYPASS_TEST)

$(BYPASS_TEST): bypass_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_T20 -DPLATFORM_T21 -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		bypass_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c \
		-Wl,--wrap=ioctl,--wrap=open,--unresolved-symbols=ignore-all -lpthread -o $@

# openimp #1972: T21 GetAFMetrices takes the metric from the control value
AF_METRIC_TEST := $(BUILD)/t21-af-metric-test
.PHONY: af-metric-check
af-metric-check: $(AF_METRIC_TEST)
	$(AF_METRIC_TEST)

$(AF_METRIC_TEST): t21_af_metric_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_T21 -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		t21_af_metric_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c \
		-Wl,--wrap=ioctl,--wrap=open,--unresolved-symbols=ignore-all -lpthread -o $@

# #954 guard (replaces the #939 copy default): T10/T20 Helix JPEG runs one VPU job by default
# (HELIX_ONE_JOB_DEFAULT 1 on PLATFORM_T20 and, since #1072, PLATFORM_T21), the encoder lends the capture frame when
# OpenIMP_HelixJpeg_OneJobNext() says one job and copies otherwise while rmem has room (#2566); SRC_COPY=1 is opt-in again
onejob-check:
	@mkdir -p $(BUILD)
	@sed -n '/^static int p2_jpeg_lend_wanted/,/^}/p' $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c > $(BUILD)/onejob.txt
	@sed -n '/^static int p2_jpeg_src_copy_forced/,/^}/p' $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c > $(BUILD)/srccopy.txt
	@grep -q 'p2_jpeg_lend_size_ok(width, height)' $(BUILD)/onejob.txt && \
	 grep -q "forced = value && value\[0\] == '1'" $(BUILD)/srccopy.txt && \
	 ! grep -q 'PLATFORM_T20' $(BUILD)/srccopy.txt && \
	 grep -q 'OpenIMP_HelixJpeg_OneJobNext(width, height)' $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c && \
	 grep -q '!OpenIMP_HelixJpeg_CopyFits(width, height)' $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c && \
	 grep -A6 '^#if (defined(PLATFORM_T20) || defined(PLATFORM_T21)) && !defined(PLATFORM_T23)' $(PROJECT_DIR)/src/t30/helix_jpeg.c | grep -q 'HELIX_ONE_JOB_DEFAULT   1u' && \
	 echo "onejob-check: ok"


# host test of the T10/T20 flips (vendor Temper guard + 120 ms wait, openimp #944)
flip-check: $(FLIP_TEST)
	$(FLIP_TEST)

$(FLIP_TEST): flip_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_T20 -DPLATFORM_T21 -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		flip_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c \
		-Wl,--wrap=ioctl,--wrap=open,--unresolved-symbols=ignore-all -lpthread -o $@

# host test of IMP_Decoder_* on T10/T20/T21 (src/t23/openimp_t23_decoder.c as OPENIMP_DECODER_SW_ONLY + the software JPEG decoder)
# openimp #2588: the IVS rmem copy reserves the shared bitstream buffer first
IVS_BSRES_TEST := $(BUILD)/t20-ivs-bsres-test
ivs-bsres-check: $(IVS_BSRES_TEST)
	$(IVS_BSRES_TEST)
	$(IVS_BSRES_TEST) off

$(IVS_BSRES_TEST): ivs_bs_reserve_test.c $(PROJECT_DIR)/src/t31/openimp_t31_ivs.c $(PROJECT_DIR)/src/t31/openimp_t31_ivs.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -DPLATFORM_T20 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-I$(PROJECT_DIR)/src/t31 ivs_bs_reserve_test.c $(PROJECT_DIR)/src/t31/openimp_t31_ivs.c \
		$(PROJECT_DIR)/src/t31/openimp_t31_ivs_move.c $(PROJECT_DIR)/src/t31/openimp_ivs_move_v2.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -o $@

decoder-check: $(DECODER_TEST)
	$(DECODER_TEST)

$(DECODER_TEST): decoder_test.c $(PROJECT_DIR)/src/t23/openimp_t23_decoder.c $(PROJECT_DIR)/src/t23/openimp_t23_jpegdec.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -fno-pie -no-pie "-D_Static_assert(a,b)=" -DPLATFORM_T21 \
		-DOPENIMP_DECODER_SW_ONLY -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		decoder_test.c $(PROJECT_DIR)/src/t23/openimp_t23_decoder.c $(PROJECT_DIR)/src/t23/openimp_t23_jpegdec.c \
		-lpthread -Wl,--wrap=clock_gettime,--wrap=t23_jpeg_decode -o $@

# software JPEG decoder under a guard-page allocator (#2326: refused SOF sampling layouts, no heap over-read)
jpegdec-guard-check: $(JPEGDEC_GUARD_TEST)
	$(JPEGDEC_GUARD_TEST)

$(JPEGDEC_GUARD_TEST): jpegdec_guard_test.c $(PROJECT_DIR)/src/t23/openimp_t23_jpegdec.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -fno-pie -no-pie \
		-Dmalloc=guard_malloc -Dcalloc=guard_calloc -Dfree=guard_free -I$(PROJECT_DIR)/src \
		-c $(PROJECT_DIR)/src/t23/openimp_t23_jpegdec.c -o $@.jpegdec.o
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -fno-pie -no-pie -I$(PROJECT_DIR)/src \
		jpegdec_guard_test.c $@.jpegdec.o -o $@

$(OBJ): t20_abi_test.c $(PROJECT_DIR)/include/imp/imp_encoder.h \
		$(PROJECT_DIR)/include/imp/imp_isp.h
	@mkdir -p $(BUILD)
	$(T20_CC) $(CFLAGS) -c -DPLATFORM_T20 -DPLATFORM_T21 -I$(PROJECT_DIR)/include -o $@ t20_abi_test.c

clean:
	$(RM) $(OBJ) $(BYPASS_TEST) $(DECODER_TEST)

# host test of the T21/T30 flips (vendor Temper guard + 120 ms wait, openimp #948)
flip-guard-check: $(BUILD)/flip-guard-t21 $(BUILD)/flip-guard-t30
	$(BUILD)/flip-guard-t21
	$(BUILD)/flip-guard-t30

$(BUILD)/flip-guard-t21 $(BUILD)/flip-guard-t30: $(BUILD)/flip-guard-%: flip_guard_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_$(shell echo $* | tr a-z A-Z) -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		flip_guard_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c \
		-Wl,--wrap=ioctl,--wrap=open,--unresolved-symbols=ignore-all -lpthread -o $@

# #1306: push_cond monotonic for every P2_PUSH build (source guard)
pushcond-check:
	sh p2_push_cond_mono.sh $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c --mutate

# oimp_flicker_plus option B glue (#1337): synthetic banded frames through isp_tseries.c with a fake ioctl
FLICKER_GLUE_TEST := $(BUILD)/t20-flicker-glue-test

flicker-glue-check: $(FLICKER_GLUE_TEST)
	$(FLICKER_GLUE_TEST)

$(FLICKER_GLUE_TEST): flicker_glue_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c $(PROJECT_DIR)/src/isp/openimp_flicker_plus.h $(PROJECT_DIR)/src/isp/openimp_flicker_plus_glue.h $(PROJECT_DIR)/src/isp/isp_t20_ccm_option.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -fno-pie -no-pie \
		"-D_Static_assert(a,b)=" -DPLATFORM_T20 -DPLATFORM_T21 -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/include \
		flicker_glue_test.c $(PROJECT_DIR)/src/isp/isp_tseries.c $(PROJECT_DIR)/src/core/imp_log_emit.c \
		-Wl,--wrap=ioctl,--wrap=open,--unresolved-symbols=ignore-all -lpthread -lm -o $@
