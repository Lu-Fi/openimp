# #2602: a live bit rate step down and up is reached (T31, T40)
CC ?= cc
D := build/tests/rate-step
FLAGS := -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -Iinclude -Isrc
LIBS := -pthread -no-pie -Wl,--unresolved-symbols=ignore-all -lm

check: run-T31 run-T40

run-%:
	mkdir -p $(D)
	$(CC) $(FLAGS) -DPLATFORM_$* tests/core/rate_step_test.c src/t40/t31_al_rc.c src/t40/t31_rate_control.c $(LIBS) -o $(D)/$*
	timeout 30 $(D)/$*
