#!/bin/sh
# T32 offline LDC block row rule (#978): tools/t32/ldc_block_check.py on synthetic blocks (no vendor data).
set -eu
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
C="python3 -I ../../tools/t32/ldc_block_check.py"
mk() { # out k1 k2 zoom len
python3 -I - "$@" <<'PY'
import struct, sys
o, k1, k2, z, ln = sys.argv[1], *[int(a, 0) for a in sys.argv[2:]]
b = bytearray(0x444)
struct.pack_into('<I', b, 0, 0x444); b[8:14] = b'PRJ007'
struct.pack_into('<13I', b, 16, 0x7800001, 0x280438, 0x14, 1920, 1080, 1920, 1920, k1, k2, z, z, 887, ln)
open(o, 'wb').write(b)
PY
}
mk $T/id2048.bin 0 0 2048 0x020c0f0f
mk $T/id2043.bin 0 0 2043 0x020c0f0f
mk $T/len0.bin 0 0 2043 0x020c0f00
mk $T/barrel.bin 300 100 2048 0x020c0f0f
fail=0
$C check $T/id2048.bin >/dev/null && { echo "FAIL: k=0 zoom 2048 must hang"; fail=1; }
$C check $T/id2043.bin >/dev/null || { echo "FAIL: k=0 zoom 2043 must end"; fail=1; }
$C check $T/len0.bin >/dev/null && { echo "FAIL: LEN_COEF burst 0 must hang"; fail=1; }
$C check $T/barrel.bin >/dev/null || { echo "FAIL: k1 300 k2 100 zoom 2048 (pulled in) must end"; fail=1; }
$C derive $T/id2048.bin $T/d.bin 0 0 max zerolut >/dev/null
$C check $T/d.bin >/dev/null || { echo "FAIL: derived max zoom must end"; fail=1; }
z=$(python3 -I -c "import struct,sys; print(struct.unpack_from('<I', open(sys.argv[1],'rb').read(), 52)[0])" $T/d.bin)
$C derive $T/id2048.bin $T/d5.bin 0 0 $((z + 5)) >/dev/null
$C check $T/d5.bin >/dev/null && { echo "FAIL: derived zoom + 5 ($((z + 5))) must hang"; fail=1; }
# the C rule of OpenIMP (src/t32/openimp_t32_ldc_par.h, the load-time refusal) must give the Python verdict on every block:
# the ones above, random blocks and blocks one zoom step either side of the largest zoom that ends
${CC:-cc} -std=c99 -O2 -Wall -Wextra -Werror -I../../src -o $T/lpt ldc_par_test.c
python3 -I - $T <<'PY'
import random, struct, sys
t = sys.argv[1]; random.seed(978)
def mk(n, w, h, k1, k2, z, r2, ln):
    b = bytearray(0x444); struct.pack_into('<I', b, 0, 0x444); b[8:14] = b'PRJ007'
    struct.pack_into('<13I', b, 16, 0x7800001, 0x280438, 0x14, w, h, w, w, k1, k2, z, z, r2, ln)
    open(f'{t}/r{n:03d}.bin', 'wb').write(b)
for n in range(48):
    w, h = random.choice([(1920, 1080), (1280, 720), (640, 360), (2560, 1440), (64, 48), (4, 4), (3, 2)])
    mk(n, w, h, random.randrange(512), random.randrange(512), random.choice([random.randrange(4096), 2048, 2047, 2043]),
       random.choice([887, random.randrange(1 << 32), 0, 1 << 31]), random.choice([0x020c0f0f, 0x0f01, 0x1001, random.randrange(1 << 16)]))
PY
# zoom steps around the last zoom that ends (no 'max' search here: it takes a minute in Python): k = 0 from $z above, k1 300 / k2 100
for dz in 3 4 6; do $C derive $T/id2048.bin $T/m0-$dz.bin 0 0 $((z + dz)) >/dev/null; done
for zz in $(seq 2176 2196); do $C derive $T/id2048.bin $T/m300-$zz.bin 300 100 $zz >/dev/null; done
v=$(for f in $T/m300-*.bin; do $T/lpt $f; done | cut -d' ' -f2 | sort -u | tr '\n' ' ')
[ "$v" = "ENDS HANGS " ] || { echo "FAIL: k1 300 zoom 2176..2196 should cross the row limit ($v)"; fail=1; }
n=0
for f in $T/*.bin; do
	p=$($C check $f >/dev/null && echo ENDS || echo HANGS); c=$($T/lpt $f | cut -d' ' -f2)
	[ "$p" = "$c" ] || { echo "FAIL: $f python $p, C $c"; fail=1; }; n=$((n + 1))
done
[ $fail = 0 ] && echo "check_ldc_block: PASS (k=0/2048 hangs, 2043 ends, burst 0 hangs, derived max $z ends, +5 hangs; C rule = Python on $n blocks)"
exit $fail
