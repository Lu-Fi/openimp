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
