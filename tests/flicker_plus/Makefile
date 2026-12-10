# oimp_flicker_plus option B core (openimp #1337): host test of src/isp/openimp_flicker_plus.h
CC ?= cc
BUILD := ../../build/tests

.PHONY: check
check:
	@mkdir -p $(BUILD)
	$(CC) -O2 -Wall -Wextra -Werror flicker_plus_host.c -o $(BUILD)/flicker-plus-host -lm
	$(BUILD)/flicker-plus-host
