# T32 ioctl ABI table (#287): host asserts, trace-reference check and the
# optional cross-check against open-tx-isp driver/t32/tx_isp_t32_abi.h
#   make -C tests/t32 check
#   make -C tests/t32 check-drv [OPEN_TX_ISP=<checkout>] [DRV_REF=<ref>] | [DRV_T32_DIR=<dir>]
CC ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Werror
PROJECT_DIR := ../..
BUILD := $(PROJECT_DIR)/build/tests
TEST_BIN := $(BUILD)/t32-ioctl-abi-test
# SetH264Vui / SetH265Vui -> SPS (#1105): needs the vendor 2.x encoder header layouts (T32 2.2.0 / T33 2.0.2.1 en)
VUI_HDR = $(lastword $(sort $(wildcard $(PROJECT_DIR)/../../thingino-out/*/build/thingino-raptor-hal-*/ingenic-headers/$(1)/en $(HOME)/thingino-out/*/build/thingino-raptor-hal-*/ingenic-headers/$(1)/en /mnt/NVMe/git/thingino-out/*/build/thingino-raptor-hal-*/ingenic-headers/$(1)/en)))
T32_VUI_HEADERS := $(or $(T32_HEADERS),$(call VUI_HDR,T32/2.2.0))
T33_VUI_HEADERS := $(or $(T33_HEADERS),$(call VUI_HDR,T33/2.0.2.1))
# vui / enc-lock / enc-abi are part of the gate: missing vendor headers fail the step
# (#2225; they used to print SKIPPED and pass).  T32_VENDOR_HEADERS_OPTIONAL=1
# keeps the old warning for hosts that cannot have the headers; never set it
# where `make check` is the gate.
define vendor_hdr_missing
	@echo "$(if $(T32_VENDOR_HEADERS_OPTIONAL),WARNING,ERROR): $(1) test SKIPPED: no vendor headers (set $(2) to the vendor $(3) en headers, #2225)"
	@$(if $(T32_VENDOR_HEADERS_OPTIONAL),true,false)
endef
VUI_SRC := vui_test.c $(PROJECT_DIR)/src/t32/openimp_t32_enc_e1.c $(PROJECT_DIR)/src/t32/openimp_t32_h264.c \
	$(PROJECT_DIR)/src/t32/openimp_t32_h265.c $(PROJECT_DIR)/src/t30/radix/t30_radix_hevc.c
HERA_BIN := $(BUILD)/t32-hera-list-test
HERA_SRC := hera_list_test.c $(PROJECT_DIR)/src/t32/openimp_t32_hera.c $(PROJECT_DIR)/src/t32/openimp_t32_h264.c \
	$(PROJECT_DIR)/src/t30/h264enc/cabac.c $(PROJECT_DIR)/src/t30/h264enc/common.c \
	$(PROJECT_DIR)/src/t32/openimp_t32_hera_h265.c $(PROJECT_DIR)/src/t32/openimp_t32_h265.c \
	$(PROJECT_DIR)/src/t30/radix/t30_radix_hevc.c $(PROJECT_DIR)/src/t30/radix/t30_radix_cabac.c
HERA_DEPS := $(HERA_SRC) $(PROJECT_DIR)/src/t32/openimp_t32_hera.h $(PROJECT_DIR)/src/t32/openimp_t32_hera_tab.h \
	$(PROJECT_DIR)/src/t32/openimp_t32_h264.h $(PROJECT_DIR)/src/t32/openimp_t32_h265.h \
	$(PROJECT_DIR)/src/t32/openimp_t32_hera_h265.h $(PROJECT_DIR)/src/t32/openimp_t32_hera_h265_tab.h
# two channel threads build lists at once (E3-22): no shared static scratch
HERA_MT_BIN := $(BUILD)/t32-hera-mt-test
HERA_MT_SRC := hera_mt_test.c $(filter-out hera_list_test.c,$(HERA_SRC))
# #2396 / #2397: chroma QP offset, QpgAI row, SDE_CFG1 bit 6, H.265 MotionQuality vs vendor 2.2.0 (QEMU)
H2300_BIN := $(BUILD)/t32-hera2300-test
H96_BIN := $(BUILD)/t32-hera2396-test
H2300_SRC := hera2300_test.c $(filter-out hera_list_test.c,$(HERA_SRC))
H96_SRC := hera2396_test.c $(filter-out hera_list_test.c,$(HERA_SRC))
# #2408: the H.265 controller's per-unit tables into the analysis work buffer (vendor offsets, QEMU dump)
AUX08_BIN := $(BUILD)/t32-aux2408-test
AUX08_SRC := aux2408_test.c $(filter-out hera_list_test.c,$(HERA_SRC))
# rate control (#295): attribute mapping, closed loop, vendor 2.2.0 sequences
RC_BIN := $(BUILD)/t32-rc-test
RC33_SRC := $(PROJECT_DIR)/src/t32/openimp_t32_rc33.c $(PROJECT_DIR)/src/eprc/eprc_t33_h264.c \
	$(PROJECT_DIR)/src/eprc/eprc_t33_h265.c
RC33_HDR := $(PROJECT_DIR)/src/t32/openimp_t32_rc33.h $(PROJECT_DIR)/src/eprc/eprc_t33.h \
	$(PROJECT_DIR)/src/eprc/eprc_t33_mem.h
RC_SRC := rc_test.c $(PROJECT_DIR)/src/t32/openimp_t32_rc.c $(PROJECT_DIR)/src/eprc/eprc.c \
	$(PROJECT_DIR)/src/eprc/eprc_mbrc.c $(RC33_SRC)
RC_DEPS := $(RC_SRC) $(PROJECT_DIR)/src/t32/openimp_t32_rc.h $(PROJECT_DIR)/src/eprc/eprc.h \
	$(PROJECT_DIR)/src/eprc/eprc_internal.h $(RC33_HDR)
