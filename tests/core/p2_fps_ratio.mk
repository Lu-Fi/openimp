CC ?= cc
BIN := build/tests/p2-fps-ratio-test

# frmRateDen > 65 must survive the 16-bit ClkRatio (30000/1001 -> 30/1001).
check:
	mkdir -p build/tests
	$(CC) -std=gnu99 -Wall -Wextra -Werror tests/core/p2_fps_ratio_test.c -o $(BIN)
	timeout 10 $(BIN)
