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
[ $fail = 0 ] && echo "check_ldc_block: PASS (k=0/2048 hangs, 2043 ends, burst 0 hangs, derived max $z ends, +5 hangs)"
exit $fail
