# #2601: QP range of the EP2 header before every picture (T31, T40, T41)
CC ?= cc
D := build/tests/ep2-range
FLAGS := -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -Iinclude -Isrc
LIBS := -pthread -no-pie -Wl,--unresolved-symbols=ignore-all
DEF_T41 := -DPLATFORM_T40
SRC_T41 := src/t40/t41_command_builder.c src/t40/t41_command_layout.c src/t40/t41_hw_rate_control.c src/t40/t41_rate_control.c src/t40/t41_stream_layout.c

check: run-T31 run-T40 run-T41

run-%:
	mkdir -p $(D)
	$(CC) $(FLAGS) -DPLATFORM_$* $(DEF_$*) tests/core/ep2_range_test.c src/t40/t31_al_rc.c src/t40/t31_rate_control.c $(SRC_$*) $(LIBS) -o $(D)/$*
	timeout 30 $(D)/$*
