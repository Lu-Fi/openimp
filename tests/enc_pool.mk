# IMP_Encoder_SetPool codes and buffers (#2454), tests/t40 and tests/t41
.PHONY: enc-pool
enc-pool:
	mkdir -p $(PROJECT_DIR)/build/tests
	$(CC) -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' $(ENC_POOL_DEFS) -D_GNU_SOURCE \
		-I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src -I$(PROJECT_DIR)/src/t40 \
		$(PROJECT_DIR)/tests/t41/enc_pool_test.c $(PROJECT_DIR)/tests/t41/enc_pool_dma.c \
		$(PROJECT_DIR)/src/t40/openimp_p2_encoder.c $(PROJECT_DIR)/src/openimp_profile.c \
		$(PROJECT_DIR)/src/t40/t31_stream_layout.c $(PROJECT_DIR)/src/fifo.c $(ENC_POOL_SRCS) \
		-no-pie -Wl,--unresolved-symbols=ignore-all -pthread -lm \
		-o $(PROJECT_DIR)/build/tests/enc-pool-$(ENC_POOL_SOC)
	timeout 60 $(PROJECT_DIR)/build/tests/enc-pool-$(ENC_POOL_SOC)