# eprc T33 H.264 port (#295): QP of every picture vs the vendor 2.2.0 runs
RC33_BIN := $(BUILD)/t32-rc33-test
# ... and the HERA list words made from its slice block (-l)
RC33_HERA := $(PROJECT_DIR)/src/t32/openimp_t32_hera.c $(PROJECT_DIR)/src/t30/h264enc/cabac.c \
	$(PROJECT_DIR)/src/t30/h264enc/common.c
# IMP attributes -> i264e parameters and SetDefaultParam (#295) vs vendor 2.2.0
RC_IMP_BIN := $(BUILD)/t32-rc-imp-test
YUVRC_BIN := $(BUILD)/t32-yuvrc-test
DBK_BIN := $(BUILD)/t32-h264dbk-test
# eprc T33 H.265 port + i265e glue (#295): parameters and QP of every picture vs vendor 2.2.0
RC65_BIN := $(BUILD)/t32-rc65-test
# #2507: pinned calls of the vendor controller (revision 7, engine statistics, still vote, intra refresh), all of its memory
PIN_BIN := $(BUILD)/t32-eprc33pin-test
PIN_SRC := eprc33pin_test.c $(PROJECT_DIR)/src/eprc/eprc_t33_h264.c $(PROJECT_DIR)/src/eprc/eprc_t33_h265.c
# IMP frame rate / GOP glue (#295) vs vendor 2.2.0 encoder_get_fps_mask
GOP33_BIN := $(BUILD)/t32-gop33-test
DRV_BIN := $(BUILD)/t32-ioctl-abi-drv-test
INC := -DPLATFORM_T32 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src
DEPS := ioctl_abi_test.c $(PROJECT_DIR)/src/t32/openimp_t32_ioctl.h
OPEN_TX_ISP ?= $(PROJECT_DIR)/../open-tx-isp
DRV_REF ?= origin/claude/t32-ds-batch
DRV_EXTRACT := $(BUILD)/t32-drv-abi

# OpenIMP ISP lifecycle (#288) incl. the IQ-bin loader (#289) = vendor plus the
# shared allocator's rmem cache write-back when the ISP memory is freed; the
# day/night bin run also ignores vendor EnableTuning's isp-m0 request (later issue)
# #302: compile-time IMPEncoderProfile check, 32-bit layout (MIPS o32 aligns int64 to 8)
PROFILE_FLAGS := -m32 -malign-double -ffreestanding -fsyntax-only -std=gnu99 -Wall -Wextra -Werror
OI_ISP_PENDING := rmem
OI_BIN_PENDING := rmem,DEFAULT_CMD_ISP_TUNING
# FrameSource (#290): + the /dev/rmem cache invalidate before each depth copy
OI_FS_PENDING := rmem,DEFAULT_CMD_ISP_TUNING
# soc_vpu channel layer (#291) + JPEG encoder (#292): the VPU part equals the vendor's;
# + the /dev/rmem write-back of the new stream buffers; JPEG job register image
OI_ENC_PENDING := rmem,DEFAULT_CMD_ISP_TUNING

# IMP_Decoder (#301): header parse + engine job of the vendor 2.0.0 decoder
DEC_BIN := $(BUILD)/t32-dec-test
DEC_SRC := dec_test.c $(PROJECT_DIR)/src/t32/openimp_t32_jpegd.c
DEC_DEPS := $(DEC_SRC) $(PROJECT_DIR)/src/t32/openimp_t32_jpegd.h $(PROJECT_DIR)/src/t32/openimp_t32_ioctl.h

# the decoder channel under threads and a clock step (#2345)
DECTD_BIN := $(BUILD)/t32-dec-teardown-test

ACODEC_BIN := $(BUILD)/t32-acodec-test
ACODEC_SRC := acodec_test.c $(PROJECT_DIR)/src/audio/openimp_audio_enc_dec.c \
	$(PROJECT_DIR)/src/audio/openimp_audio_codec.c

AUDIO_BIN := $(BUILD)/t32-audio2x-test
AUDIO_DEPS := audio2x_test.c $(PROJECT_DIR)/src/t40/openimp_p3_audio.c \
	$(PROJECT_DIR)/src/t32/openimp_t32_audio2x.inc

# encoder stream slots (#691): full buffer drops the new frame, StopRecvPic drains the queue
ENCQ_BIN := $(BUILD)/t32-encq-test
ENCQ_DEPS := encq_test.c $(PROJECT_DIR)/src/t32/openimp_t32_encq.h
# frame time stamp from the DQBUF capture time (#1655)
FSTS_BIN := $(BUILD)/t32-fs-ts-test
# FrameSource PM state (#2307): real openimp_t32_fs.c with a fake framechan, T32 and T33 builds
FSPM_SRC := fs_pm2307_test.c fs_pm2307_stubs.c $(PROJECT_DIR)/src/core/imp_log_emit.c
FSPM_DEPS := $(FSPM_SRC) $(PROJECT_DIR)/src/isp/openimp_isp_mask_size.h $(PROJECT_DIR)/src/t32/openimp_t32_fs.c $(PROJECT_DIR)/src/t32/openimp_t32_fs_f1.inc \
	$(PROJECT_DIR)/src/t32/openimp_t32_fs_joint.inc $(PROJECT_DIR)/src/t32/openimp_t32_rt.h
FSPM_BIN := $(BUILD)/t32-fs-pm2307-test
FSPM33_BIN := $(BUILD)/t33-fs-pm2307-test

.PHONY: mempool-carve check check-main check-timing check-drv vui enc-lock enc-abi rect-abi vendor-hdr-guard enc-codes enc-whole enc-life isp-osd snapraw
# check = check-main + check-timing.  The top-level `make check` runs check-main in its parallel part and
# check-timing (encoder stream queue drain, encoder lock / E1 API threads, encoder codes with PollingStream waits:
# timing-sensitive under host load) alone in its serial part (#2348).
check: check-main
	@$(MAKE) --no-print-directory check-timing

