# ISP masks past the picture edge (#2453): tests/isp_mask_clip_test.c, included
# by tests/{t23,t31,t32,t40,t41}.  $(call isp_mask_clip,NAME,DEFINES,SOURCES,CHECK,HEADERS)
# adds the target isp-mask-clip-NAME to CHECK.  HEADERS: the vendor en headers
# (T32, T40, T41; "repo" = include/ is enough); skipped with a warning when
# empty, the shared part runs on T23 and T31 in any case.
comma_ := ,
define isp_mask_clip
.PHONY: isp-mask-clip-$(1)
$(4): isp-mask-clip-$(1)
ifeq ($(5),)
isp-mask-clip-$(1):
	@echo "WARNING: isp mask clip test $(1) SKIPPED: no vendor headers"
else
isp-mask-clip-$(1): $$(PROJECT_DIR)/build/tests/$(1)-isp-mask-clip-test
	$$<
endif

$$(PROJECT_DIR)/build/tests/$(1)-isp-mask-clip-test: $$(PROJECT_DIR)/tests/isp_mask_clip_test.c \
	$$(addprefix $$(PROJECT_DIR)/src/,$(3)) $$(wildcard $$(PROJECT_DIR)/src/isp/openimp_isp_mask.h)
	@mkdir -p "$$(dir $$@)"
	$$(CC) -std=gnu99 -D_GNU_SOURCE -O2 $(2) '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		$(if $(filter repo,$(5)),,-I$(5)) -I$$(PROJECT_DIR)/include -I$$(PROJECT_DIR)/src -I$$(PROJECT_DIR)/src/isp \
		$$(PROJECT_DIR)/tests/isp_mask_clip_test.c $$(addprefix $$(PROJECT_DIR)/src/,$(3)) -pthread -lm \
		$(if $(findstring P1_STUB,$(2)),,-Wl$$(comma_)--wrap=open$$(comma_)--wrap=ioctl) \
		-Wl,--unresolved-symbols=ignore-all -o "$$@"
endef
