# Covers over the frame edges on every OSD path (#2447): tests/osd_cover_test.c,
# included by tests/{t23,t30,t31,t32,t33,t40,t41}.  $(call osd_cover,SOC,VECTORS,DEFINES,SOURCES)
# adds the target osd-cover-SOC.
define osd_cover
.PHONY: osd-cover-$(1)
osd-cover-$(1): $$(PROJECT_DIR)/build/tests/$(1)-osd-cover-test
	$$< $$(PROJECT_DIR)/tests/$(2)

$$(PROJECT_DIR)/build/tests/$(1)-osd-cover-test: $$(PROJECT_DIR)/tests/osd_cover_test.c $$(addprefix $$(PROJECT_DIR)/src/,$(4)) \
	$$(wildcard $$(PROJECT_DIR)/src/t23/openimp_*osd*.h $$(PROJECT_DIR)/src/t31/openimp_t31_osd*.h)
	@mkdir -p "$$(dir $$@)"
	$$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror $(3) '-D_Static_assert(c,m)=' \
		-Wno-unused-result -Wno-unused-function -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -fno-pie -no-pie \
		-I$$(PROJECT_DIR)/include -I$$(PROJECT_DIR)/src -I$$(PROJECT_DIR)/tests \
		$$(PROJECT_DIR)/tests/osd_cover_test.c $$(addprefix $$(PROJECT_DIR)/src/,$(4)) -pthread \
		-Wl,--wrap=open,--wrap=ioctl -Wl,--unresolved-symbols=ignore-all -o "$$@"
endef

# The same covers while the IPU fails (#2452): tests/osd_mask_ipu_test.c.
# $(call osd_mask_ipu,SOC,DEFINES,SOURCES,RUNS) adds osd-mask-ipu-SOC; RUNS: the
# arguments of one run each ("on", "off" = OPENIMP_T31_OSD=0).
define osd_mask_ipu
.PHONY: osd-mask-ipu-$(1)
osd-mask-ipu-$(1): $$(PROJECT_DIR)/build/tests/$(1)-osd-mask-ipu-test
	set -e; for a in $(4); do $$< $$$$a; done

$$(PROJECT_DIR)/build/tests/$(1)-osd-mask-ipu-test: $$(PROJECT_DIR)/tests/osd_mask_ipu_test.c $$(addprefix $$(PROJECT_DIR)/src/,$(3)) \
	$$(wildcard $$(PROJECT_DIR)/src/t23/openimp_*osd*.h $$(PROJECT_DIR)/src/t31/openimp_t31_osd*.h)
	@mkdir -p "$$(dir $$@)"
	$$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror $(2) '-D_Static_assert(c,m)=' \
		-Wno-unused-result -Wno-unused-function -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -fno-pie -no-pie \
		-I$$(PROJECT_DIR)/include -I$$(PROJECT_DIR)/src -I$$(PROJECT_DIR)/tests \
		$$(PROJECT_DIR)/tests/osd_mask_ipu_test.c $$(addprefix $$(PROJECT_DIR)/src/,$(3)) -pthread \
		-Wl,--wrap=open,--wrap=close,--wrap=ioctl -Wl,--unresolved-symbols=ignore-all -o "$$@"
endef

# Lock, handle limit and return codes of openimp_t31_services.c (#2457) and, with
# -DOSD_T23 in DEFINES, openimp_t23_osd.c (#2466): tests/osd_lock_test.c.
# $(call osd_lock,SOC,DEFINES[,MORE SOURCES]) adds osd-lock-SOC.
define osd_lock
.PHONY: osd-lock-$(1)
osd-lock-$(1): $$(PROJECT_DIR)/build/tests/$(1)-osd-lock-test
	$$<

$$(PROJECT_DIR)/build/tests/$(1)-osd-lock-test: $$(PROJECT_DIR)/tests/osd_lock_test.c $$(PROJECT_DIR)/src/t31/openimp_t31_services.c \
	$$(PROJECT_DIR)/src/t23/openimp_t23_osd.c $$(addprefix $$(PROJECT_DIR)/src/,$(3)) \
	$$(wildcard $$(PROJECT_DIR)/src/t23/openimp_*osd*.h $$(PROJECT_DIR)/src/t31/openimp_t31_osd*.h)
	@mkdir -p "$$(dir $$@)"
	$$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror $(2) '-D_Static_assert(c,m)=' \
		-Wno-unused-function -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -fno-pie -no-pie \
		-I$$(PROJECT_DIR)/include -I$$(PROJECT_DIR)/src -I$$(PROJECT_DIR)/tests $$< $$(addprefix $$(PROJECT_DIR)/src/,$(3)) -pthread -o "$$@"
endef
