CC ?= cc
D := build/tests/time64-shim

check:
	mkdir -p $(D)
	$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror -shared -fPIC src/time64_shim.c -o $(D)/libshim.so -ldl -lpthread
	$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror -shared -fPIC -DLIBC_PART tests/core/time64_shim_test.c -o $(D)/libpart.so
	$(CC) -std=gnu99 -O1 -Wall -Wextra -Werror tests/core/time64_shim_test.c -o $(D)/test \
		-L$(D) -Wl,--no-as-needed -lshim -lpart -Wl,-rpath,'$$ORIGIN' -lpthread
	$(D)/test
