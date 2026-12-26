CC ?= cc
BIN := build/tests/imp-log-test

check:
	mkdir -p build/tests
	$(CC) -std=gnu99 -D_GNU_SOURCE -Wall -Wextra -Werror -I src tests/core/imp_log_test.c src/core/imp_log.c -o $(BIN) -lpthread
	$(BIN)