# T32 / T33 IMP_MemPool: pool allocations carved from the pool block (#2322)
check-main: $(H2300_BIN) mempool-carve isp-osd
mempool-carve:
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_T32 \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src mempool_carve_test.c \
		-o $(BUILD)/t32-mempool-carve-test -pthread
	$(BUILD)/t32-mempool-carve-test

check-timing: $(ENCQ_BIN)
	$(ENCQ_BIN)
	$(MAKE) enc-lock
	$(MAKE) enc-codes
	$(MAKE) enc-whole
	$(MAKE) enc-life

check-main: $(YUVRC_BIN) $(DBK_BIN) $(FSTS_BIN) $(TEST_BIN) $(HERA_BIN) $(RC_BIN) $(RC33_BIN) $(RC_IMP_BIN) $(RC65_BIN) $(PIN_BIN) $(GOP33_BIN) $(AUDIO_BIN) $(ACODEC_BIN) $(DEC_BIN) $(DECTD_BIN) $(HERA_MT_BIN) $(H96_BIN) $(AUX08_BIN) $(FSPM_BIN) $(FSPM33_BIN)
	$(YUVRC_BIN)
	$(DBK_BIN)
	sh check_ex_server.sh
	sh check_fs_packed.sh
	sh check_fs_ts.sh
	$(FSTS_BIN)
	$(DECTD_BIN)
	$(FSPM_BIN) >/dev/null 2>&1 || $(FSPM_BIN)
	$(FSPM33_BIN) >/dev/null 2>&1 || $(FSPM33_BIN)
	sh check_enc_pad.sh
	sh check_vpu_fill_wb.sh
	$(TEST_BIN)
	$(MAKE) vui
	$(MAKE) snapraw
	$(MAKE) rect-abi
	$(MAKE) vendor-hdr-guard
	# T32 offline LDC parameter file guard (#978, beyond vendor): checks + mutants + wiring in the job code
	sh ./ldc_par_mut.sh $(PROJECT_DIR)/src/t32/openimp_t32_ldc_par.h ldc_par_test.c $(PROJECT_DIR)/src
	grep -q 'ldc_par_check(buf, n, sizeof(buf), j->w, j->h)' $(PROJECT_DIR)/src/t32/openimp_t32_isp_ctl.c
	grep -q 'calloc(1, LDC_PAR_BUF)' $(PROJECT_DIR)/src/t32/openimp_t32_isp_ctl.c
	# ... and the row rule (#978, user OK 2026-11-30) at every load: CreateJob / UpdateLutToJob, SetChnAttr_Expand, UpdateChnLut
	grep -q 'if (ldc32_rows_refused(name, buf))' $(PROJECT_DIR)/src/t32/openimp_t32_isp_ctl.c
	grep -q 'attr->enable == 1 && fs_ldc_file_refused(chnNum, attr->lut_name)' $(PROJECT_DIR)/src/t32/openimp_t32_fs.c
	grep -q 'if (fs_ldc_file_refused(chnNum, lut_name))' $(PROJECT_DIR)/src/t32/openimp_t32_fs.c
	# T32 offline LDC block row rule (#978): which parameter blocks end on the engine
	sh ./check_ldc_block.sh
	$(DEC_BIN)
	gzip -dc vendor-2.2.0-gop33.txt.gz | $(GOP33_BIN) /dev/stdin
	$(RC_BIN) vendor-2.2.0-rc-imp-h264.txt
	$(RC33_BIN) vendor-2.2.0-rc-h264.txt vendor-2.2.0-rc33-h264.txt -m 2 vendor-2.2.0-rc33-motion2-h264.txt \
		-r vendor-2.2.0-rc33-rows-h264.txt
	# ... and the HERA list words of the controller's slice block (vendor H264E_T32V_SliceInit)
	gzip -dc vendor-2.2.0-rc33-slice-h264.txt.gz | $(RC33_BIN) -m 2 -r -l /dev/stdin
	# ... and the run-time setters (i264e_set_param 0x11..0x14, taken at the next IDR)
	gzip -dc vendor-2.2.0-rc33-setters-h264.txt.gz | $(RC33_BIN) -m 2 -r /dev/stdin
	gzip -dc vendor-2.2.0-rc-imp.txt.gz | $(RC_IMP_BIN) vendor-2.2.0-rc-imp-defaults.txt /dev/stdin
	# H.265: IMP attribute -> i265e parameters, then the QP of every picture (+ IDR row sizes)
	gzip -dc vendor-2.2.0-rc65-params.txt.gz | $(RC65_BIN) /dev/stdin
	gzip -dc vendor-2.2.0-rc65-h265.txt.gz | $(RC65_BIN) /dev/stdin
	# #2507: the controller call by call, its whole memory (tools/t32/eprc33/pinrec.py)
	gzip -dc vendor-2.2.0-eprc33pin-h264.txt.gz | $(PIN_BIN) /dev/stdin
	gzip -dc vendor-2.2.0-eprc33pin-h265.txt.gz | $(PIN_BIN) /dev/stdin
	# audio (#329): vendor 2.x software volume, AO block queue, extras
	$(AUDIO_BIN)
	# #2406: EnableDrcAndEq passes the stock drc_eq words, refuses audioProcess-neo
	set -e; B="$(BUILD)/drc-abi"; mkdir -p "$$B/neo" "$$B/stock"; \
	$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror -Wno-unused-function $(INC) drc_abi_test.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm -o "$$B/drc-abi-test"; \
	$(CC) -shared -fPIC -O1 -DDRC_NEO drc_fake_lib.c -o "$$B/neo/libaudioProcess.so"; \
	$(CC) -shared -fPIC -O1 drc_fake_lib.c -o "$$B/stock/libaudioProcess.so"; \
	LD_LIBRARY_PATH="$$B/neo" "$$B/drc-abi-test" neo; \
	LD_LIBRARY_PATH="$$B/stock" "$$B/drc-abi-test" stock
	# AENC/ADEC (#298): G.711A/U, G.726, ADPCM bytes == vendor 2.2.0, frame time stamps
	$(ACODEC_BIN)
	# H.264 (#293) and H.265 (#294) on HERA: command lists + parameter sets / slice
	# headers vs vendor 2.2.0
	gzip -dc vendor-2.2.0-hera-h264.txt.gz vendor-2.2.0-hera-h265.txt.gz vendor-2.2.0-hera-noshare.txt.gz vendor-2.2.0-hera-yuv.txt.gz > $(BUILD)/t32-hera-lists.txt
	$(HERA_BIN) $(BUILD)/t32-hera-lists.txt vendor-2.2.0-h264-headers.txt vendor-2.2.0-h265-headers.txt
	$(HERA_MT_BIN)
	$(H96_BIN)
	gzip -dc vendor-2.2.0-hera-rcslice-h264.txt.gz | $(H2300_BIN)
	$(AUX08_BIN)
	for p in T32 T31 T41 T23; do $(CC) $(PROFILE_FLAGS) -DPLATFORM_$$p -I$(PROJECT_DIR)/include \
		encoder_profile_test.c || exit 1; done; echo "encoder profile numbering (T32 2.x, T31/T41/T23): ok"
	python3 $(PROJECT_DIR)/tools/t32/t32_ioctl_seq.py check vendor-2.2.0-ioctl-seq-*.txt
	python3 $(PROJECT_DIR)/tools/t32/t32_ioctl_seq.py diff vendor-2.2.0-ioctl-seq-isp.txt \
		openimp-ioctl-seq-isp.txt --ignore $(OI_ISP_PENDING)
	python3 $(PROJECT_DIR)/tools/t32/t32_ioctl_seq.py diff vendor-2.2.0-ioctl-seq-bin.txt \
		openimp-ioctl-seq-bin.txt --ignore $(OI_BIN_PENDING)
	for s in fs fs3; do python3 $(PROJECT_DIR)/tools/t32/t32_ioctl_seq.py diff vendor-2.2.0-ioctl-seq-$$s.txt \
		openimp-ioctl-seq-$$s.txt --ignore $(OI_FS_PENDING) || exit 1; done
	for s in vpu jpeg h264 h265 ivdc; do python3 $(PROJECT_DIR)/tools/t32/t32_ioctl_seq.py diff vendor-2.2.0-ioctl-seq-$$s.txt \
		openimp-ioctl-seq-$$s.txt --ignore $(OI_ENC_PENDING) || exit 1; done
	# IMP_Decoder (#301): vendor libimp 2.0.0 (QEMU, 2.0.0 helix decode path) vs OpenIMP
	python3 $(PROJECT_DIR)/tools/t32/t32_ioctl_seq.py diff vendor-2.0.0-ioctl-seq-dec.txt \
		openimp-ioctl-seq-dec.txt --ignore rmem
	grep -v '^#' vendor-2.0.0-dec-job.txt > $(BUILD)/t32-dec-job-vendor.txt
	grep -v '^#' openimp-dec-job.txt > $(BUILD)/t32-dec-job-openimp.txt
	diff $(BUILD)/t32-dec-job-vendor.txt $(BUILD)/t32-dec-job-openimp.txt && \
		echo "JPEG decode job register image (3 pictures): identical"
	grep -v '^#' vendor-2.2.0-jpeg-job.txt > $(BUILD)/t32-jpeg-job-vendor.txt
	grep -v '^#' openimp-jpeg-job.txt > $(BUILD)/t32-jpeg-job-openimp.txt
	diff $(BUILD)/t32-jpeg-job-vendor.txt $(BUILD)/t32-jpeg-job-openimp.txt && \
		echo "JPEG job register image (jpegQp -1/30/80): identical"
	# ISP tuning (#296): id, direction, VI and payload of every IMP_ISP_Tuning_*
	# request and the return codes, vendor 2.2.0 vs OpenIMP
	python3 $(PROJECT_DIR)/tools/t32/t32_tuning_table.py diff vendor-2.2.0-tuning.txt openimp-tuning.txt --rc

