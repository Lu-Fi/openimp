# #2495: one pack per section, tests/t40 and tests/t41
PACK_SECTIONS_SOC ?= T40
PACK_SECTIONS_BIN := $(PROJECT_DIR)/build/tests/pack-sections-$(PACK_SECTIONS_SOC)
.PHONY: pack-sections
pack-sections: $(PACK_SECTIONS_BIN)
	$(PACK_SECTIONS_BIN)
$(PACK_SECTIONS_BIN): $(PROJECT_DIR)/tests/t40/pack_sections_test.c $(PROJECT_DIR)/src/t40/openimp_p2_encoder.c \
		$(PROJECT_DIR)/src/t40/p2_query.h
	mkdir -p "$(dir $@)"
	$(CC) -std=gnu99 -O1 -g -Wall -Wextra -Werror -DPLATFORM_$(PACK_SECTIONS_SOC) \
		'-D_Static_assert(c,m)=' -Wno-unused-result \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/t40 \
		$(PROJECT_DIR)/tests/t40/pack_sections_test.c $(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c \
		-no-pie -Wl,--unresolved-symbols=ignore-in-object-files \
		-lpthread $(PROJECT_DIR)/src/core/imp_log_emit.c -o $@
