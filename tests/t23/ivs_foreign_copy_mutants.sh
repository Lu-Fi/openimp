#!/bin/sh
# openimp #1194: every mutant of the foreign-interface copy must fail
# ivs_foreign_copy_test.  Usage: ivs_foreign_copy_mutants.sh [CC]
set -u
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
cc=${1:-${CC:-cc}}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
src=$root/src/t31/openimp_t31_ivs.c
build() {
	$cc -std=gnu11 -O1 -no-pie -w -DPLATFORM_T23 -I"$root/include" -I"$root/src" \
		-I"$root/src/t31" "$here/ivs_foreign_copy_test.c" "$1" \
		"$root/src/t31/openimp_t31_ivs_move.c" "$root/src/t31/openimp_ivs_move_v2.c" \
		"$root/src/core/imp_log_emit.c" -pthread -o "$2"
}
run() { timeout 120 "$1" >/dev/null 2>&1 && timeout 120 "$1" off >/dev/null 2>&1; }
build "$src" "$tmp/base" || { echo "base build failed"; exit 1; }
run "$tmp/base" || { echo "FAIL: unmutated source does not pass"; exit 1; }
bad=0
n=0
mutant() { # name, sed expression
	n=$((n + 1))
	sed "$2" "$src" >"$tmp/m.c"
	if cmp -s "$src" "$tmp/m.c"; then
		echo "FAIL: mutant $1 did not change the source"; bad=1; return
	fi
	if ! build "$tmp/m.c" "$tmp/m"; then
		echo "FAIL: mutant $1 does not build"; bad=1; return
	fi
	if run "$tmp/m"; then
		echo "FAIL: mutant $1 survived"; bad=1
	else
		echo "ok: mutant $1 died"
	fi
}
mutant phys0 's/c->work.phyAddr = c->copy_phys;/c->work.phyAddr = 0;/'
mutant no_writeback 's/if (c->copy_phys)       \/\* #1194: a device/if (0)       \/* #1194: a device/'
mutant no_headroom 's/largest >= (size_t)size + IVS_COPY_RMEM_KEEP/largest >= (size_t)size/'
mutant headroom_gt 's/largest >= (size_t)size + IVS_COPY_RMEM_KEEP/largest > (size_t)size + IVS_COPY_RMEM_KEEP/'
mutant no_fallback 's/    copy = malloc(size);/    copy = NULL;/'
mutant env_ignored "s/on = !(value \&\& value\[0\] == '0');/on = 1;/"
mutant heap_free 's/        (void)DMA_FreePhys(c->copy_phys);/        ;/'
mutant stale_phys 's/^    c->copy_phys = 0;$/    ;/'
mutant no_stats 's/DMA_RmemStats(&used, &total, &largest) == 0 &&/(DMA_RmemStats(\&used, \&total, \&largest), largest = (size_t)-1, 1) \&\&/'
[ "$bad" = 0 ] && echo "ivs foreign copy: $n mutants died" || exit 1
