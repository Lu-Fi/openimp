#!/bin/sh
# #1005 guard: every CPU fill (memset / memcpy) of a soc_vpu engine buffer (destination t32_vpu_buf_va(...)) in
# src/t32 is written back (OpenIMP_T32_VpuFlush ... OI_T32_VPU_FLUSH_WBACK) within the next 3 lines.  The rmem arena
# is a cached mapping (vendor 2.0.2.1 alloc_kmem_init: open(/dev/rmem, O_RDWR), mmap MAP_SHARED, no O_SYNC); without
# the write-back the HERA read stale DDR on the T33L (#788 grey plane) and a dirty line can later be evicted over what
# the engine wrote.  Fills into the engine bitstream copy for the caller (s->bs, read by the CPU only) are exempt.
set -e
d=${1:-../../src/t32}
bad=
for f in "$d"/*.c; do
    bad="$bad$(awk -v F="$f" '
        { L[NR] = $0 }
        /(memset|memcpy)\(t32_vpu_buf_va\(/ && !/t32_vpu_buf_va\(&s->bs\)/ { w[++m] = NR }
        END {
            for (i = 1; i <= m; i++) {
                ok = 0
                for (j = w[i]; j <= w[i] + 3 && j <= NR; j++)
                    if (L[j] ~ /OpenIMP_T32_VpuFlush\(.*OI_T32_VPU_FLUSH_WBACK/) ok = 1
                if (!ok) print F ":" w[i]
            }
        }' "$f")"
done
[ -z "$bad" ] || { echo "check_vpu_fill_wb: CPU fill of an engine buffer without write-back:"; echo "$bad"; exit 1; }
# the allocator itself: zero fill + write-back
grep -A3 'memset(t32_vpu_buf_va(b), 0, size);' "$d/openimp_t32_vpu.c" | grep -q 'OpenIMP_T32_VpuFlush(t32_vpu_buf_va(b), size, OI_T32_VPU_FLUSH_WBACK);'
echo "check_vpu_fill_wb: ok"
