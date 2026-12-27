#!/bin/sh
# flush_cache_mutants.sh <cc> (#2139): flush_cache_form_test must die when the library again sends a flush
# direction above 2 (rmem / AVPU) or a range past the end of the AVPU buffer to the kernel.
CC=${1:-cc}
P=$(cd ../.. && pwd)
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
mutate() { # <name> <old> <new>
	python3 - "$P/src/dma_alloc.c" "$T/$1.c" "$2" "$3" <<'PY' || exit 1
import sys
t = open(sys.argv[1]).read()
if sys.argv[3] not in t:
    sys.exit("mutation did not apply")
open(sys.argv[2], "w").write(t.replace(sys.argv[3], sys.argv[4], 1))
PY
	sed "s|#include \"../../src/dma_alloc.c\"|#include \"$T/$1.c\"|" flush_cache_form_test.c >"$T/$1_t.c"
	$CC -O2 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -I"$P/include" -I"$P/src" -I. \
		"$T/$1_t.c" -o "$T/$1" -pthread || exit 1
	if ( "$T/$1" ) >/dev/null 2>&1; then echo "FAIL: mutant $1 survived"; exit 1; fi
	echo "ok: mutant $1 died"
}
mutate dir_unchecked '(unsigned int)dir > 2u && !g_is_devmem_rmem' '0 && !g_is_devmem_rmem'
mutate dir_signed_only '(unsigned int)dir > 2u && !g_is_devmem_rmem' 'dir > 2 && !g_is_devmem_rmem'
mutate no_clip 'if (info.len > buf->size - offset)' 'if (0)'
mutate dir_3_allowed '(unsigned int)dir > 2u' '(unsigned int)dir > 3u'