$(DECTD_BIN): dec_teardown_test.c $(PROJECT_DIR)/src/t32/openimp_t32_decoder.c $(PROJECT_DIR)/src/openimp_mono_cond.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror "-D_Static_assert(a,b)=" $(INC) \
		-o $@ dec_teardown_test.c -pthread -Wl,--wrap=clock_gettime

$(FSPM_BIN): $(FSPM_DEPS)
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function $(INC) -o $@ $(FSPM_SRC) -pthread

$(FSPM33_BIN): $(FSPM_DEPS)
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function $(INC) -DPLATFORM_T33 -o $@ $(FSPM_SRC) -pthread

$(FSTS_BIN): fs_ts_test.c $(PROJECT_DIR)/src/t32/openimp_t32_fs_ts.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src -o $@ fs_ts_test.c

$(ENCQ_BIN): $(ENCQ_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src -o $@ encq_test.c

$(DEC_BIN): $(DEC_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(INC) -o $@ $(DEC_SRC)

$(HERA_BIN): $(HERA_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(INC) -o $@ $(HERA_SRC) -lm

$(H2300_BIN): hera2300_test.c $(HERA_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(INC) -o $@ $(H2300_SRC) -lm

$(H96_BIN): hera2396_test.c $(HERA_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(INC) -o $@ $(H96_SRC) -lm

$(HERA_MT_BIN): hera_mt_test.c $(HERA_DEPS) $(PROJECT_DIR)/src/eprc/eprc_t33_mem.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(INC) -o $@ $(HERA_MT_SRC) -pthread -lm

# host build: the 32-bit stream ABI asserts of imp_encoder.h do not hold on
# a 64-bit host (the rate-control attributes hold no pointers)
$(RC_BIN): $(RC_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -ffp-contract=off -DPLATFORM_T32 '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -o $@ $(RC_SRC) -lm

$(AUDIO_BIN): $(AUDIO_DEPS)
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -Wno-unused-function $(INC) -o $@ audio2x_test.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm

$(ACODEC_BIN): $(ACODEC_SRC) $(PROJECT_DIR)/src/audio/openimp_audio_codec.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror $(INC) -o $@ $(ACODEC_SRC) \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -pthread -ldl -lm

$(RC_IMP_BIN): rc_imp_test.c $(RC_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -ffp-contract=off -DPLATFORM_T32 '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -o $@ rc_imp_test.c $(filter-out rc_test.c,$(RC_SRC)) -lm

$(DBK_BIN): h264dbk_test.c $(PROJECT_DIR)/src/t32/openimp_t32_h264.c $(PROJECT_DIR)/src/t32/openimp_t32_h264.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -o $@ h264dbk_test.c \
		$(PROJECT_DIR)/src/t32/openimp_t32_h264.c

$(YUVRC_BIN): yuvrc_test.c $(RC_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -ffp-contract=off -DPLATFORM_T32 '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -o $@ yuvrc_test.c $(filter-out rc_test.c,$(RC_SRC)) -lm

$(AUX08_BIN): $(AUX08_SRC) $(RC_DEPS) $(HERA_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -ffp-contract=off -DPLATFORM_T32 '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -o $@ $(AUX08_SRC) $(filter-out rc_test.c,$(RC_SRC)) -lm

$(RC65_BIN): rc65_test.c $(RC_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -ffp-contract=off -DPLATFORM_T32 '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include \
		-I$(PROJECT_DIR)/src -o $@ rc65_test.c $(filter-out rc_test.c,$(RC_SRC)) -lm

$(PIN_BIN): $(PIN_SRC) $(PROJECT_DIR)/src/eprc/eprc_t33.h $(PROJECT_DIR)/src/eprc/eprc_t33_mem.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -ffp-contract=off -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -o $@ $(PIN_SRC) -lm

$(GOP33_BIN): gop33_test.c $(PROJECT_DIR)/src/t32/t32_gop33.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I$(PROJECT_DIR)/src -o $@ gop33_test.c

$(RC33_BIN): rc33_test.c $(RC33_SRC) $(RC33_HDR) $(RC33_HERA)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -std=gnu99 -ffp-contract=off -DPLATFORM_T32 -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-o $@ rc33_test.c $(RC33_SRC) $(RC33_HERA) -lm

$(TEST_BIN): $(DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(INC) -o $@ ioctl_abi_test.c

check-drv:
	@mkdir -p $(BUILD)
	@if [ -n "$(DRV_T32_DIR)" ]; then dir="$(DRV_T32_DIR)"; \
	elif git -C "$(OPEN_TX_ISP)" rev-parse -q --verify "$(DRV_REF)" >/dev/null 2>&1; then \
		dir="$(DRV_EXTRACT)"; mkdir -p "$$dir"; \
		for f in tx_isp_t32_abi.h tx_isp_t32_abi_attr.h; do \
			git -C "$(OPEN_TX_ISP)" show "$(DRV_REF):driver/t32/$$f" > "$$dir/$$f" || exit 1; done; \
	else echo "check-drv: skipped (no DRV_T32_DIR, no $(DRV_REF) in $(OPEN_TX_ISP))"; exit 0; fi; \
	$(CC) $(CFLAGS) $(INC) -DOI_T32_DRV_CROSSCHECK -I"$$dir" -o $(DRV_BIN) ioctl_abi_test.c && $(DRV_BIN)

# #1105: SetH264Vui / SetH265Vui into the next IDR's SPS, vendor 2.2.0 (T32) / 2.0.2.1 (T33) bytes
vui: $(VUI_SRC) vui_test_expect.h
ifneq ($(T32_VUI_HEADERS),)
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T32 -I$(T32_VUI_HEADERS) -I$(PROJECT_DIR)/src -I. \
		-o $(BUILD)/t32-vui-test $(VUI_SRC) -lpthread
	$(BUILD)/t32-vui-test
else
	$(call vendor_hdr_missing,t32 VUI,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T32 -DPLATFORM_T33 -I$(T33_VUI_HEADERS) -I$(PROJECT_DIR)/src -I. \
		-o $(BUILD)/t33-vui-test $(VUI_SRC) -lpthread
	$(BUILD)/t33-vui-test
else
	$(call vendor_hdr_missing,t33 VUI,T33_HEADERS,T33 2.0.2.1)
endif

# #2210 (review E3-01): enc_lock / e1_lock order: the real frame sink of an H.264 channel and the E1 API calls run
# side by side for 3 s and must both stop when asked (the old order deadlocked within ms).  The encoder core uses
# include/ (64-bit host: ABI asserts off), the E1 file the vendor headers, like the VUI test.
ENC_LOCK_SRC := enc_lock_test.c enc_lock_e1.c enc_lock_stubs.c enc_lock_layer.c $(PROJECT_DIR)/src/t32/openimp_t32_encoder.c \
	$(PROJECT_DIR)/src/t32/openimp_t32_enc_e1.c
ENC_LOCK_CC = $(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_T32 $(2)
define enc_lock_run
	@mkdir -p $(BUILD)/enc-lock-$(1)
	$(call ENC_LOCK_CC,$(1),$(2)) '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-c $(PROJECT_DIR)/src/t32/openimp_t32_encoder.c -o $(BUILD)/enc-lock-$(1)/enc.o
	$(call ENC_LOCK_CC,$(1),$(2)) '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-c $(4) -o $(BUILD)/enc-lock-$(1)/test.o
	$(call ENC_LOCK_CC,$(1),$(2)) '-D_Static_assert(c,m)=' -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src \
		-c enc_lock_layer.c -o $(BUILD)/enc-lock-$(1)/layer.o
	$(call ENC_LOCK_CC,$(1),$(2)) -c enc_lock_stubs.c -o $(BUILD)/enc-lock-$(1)/stubs.o
	$(call ENC_LOCK_CC,$(1),$(2)) -I$(3) -I$(PROJECT_DIR)/src -c enc_lock_e1.c -o $(BUILD)/enc-lock-$(1)/e1t.o
	$(call ENC_LOCK_CC,$(1),$(2)) -I$(3) -I$(PROJECT_DIR)/src -c $(PROJECT_DIR)/src/t32/openimp_t32_enc_e1.c \
		-o $(BUILD)/enc-lock-$(1)/e1.o
	$(CC) -o $(BUILD)/$(1)-enc-lock-test $(BUILD)/enc-lock-$(1)/*.o -lpthread
	$(BUILD)/$(1)-enc-lock-test $(5)
endef
# #2347: PollingStream / GetStream wait on the monotonic clock: a clock step (first NTP sync) must not end them
.PHONY: enc-mono
check-main: enc-mono
enc-mono:
	@! grep -n CLOCK_REALTIME $(PROJECT_DIR)/src/t32/openimp_t32_encoder.c
	@grep -q 'openimp_cond_init_mono(&e->done)' $(PROJECT_DIR)/src/t32/openimp_t32_encoder.c

# #2225 guard: without headers vui / enc-lock / enc-abi fail, with the opt-out they pass
vendor-hdr-guard:
	@for t in vui enc-lock enc-abi snapraw modctl2617 isp-mask-clip-t32 isp-mask-wire-t32; do \
		if $(MAKE) --no-print-directory $$t T32_VUI_HEADERS= T33_VUI_HEADERS= ENC_ABI_T32= ENC_ABI_T33= \
			T32_VENDOR_HEADERS_OPTIONAL= >/dev/null 2>&1; then \
			echo "FAIL: make $$t passes without vendor headers (#2225)"; exit 1; fi; \
		$(MAKE) --no-print-directory $$t T32_VUI_HEADERS= T33_VUI_HEADERS= ENC_ABI_T32= ENC_ABI_T33= \
			T32_VENDOR_HEADERS_OPTIONAL=1 >/dev/null 2>&1 || { \
			echo "FAIL: make $$t T32_VENDOR_HEADERS_OPTIONAL=1 fails without headers"; exit 1; }; \
	done; echo "vendor-hdr-guard: missing vendor headers fail vui / enc-lock / enc-abi / snapraw / isp-mask-* (#2225)"

enc-lock: $(ENC_LOCK_SRC)
ifneq ($(T32_VUI_HEADERS),)
	$(call enc_lock_run,t32,,$(T32_VUI_HEADERS),enc_lock_test.c,3)
else
	$(call vendor_hdr_missing,t32 enc-lock,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(call enc_lock_run,t33,-DPLATFORM_T33,$(T33_VUI_HEADERS),enc_lock_test.c,3)
else
	$(call vendor_hdr_missing,t33 enc-lock,T33_HEADERS,T33 2.0.2.1)
endif

# #2266 #2267 #2268 (review E3-19..21): every channel call with a channel out of range / not created and the other
# refusals -> the vendor 2.2.0 / 2.0.2.1 code; PollingStream(chn, 0) waits without limit, StopRecvPic /
# UnRegisterChn / DestroyChn end the wait.  Same objects as enc-lock (own build dirs), enc_codes_test.c as the test.
# #2342: ISP-drawn OSD regions (sensor number, hide on destroy, NULL picture)
define isp_osd_run
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror -DPLATFORM_T32 $(2) '-D_Static_assert(c,m)=' -fno-pie -no-pie \
		-I$(3) -I$(PROJECT_DIR)/src isp_osd2342_test.c $(PROJECT_DIR)/src/t32/openimp_t32_isp_osd.c \
		$(PROJECT_DIR)/src/core/imp_log_emit.c -Wl,--unresolved-symbols=ignore-all -lpthread -o $(BUILD)/$(1)-isp-osd2342-test
	$(BUILD)/$(1)-isp-osd2342-test
endef
isp-osd: isp_osd2342_test.c $(PROJECT_DIR)/src/t32/openimp_t32_isp_osd.c
ifneq ($(T32_VUI_HEADERS),)
	$(call isp_osd_run,t32,,$(T32_VUI_HEADERS))
else
	$(call vendor_hdr_missing,t32 isp-osd,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(call isp_osd_run,t33,-DPLATFORM_T33,$(T33_VUI_HEADERS))
else
	$(call vendor_hdr_missing,t33 isp-osd,T33_HEADERS,T33 2.0.2.1)
endif

enc-codes: enc_codes_test.c $(ENC_LOCK_SRC)
ifneq ($(T32_VUI_HEADERS),)
	$(call enc_lock_run,t32-codes,,$(T32_VUI_HEADERS),enc_codes_test.c,)
else
	$(call vendor_hdr_missing,t32 enc-codes,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(call enc_lock_run,t33-codes,-DPLATFORM_T33,$(T33_VUI_HEADERS),enc_codes_test.c,)
else
	$(call vendor_hdr_missing,t33 enc-codes,T33_HEADERS,T33 2.0.2.1)
endif

# #2337 (review E3-04 / -05 / -06 / -08): channel under construction, lost picture, map buffer, stuck section loop
enc-life: enc_life_test.c $(ENC_LOCK_SRC)
ifneq ($(T32_VUI_HEADERS),)
	$(call enc_lock_run,t32-life,,$(T32_VUI_HEADERS),enc_life_test.c,)
else
	$(call vendor_hdr_missing,t32 enc-life,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(call enc_lock_run,t33-life,-DPLATFORM_T33,$(T33_VUI_HEADERS),enc_life_test.c,)
else
	$(call vendor_hdr_missing,t33 enc-life,T33_HEADERS,T33 2.0.2.1)
endif

# #2765: the picture scaled for a channel whose width is not a multiple of 16 has the layout the engine reads
.PHONY: enc-scale
check-main: enc-scale
enc-scale: enc_scale_test.c $(PROJECT_DIR)/src/t32/openimp_t32_encoder.c $(PROJECT_DIR)/src/t32/openimp_t33_resize.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DPLATFORM_T32 '-D_Static_assert(c,m)=' -ffunction-sections -fdata-sections \
		-Wl,--gc-sections -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src enc_scale_test.c \
		$(PROJECT_DIR)/src/t32/openimp_t33_resize.c -o $(BUILD)/enc-scale-test -lpthread
	$(BUILD)/enc-scale-test

# #2720: SetChnFrmUsedMode skips and repeats frames as the vendor input thread
.PHONY: enc-used
check-main: enc-used
enc-used: enc_used_test.c $(ENC_LOCK_SRC) $(PROJECT_DIR)/src/frm_used.h
ifneq ($(T32_VUI_HEADERS),)
	$(call enc_lock_run,t32-used,,$(T32_VUI_HEADERS),enc_used_test.c,)
else
	$(call vendor_hdr_missing,t32 enc-used,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(call enc_lock_run,t33-used,-DPLATFORM_T33,$(T33_VUI_HEADERS),enc_used_test.c,)
else
	$(call vendor_hdr_missing,t33 enc-used,T33_HEADERS,T33 2.0.2.1)
endif

# #2720: source scaled to the channel size, channel buffers from the pool, section sizes: what the engine gets
.PHONY: enc-out
check-main: enc-out
enc-out: enc_out_test.c $(ENC_LOCK_SRC) $(PROJECT_DIR)/src/t32/openimp_t33_resize.c $(PROJECT_DIR)/src/t32/openimp_t33_sections.h
ifneq ($(T32_VUI_HEADERS),)
	$(call enc_lock_run,t32-out,,$(T32_VUI_HEADERS),enc_out_test.c,)
else
	$(call vendor_hdr_missing,t32 enc-out,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(call enc_lock_run,t33-out,-DPLATFORM_T33,$(T33_VUI_HEADERS),enc_out_test.c,)
else
	$(call vendor_hdr_missing,t33 enc-out,T33_HEADERS,T33 2.0.2.1)
endif

# #2409 (review E3-39): T33 section mode off = one CHANNEL_RUN a picture, as vendor 2.0.2.1 (same objects as enc-lock)
# #1823: the T32 JPEG job limit is the stream slot
enc-whole: enc_whole_test.c $(ENC_LOCK_SRC)
ifneq ($(T32_VUI_HEADERS),)
	$(call enc_lock_run,t32-whole,,$(T32_VUI_HEADERS),enc_whole_test.c,)
else
	$(call vendor_hdr_missing,t32 enc-whole,T32_HEADERS,T32 2.2.0)
endif
ifneq ($(T33_VUI_HEADERS),)
	$(call enc_lock_run,t33-whole,-DPLATFORM_T33,$(T33_VUI_HEADERS),enc_whole_test.c,)
else
	$(call vendor_hdr_missing,t33 enc-whole,T33_HEADERS,T33 2.0.2.1)
endif

# #2222 / #2235 / #2311: include/imp against the vendor T32 2.2.0 / T33 2.0.2.1 headers: tests/abi (its own check step for
# every SoC); this target runs its T32 / T33 part, also for vendor-hdr-guard.
ENC_ABI_DL = $(wildcard /mnt/NVMe/git/thingino-firmware-LuFi/dl/thingino-raptor-hal/git/ingenic-headers/$(1)/en)
ENC_ABI_T32 := $(or $(T32_HEADERS),$(call ENC_ABI_DL,T32/2.2.0),$(T32_VUI_HEADERS))
ENC_ABI_T33 := $(or $(T33_HEADERS),$(call ENC_ABI_DL,T33/2.0.2.1),$(T33_VUI_HEADERS))
enc-abi:
	$(MAKE) -C ../abi abi-T32 abi-T33 HDR_T32="$(ENC_ABI_T32)" HDR_T33="$(ENC_ABI_T33)"

# #2222: a caller built with our public IMPRect (T32 / T33: inclusive corners p0 / p1, vendor 2.x) hands the OSD and
# IVS move units (their private vendor-layout types) the same words; no vendor headers needed
RECT_CC = $(CC) -std=gnu99 -O2 -Wall -Wextra -Werror '-D_Static_assert(c,m)=' $(2)
define rect_abi_run
	@mkdir -p $(BUILD)
	$(call RECT_CC,$(1),$(2)) -I$(PROJECT_DIR)/include -c rect_abi_pub.c -o $(BUILD)/$(1)-rect-pub.o
	$(call RECT_CC,$(1),$(2)) -I$(PROJECT_DIR)/src -c rect_abi_test.c -o $(BUILD)/$(1)-rect-test.o
	$(CC) -o $(BUILD)/$(1)-rect-abi-test $(BUILD)/$(1)-rect-pub.o $(BUILD)/$(1)-rect-test.o
	$(BUILD)/$(1)-rect-abi-test
endef
rect-abi: rect_abi_pub.c rect_abi_test.c
	$(call rect_abi_run,t32,-DPLATFORM_T32)
	$(call rect_abi_run,t33,-DPLATFORM_T32 -DPLATFORM_T33)

# SnapRaw size / unwind and T33 online-LDC mesh bound against a fake /dev/tx-isp (I-55..I-57)
SNAP_WRAP := -Wl,--wrap=ioctl,--wrap=open,--wrap=close,--wrap=mmap,--wrap=munmap,--wrap=usleep
define snapraw_run
	$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror $(2) -I$(3) -I$(PROJECT_DIR)/src \
		-o $(BUILD)/$(1)-snapraw-test snapraw_test.c $(PROJECT_DIR)/src/t32/openimp_t32_isp_ctl.c $(SNAP_WRAP) -lpthread
	$(BUILD)/$(1)-snapraw-test
endef
# ISP session state (#2340): error unwind, IMP_ISP_Close, SetISPBypass before Open, offline LDC jobs
ISP_SESSION_SRC := $(addprefix $(PROJECT_DIR)/src/t32/,openimp_t32_isp.c openimp_t32_isp_ctl.c openimp_t32_tuning.c)
define isp_session_run
	$(CC) -std=gnu99 -D_GNU_SOURCE -O1 -g '-D_Static_assert(c,m)=' -w -fno-pie -no-pie $(2) -I$(3) \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/isp \
		-o $(BUILD)/$(1)-isp-session-test isp_session_test.c $(ISP_SESSION_SRC) -pthread -lm \
		-Wl,--wrap=ioctl,--wrap=open,--unresolved-symbols=ignore-all
	$(BUILD)/$(1)-isp-session-test
endef
# custom AE / AWB worker threads (#2331 #2310): the T33 test on the PLATFORM_T32 build of the file
.PHONY: algo805-t32
check-main: algo805-t32
algo805-t32: ../t33/algo805_test.c ../t33/algo805_inc/imp/imp_isp.h $(PROJECT_DIR)/src/t40/openimp_p1_algo.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DPLATFORM_T32 -I../t33/algo805_inc -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src $< -lpthread -o $(BUILD)/t32-algo805-test
	$(BUILD)/t32-algo805-test

.PHONY: isp-session
check-main: isp-session
isp-session: isp_session_test.c $(ISP_SESSION_SRC)
	@mkdir -p $(BUILD)
ifneq ($(and $(T32_VUI_HEADERS),$(T33_VUI_HEADERS)),)
	$(call isp_session_run,t32,-DPLATFORM_T32,$(T32_VUI_HEADERS))
	$(call isp_session_run,t33,-DPLATFORM_T32 -DPLATFORM_T33,$(T33_VUI_HEADERS))
else
	@echo "WARNING: isp session test SKIPPED: no vendor headers"
endif

# module bypass word: T33 converts API <-> TOP bits like vendor 2.0.2.1, T32 passes the word (#2617)
define modctl_run
	$(CC) -std=gnu99 -D_GNU_SOURCE -O1 -g '-D_Static_assert(c,m)=' -w -fno-pie -no-pie $(2) -I$(3) \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/isp \
		-o $(BUILD)/$(1)-modctl2617-test ../t33/modctl2617_test.c -pthread -lm -Wl,--wrap=ioctl,--unresolved-symbols=ignore-all
	timeout 60 $(BUILD)/$(1)-modctl2617-test
endef
.PHONY: modctl2617
check-main: modctl2617
modctl2617: ../t33/modctl2617_test.c $(PROJECT_DIR)/src/t32/openimp_t32_tuning.c $(PROJECT_DIR)/src/t32/openimp_t33_modctl.h
ifneq ($(and $(T32_VUI_HEADERS),$(T33_VUI_HEADERS)),)
	@mkdir -p $(BUILD)
	$(call modctl_run,t32,-DPLATFORM_T32,$(T32_VUI_HEADERS))
	$(call modctl_run,t33,-DPLATFORM_T32 -DPLATFORM_T33,$(T33_VUI_HEADERS))
else
	$(call vendor_hdr_missing,t32/t33 module control,T32_HEADERS / T33_HEADERS,T32 2.2.0 / T33 2.0.2.1)
endif

snapraw: snapraw_test.c $(PROJECT_DIR)/src/t32/openimp_t32_isp_ctl.c
ifneq ($(and $(T32_VUI_HEADERS),$(T33_VUI_HEADERS)),)
	@mkdir -p $(BUILD)
	$(call snapraw_run,t32,-DPLATFORM_T32,$(T32_VUI_HEADERS))
	$(call snapraw_run,t33,-DPLATFORM_T32 -DPLATFORM_T33,$(T33_VUI_HEADERS))
else
	$(call vendor_hdr_missing,t32/t33 SnapRaw,T32_HEADERS / T33_HEADERS,T32 2.2.0 / T33 2.0.2.1)
endif

# OSD group attributes offPos / scalex / scaley vs vendor 2.2.0 (#2441)
OSD_PLACE_SOC := t32
OSD_PLACE_LIB := 2.2.0
OSD_PLACE_DEFS := -DPLATFORM_T32
include $(PROJECT_DIR)/tests/osd_place.mk
check-main: osd-place

# covers over the frame edges (#2447)
include $(PROJECT_DIR)/tests/osd_cover.mk
$(eval $(call osd_cover,t32,t32/vendor-2.2.0-osd-edge.txt,-DPLATFORM_T32,t23/openimp_t23_osd.c))
check-main: osd-cover-t32

$(eval $(call osd_lock,t32,-DOSD_T23 -DPLATFORM_T32))
check-main: osd-lock-t32
# and while the IPU fails (#2452)
$(eval $(call osd_mask_ipu,t32,-DPLATFORM_T32,t23/openimp_t23_osd.c,on))
check-main: osd-mask-ipu-t32
# ISP masks over the picture edges (#2453)
include $(PROJECT_DIR)/tests/isp_mask_clip.mk
$(eval $(call isp_mask_clip,t32,-DPLATFORM_T32,t32/openimp_t32_tuning.c,check-main,$(T32_VUI_HEADERS)))
$(eval $(call isp_mask_wire,t32,-DPLATFORM_T32,t32/openimp_t32_isp.c,check-main,$(T32_VUI_HEADERS)))
