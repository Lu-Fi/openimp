CC ?= cc

check:
	mkdir -p build/tests
	$(CC) -std=gnu99 -Wall -Wextra -Werror tests/t30/ts_delta_test.c -o build/tests/ts-delta-test
	build/tests/ts-delta-test
