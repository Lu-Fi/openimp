#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""T32 offline LDC parameter block check (openimp #978).

    ldc_block_check.py check FILE...        exit 1 if a block would never end on the engine
    ldc_block_check.py derive SRC OUT K1 K2 [ZOOM|max] [zerolut]
                                            a second block from SRC (header, size, strides,
                                            R2 and LEN_COEF kept), ZOOM 'max' = largest zoom
                                            that still ends, minus 4

A PRJ007 file is a 16-byte header (0x444, CRC, "PRJ007") and the block the driver programs
(open-tx-isp driver/t32/tx_isp_t32_snapldc.c, ioctl 2): +12 w, +16 h, +20/+24 strides,
+28 k1, +32 k2 (register 0x14), +36 y zoom, +40 x zoom (0x1c, Q11), +44 R2 (0x20),
+48 LEN_COEF (0x50), +52 / +564 the Y / UV row shift tables (0x1000 / 0x3000).

Rule (the T32LQ engine as measured for the QEMU model, qemu hw/misc/ingenic-ldc.c,
ldc_pos / ldc_rows_ok): a pixel e rows and d columns from the centre takes its source row
cy + e * f * zoom >> 41 (Q10), f = 2^40 - k1 * r + k2 * (r * r >> 30),
r = (d^2 + e^2) * R2 mod 2^30 (the UV plane at half size with 4 * R2).  A job whose source
row leaves [0, h - 1) in either plane, or whose LEN_COEF read burst lengths (bits 4:0, 12:8)
are 0 or over 15, never ends: the driver logs "The LDC module failed in this operation."
after 1000 jiffies and the frame is lost.  Consequence: k1 = k2 = 0 with zoom 2048 (1.0)
maps the last row onto row h - 1 and hangs; an identity-like block needs zoom < 2048.
Device check on a T32 PRJ007 module 2026-11-29 (#1046): the vendor 1920x1080 block ends
(86 jobs, 86 irqs), the k = 0 / zoom 2048 block timed out - both as this rule predicts.
"""
import struct
import sys

HDR = 16


def pos(d, e, k1, k2, zoom, norm, outer, c):
    r = ((d * d + e * e) * norm) & ((1 << 30) - 1)
    f = (1 << 40) - k1 * r + k2 * ((r * r) >> 30)
    off = (d * ((f * zoom) & ((1 << 64) - 1))) >> 41
    return (c << 10) + off if outer else ((c - 1) << 10) - off


def rows(w, h, k1, k2, zoom, norm):
    """lowest and highest source row (Q10) of a plane; the extremes lie in the outer rows"""
    cx, cy = w // 2, h // 2
    lo, hi = 1 << 62, -(1 << 62)
    for y in range(h):
        e = y - cy if y >= cy else cy - 1 - y
        xs = range(w) if (y < 4 or y >= h - 4) else (0, cx - 1, cx, w - 1)
        for x in xs:
            d = x - cx if x >= cx else cx - 1 - x
            p = pos(e, d, k1, k2, zoom, norm, y >= cy, cy)
            lo, hi = min(lo, p), max(hi, p)
    return lo, hi


def fields(b):
    W = struct.unpack_from('<13I', b, HDR)
    return dict(w=W[3], h=W[4], k1=W[7] & 0x1ff, k2=W[8] & 0x1ff, zy=W[9] & 0xfff,
                zx=W[10] & 0xfff, r2=W[11], len=W[12])


def ends(f, zoom=None):
    z = f['zy'] if zoom is None else zoom
    w, h = f['w'], f['h']
    if w < 2 or h < 2:
        return False, 'size'
    if not all(1 <= ((f['len'] >> (8 * i)) & 0x1f) <= 15 for i in range(2)):
        return False, 'LEN_COEF burst'
    for pw, ph, n in ((w, h, f['r2']), (w // 2, h // 2, f['r2'] << 2)):
        lo, hi = rows(pw, ph, f['k1'], f['k2'], z, n)
        if lo < 0 or hi >= (ph - 1) << 10:
            return False, f'source rows {lo / 1024:.2f}..{hi / 1024:.2f} of {ph}'
    return True, 'ok'


def check(path):
    b = open(path, 'rb').read()
    if len(b) < HDR + 52:
        print(f'{path}: too short')
        return False
    f = fields(b)
    ok, why = ends(f)
    print(f"{path}: {f['w']}x{f['h']} k1={f['k1']} k2={f['k2']} zoom={f['zx']}/{f['zy']} "
          f"R2={f['r2']} len={f['len']:#x} -> {'ENDS' if ok else 'HANGS (' + why + ')'}")
    return ok


def derive(src, out, k1, k2, zarg='max', zerolut=False):
    b = bytearray(open(src, 'rb').read())
    W = list(struct.unpack_from('<13I', b, HDR))
    f = fields(b)
    f['k1'], f['k2'] = k1, k2
    if zarg == 'max':
        z = 4095
        while z > 0 and not ends(f, z)[0]:
            z -= 1
        z -= 4
        if z <= 0:
            raise SystemExit('no zoom ends for these k1/k2')
    else:
        z = int(zarg, 0)
    W[7], W[8], W[9], W[10] = k1, k2, z, z
    struct.pack_into('<13I', b, HDR, *W)
    if zerolut:
        b[HDR + 52:HDR + 52 + 1020] = bytes(1020)
    open(out, 'wb').write(b)
    print(f'{out}: k1={k1} k2={k2} zoom={z}')


if __name__ == '__main__':
    a = sys.argv[1:]
    if a and a[0] == 'check' and len(a) > 1:
        sys.exit(0 if all([check(p) for p in a[1:]]) else 1)
    if a and a[0] == 'derive' and len(a) >= 5:
        derive(a[1], a[2], int(a[3], 0), int(a[4], 0), a[5] if len(a) > 5 else 'max',
               len(a) > 6 and a[6] == 'zerolut')
        sys.exit(0)
    sys.exit(__doc__)
