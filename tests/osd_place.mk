# offPos / scalex / scaley of the OSD group attribute (#2441): the shared
# tests/t23/osd_place_test.c, included by tests/{t23,t32,t33,t40,t41} with
#   OSD_PLACE_SOC   prefix of the binary and directory of the vectors
#   OSD_PLACE_LIB   vendor libimp version of the vectors
#   OSD_PLACE_DEFS  platform defines, OSD_PLACE_SRC extra sources
OSD_PLACE_BIN := $(PROJECT_DIR)/build/tests/$(OSD_PLACE_SOC)-osd-place-test
OSD_PLACE_ALL := $(PROJECT_DIR)/tests/t23/osd_place_test.c $(PROJECT_DIR)/src/t23/openimp_t23_osd.c \
	$(OSD_PLACE_SRC) $(PROJECT_DIR)/src/core/imp_log_emit.c

.PHONY: osd-place
osd-place: $(OSD_PLACE_BIN)
	$(OSD_PLACE_BIN) $(PROJECT_DIR)/tests/$(OSD_PLACE_SOC)/vendor-$(OSD_PLACE_LIB)-osd-place.txt \
		$(PROJECT_DIR)/tests/$(OSD_PLACE_SOC)/vendor-$(OSD_PLACE_LIB)-osd-line.txt

$(OSD_PLACE_BIN): $(OSD_PLACE_ALL) $(PROJECT_DIR)/src/t23/openimp_t23_osd_place.h \
	$(PROJECT_DIR)/src/t23/openimp_t23_osd_abi.h $(PROJECT_DIR)/src/t23/openimp_t23_osd_ipu.h
	@mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Werror $(OSD_PLACE_DEFS) '-D_Static_assert(c,m)=' \
		-Wno-unused-result -Wno-unused-function -fno-pie -no-pie \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src $(OSD_PLACE_ALL) -pthread \
		-Wl,--wrap=open,--wrap=ioctl -Wl,--unresolved-symbols=ignore-all -o "$@"
