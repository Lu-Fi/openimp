#!/usr/bin/env python3
"""hera_slice_oracle.py REV LIB [LIB2]: pinned H.264 list words of rate-controlled pictures (#2300).

Runs the vendor rate controller (tools/eprc_t33_oracle.py, unicorn) over random scenes, modes, bit rates and
motion levels, gives every slice block to the vendor's H264E_T32V_SliceInit and writes a selection of pictures
that covers every value of the changing registers, as read by tests/t32/hera2300_test.c, to stdout.
REV 6 = T32, 7 = T33.  LIB = T32 libimp.so 2.2.0 (controller objects byte-identical to T33 2.0.2.1).
LIB2 = T33 libimp.so 2.0.2.1: its SliceInit must give the same words for the selected blocks.
"""
import os
import random
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import eprc_t33_oracle as O                      # noqa: E402
from eprc_oracle import HEAP                     # noqa: E402

COPY, LIST, MAP = HEAP + 0x2000000, HEAP + 0x2004000, HEAP + 0x30000
# addresses, picture size, sharing, CABAC states: not from the controller
SKIP = {0x10004, 0x20014, 0x28004, 0x30004, 0x30078, 0x301c0, 0x30800, 0x30804, 0x68008, 0x9000c, 0x90028, 0x9002c,
        0x90030, 0x90038, 0x90050, 0x9005c, 0x90064} | set(range(0x6a000, 0x6a800, 4))
SKIP_REV = {6: {0x8002c, 0x80030, 0x80054}, 7: {0x4040c, 0x40410, 0x40448, 0x7000c}}
SCENARIOS, PICTURES, CASES = 90, 45, 60


def slice_words(L, block, w, h, p, rev):
    b = bytearray(block)
    b[0] = p
    struct.pack_into('<HH', b, 0xc, w, h)
    struct.pack_into('<I', b, 0x1c, LIST)
    L.wr(COPY, bytes(b))
    L.wr(LIST, bytes(0x4000))
    L.call('H264E_T32V_SliceInit', COPY)
    m, n, r = struct.unpack('<4096I', L.rd(LIST, 0x4000)), {}, {}
    for k in range(0, 4096, 2):
        if not m[k + 1] & 0x80000000:
            break
        reg = m[k + 1] & 0xffffc
        n[reg] = n.get(reg, -1) + 1
        if reg not in SKIP and reg not in SKIP_REV[rev]:
            r[reg, n[reg]] = m[k]
        if m[k + 1] & 0x40000000:
            break
    return r


def scenario(lib, rev, seed):
    r = random.Random(seed)
    w, h = r.choice([(640, 368), (1280, 720), (1920, 1088)])
    mode, kbps = seed % 6, r.choice([60, 400, 1500, 4000, 12000, 30000])
    extra = {0x25c: ('B', r.choice([0, 1])), 0x260: ('I', r.choice([0, MAP])), 0x26c: ('B', r.randint(0, 2)),
             0x26d: ('B', r.randint(0, 3)), 0x168: ('B', r.choice([0, 1])), 0x264: ('I', r.choice([0, 8, 40]))}
    t = O.T33(lib, mode, kbps, rev=rev, w=w, h=h, gop=20, fps=25, minqp=r.choice([1, 10, 20]),
              maxqp=r.choice([38, 45, 51]), initqp=r.choice([-1, 20, 35, 45]), extra=extra,
              motion=r.choice([0, 1, 2, 2, 2, 3, 4, 5, 8, 40, 71]))
    mbs, lvl = w * h // 256, 60.0
    for i in range(PICTURES):
        if r.random() < .1:
            lvl = r.choice([2., 5., 20., 60., 120., 250., 600.])
        c = max(.5, lvl * (.8 + .4 * r.random()))
        idr = i % 20 == 0
        qp = t.start()[1]
        block = bytearray(t.L.rd(t.SL, 0x1000))
        yield w, h, int(not idr), int(i == 0), qp, bytes(block), slice_words(t.L, block, w, h, int(not idr), rev)
        nb = O.model_bytes(qp, idr, mbs, c)
        st = O.model_stats(qp, nb, mbs)
        for j in (39, 40, 41, 42):
            st[j] = r.randint(0, mbs // 3) | r.randint(0, mbs // 3) << 16
        for j in range(22, 39):
            st[j] = r.randint(0, 1 << 20)
        x = min(int(c / 60 * r.uniform(.3, 1.7) * 3e7 * kbps / 2048), 0x7fffffff)
        st[43], st[44] = x // 2, x - x // 2
        if r.random() < .8:                      # the still map of the next picture
            t.L.w32(t.P + 0xb3c, MAP)
            t.L.wr(t.P + 0xb40, b'\1')
            t.L.wr(MAP, bytes(r.randint(0, 7 if c > 3 else 1) for _ in range(0x4000)))
        t.end(nb, st)


def main():
    rev, lib = int(sys.argv[1]), sys.argv[2]
    pics = [p for s in range(SCENARIOS) for p in scenario(lib, rev, s)]
    vals = {}
    for p in pics:
        for k, v in p[6].items():
            vals.setdefault(k, set()).add(v)
    # table-like registers (few values): every value must be in the selection; plus every QP by picture type
    few = {k for k, v in vals.items() if 1 < len(v) <= 40}
    cover = [{(k, p[6][k]) for k in few if k in p[6]} | {('qp', p[2], p[4])} for p in pics]
    left, out = set().union(*cover), []
    while left and len(out) < CASES:
        j = max(range(len(pics)), key=lambda n: len(cover[n] & left))
        left -= cover[j]
        out.append(pics[j])
    print('%d pictures, %d chosen, not covered: %d register values, %d QPs' % (
        len(pics), len(out), sum(x[0] != 'qp' for x in left), sum(x[0] == 'qp' for x in left)), file=sys.stderr)
    if len(sys.argv) > 3:
        L2 = O.T33(sys.argv[3], None, 0).L
        bad = sum(slice_words(L2, p[5], p[0], p[1], p[2], rev) != p[6] for p in out)
        print('second library: %d of %d lists differ' % (bad, len(out)), file=sys.stderr)
        if bad:
            sys.exit(1)
    for w, h, p, first, qp, block, words in out:
        b = bytearray(block[:0x878])
        b[0x1c:0x20] = bytes(4)
        print('P %d %d %d %d %d\nS %s' % (w, h, p, first, qp, b.hex()))
        print('V ' + ' '.join('%x:%d:%x' % (k[0], k[1], v) for k, v in sorted(words.items())))


if __name__ == '__main__':
    main()
