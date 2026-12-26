# ISP masks past the picture edge (#2453) and after a sensor restart (#2456): tests/isp_mask_clip_test.c, included
# by tests/{t23,t31,t32,t40,t41}.  $(call isp_mask_clip,NAME,DEFINES,SOURCES,CHECK,HEADERS)
# adds the target isp-mask-clip-NAME to CHECK.  HEADERS: the vendor en headers
# (T32, T40, T41; "repo" = include/ is enough).  Without them the step fails
# (#2225 rule, #2479); T32_VENDOR_HEADERS_OPTIONAL=1 / T40_VENDOR_HEADERS_OPTIONAL=1
# turns that into a warning on hosts that cannot have the headers.
ISP_MASK_OPT := $(or $(T32_VENDOR_HEADERS_OPTIONAL),$(T40_VENDOR_HEADERS_OPTIONAL))
comma_ := ,
define isp_mask_clip
.PHONY: isp-mask-clip-$(1)
$(4): isp-mask-clip-$(1)
ifeq ($(5),)
isp-mask-clip-$(1):
	@echo "$(if $(ISP_MASK_OPT),WARNING,ERROR): isp mask clip test $(1) SKIPPED: no vendor headers (#2225)"; $(if $(ISP_MASK_OPT),true,false)
else
isp-mask-clip-$(1): $$(PROJECT_DIR)/build/tests/$(1)-isp-mask-clip-test
	$$<
endif

$$(PROJECT_DIR)/build/tests/$(1)-isp-mask-clip-test: $$(PROJECT_DIR)/tests/isp_mask_clip_test.c \
	$$(addprefix $$(PROJECT_DIR)/src/,$(3)) $$(wildcard $$(PROJECT_DIR)/src/isp/openimp_isp_mask*.h)
	@mkdir -p "$$(dir $$@)"
	$$(CC) -std=gnu99 -D_GNU_SOURCE -O2 $(2) '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		$(if $(filter repo,$(5)),,-I$(5)) -I$$(PROJECT_DIR)/include -I$$(PROJECT_DIR)/src -I$$(PROJECT_DIR)/src/isp \
		$$(PROJECT_DIR)/tests/isp_mask_clip_test.c $$(addprefix $$(PROJECT_DIR)/src/,$(3)) -pthread -lm \
		$(if $(findstring P1_STUB,$(2)),,-Wl$$(comma_)--wrap=open$$(comma_)--wrap=ioctl) \
		-Wl,--unresolved-symbols=ignore-all -o "$$@"
endef

# IMP_ISP_EnableSensor / EnableTuning call the resend of the masks (#2456):
# $(call isp_mask_wire,NAME,DEFINES,SOURCE,CHECK,HEADERS)
define isp_mask_wire
.PHONY: isp-mask-wire-$(1)
$(4): isp-mask-wire-$(1)
ifeq ($(5),)
isp-mask-wire-$(1):
	@echo "$(if $(ISP_MASK_OPT),WARNING,ERROR): isp mask wire test $(1) SKIPPED: no vendor headers (#2225)"; $(if $(ISP_MASK_OPT),true,false)
else
isp-mask-wire-$(1): $$(PROJECT_DIR)/build/tests/$(1)-isp-mask-wire-test
	$$<
endif

$$(PROJECT_DIR)/build/tests/$(1)-isp-mask-wire-test: $$(PROJECT_DIR)/tests/isp_mask_wire_test.c $$(PROJECT_DIR)/src/$(3)
	@mkdir -p "$$(dir $$@)"
	$$(CC) -std=gnu99 -D_GNU_SOURCE -O2 $(2) '-D_Static_assert(c,m)=' -w -fno-pie -no-pie \
		-I$(5) -I$$(PROJECT_DIR)/include -I$$(PROJECT_DIR)/src -I$$(PROJECT_DIR)/src/isp \
		$$(PROJECT_DIR)/tests/isp_mask_wire_test.c $$(PROJECT_DIR)/src/$(3) -pthread -lm \
		-Wl$$(comma_)--wrap=open$$(comma_)--wrap=ioctl -Wl$$(comma_)--unresolved-symbols=ignore-all -o "$$@"
endef
