#!/bin/sh
# fast_start_free.sh [--mutate]: fast_start_free_test.c on src/dma_alloc.c, and the place of the call in
# src/kernel_interface.c: channel 0, after a dequeue without an error, before the frame goes on (#2548).
R=$(cd "$(dirname "$0")/../.." && pwd); CC=${CC:-cc}
T=$(mktemp -d) || exit 2; trap 'rm -rf "$T"' EXIT
mkdir -p "$T/src/core" "$T/tests/t23"; cp "$R"/src/*.h "$T/src/"; cp "$R/tests/t23/fast_start_free_test.c" "$T/tests/t23/"
run() { # dma_alloc.c kernel_interface.c
	cp "$1" "$T/src/dma_alloc.c"
	"$CC" -std=gnu99 -O1 -w -U_FORTIFY_SOURCE -DPLATFORM_T23 -fno-pie -no-pie -I"$R/include" -I"$T/src" -I"$R/src" -o "$T/t" \
		"$T/tests/t23/fast_start_free_test.c" "$R/src/core/imp_log_emit.c" -pthread 2> "$T/err" || { head -5 "$T/err"; return 2; }
	timeout 20 "$T/t" || return 1
	awk '/^int VBMKernelDequeue\(/ { p = 1 } p && /DQBUF error ret/ { e = 1 } p && e && /^    }$/ { r = 1 }
		p && /^    if \(chn == 0\)$/ { c = r } p && /^        DMA_FastStartFrame0\(\);/ { ok = c; c = 0; n++ }
		p && /idx < 0 \|\| idx >= pool->frame_count/ { exit } END { exit !(ok && n == 1) }' "$2" ||
		{ echo "VBMKernelDequeue: no DMA_FastStartFrame0() behind a channel 0 frame"; return 1; }
}
D=$R/src/dma_alloc.c; K=$R/src/kernel_interface.c
run "$D" "$K" || { echo "fast_start_free: FAIL"; exit 1; }
[ "$1" = --mutate ] || exit 0
n=0
while IFS='|' read -r f m; do
	cp "$D" "$T/d"; cp "$K" "$T/k"; [ $f = d ] && s=$D || s=$K
	sed "$m" "$s" > "$T/$f"
	cmp -s "$s" "$T/$f" && { echo "mutation does not apply: $m"; exit 1; }
	run "$T/d" "$T/k" > "$T/out" 2>&1; rc=$?
	[ $rc = 1 ] || { echo "mutation survived or does not build ($rc): $m"; exit 1; }
	n=$((n + 1))
done <<'M'
d|s/ == 0 && paddr == 0) {/ == 0) {/
d|s/if (dma_fs_param("fs_chn0_paddr", &paddr) == 0 && /paddr = 0; dma_fs_param("fs_chn0_paddr", \&paddr); if (/
d|s/return end == b ? -1 : 0;/return 0;/
d|s/^    DMA_FreePhys(old);$//
d|/old = g_fs_pool0.phys_addr;/{n;d}
d|s/^    if (!__atomic_load_n(&g_fs_recheck, __ATOMIC_RELAXED))$/    if (0)/;s/^    if (g_fs_recheck) {/    if (1) {/
d|/^    if (g_fs_recheck) {/,/^    }/s/__atomic_store_n(&g_fs_recheck, 0, __ATOMIC_RELAXED);//
d|s/__atomic_store_n(&g_fs_recheck, 1, __ATOMIC_RELAXED);/DMA_FreePhys(g_fs_pool0.phys_addr);/
k|s/^        DMA_FastStartFrame0();.*//
k|/^    if (chn == 0)$/{N;s/chn == 0)\(.*DMA_Fast\)/chn >= 0)\1/}
M
echo "fast_start_free: $n/$n mutations killed"
