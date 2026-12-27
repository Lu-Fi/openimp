# #2553: range flag of the H.264 / H.265 headers against the ISP's CSC (T31, T40, T41, T21, T23)
CC ?= cc
D := build/tests/vui-range
FLAGS := -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -Iinclude -Isrc -Isrc/t30 -Isrc/t30/h264enc
LIBS := -pthread -no-pie -Wl,--unresolved-symbols=ignore-all
SOCS := T31 T40 T41 T21 T23
DEF_T41 := -DPLATFORM_T40

check: $(SOCS:%=run-%)

run-%:
	mkdir -p $(D)
	$(CC) $(FLAGS) -DPLATFORM_$* $(DEF_$*) tests/core/vui_range_test.c $(LIBS) -o $(D)/$*
	timeout 30 $(D)/$*
