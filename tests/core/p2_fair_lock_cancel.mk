CC ?= cc
BIN := build/tests/p2-fair-lock-cancel-test

# #1084: a cancelled ticket waiter must not hang the encoder core lock.
check:
	mkdir -p build/tests
	$(CC) -std=gnu99 -Wall -Wextra -Werror -pthread tests/core/p2_fair_lock_cancel_test.c -o $(BIN)
	timeout 10 $(BIN)
