#!/usr/bin/env python3
"""T23 H.264 command lists of the vendor library without the shared
reference ring (#2429).

Usage: t23_noring_list.py T23-1.3.0-libimp.so out-prefix WIDTHxHEIGHT

Runs the vendor rate control and H264E_T21_SliceInit under emulation (Sim in
eprc_oracle.py) and writes <out-prefix>_I.txt (first picture) and _P.txt
(third picture), one "vdma_word=value" per line, the form of
tests/t30/fixtures/t23_stock_*.txt.
"""
import struct
import sys

import eprc_oracle as e

CMD = e.HEAP + 0x3000000
CABAC = e.HEAP + 0x3010000
SLICE_BYTES = 0x1200


def words(w, h, p):
    """What hwicodec_pf_h264e_t21_enc stores with slice +1116 (ring) clear:
    0x291ec..0x2921c, 0x292c8..0x293bc.  The reference (+632 / +636) is 0 for
    an IDR.  +944 / +948 are never written: 0."""
    return {444: 0x4000000, 680: 0x4000000,             # bitstream
            624: 0x3000000, 628: 0x3400000,             # reconstruction
            632: 0x2000000 * p, 636: 0x2400000 * p,     # reference
            648: 0x1000000, 652: 0x1400000,             # source
            660: w, 664: w,
            704: 0x5000000, 720: 0x5000000, 728: 0x5001000,
            736: 0x5002000, 744: 0x5002000}             # EMC


def main():
    lib, out = sys.argv[1:3]
    w, h = (int(v) for v in sys.argv[3].split('x'))
    sim = e.Sim(lib, w=w, h=h, extra=e.validated_vbv(lib, w, h))
    L = sim.L
    for frame in range(3):
        L.w32(sim.H, frame)
        L.call('i264e_ratecontrol_start', sim.H)
        if frame != 1:
            p = int(frame > 0)
            keep = L.rd(sim.SL, SLICE_BYTES)
            for offset, value in words(w, h, p).items():
                L.w32(sim.SL + offset, value)
            # mean motion of the last picture (h264_api_enc 0xc3b1c, 0xc5034):
            # the statistics here are random, take "no motion"
            L.w32(sim.SL + 56, 0)
            L.w32(sim.SL + 60, 0)
            L.w8(sim.SL, p)
            qp = L.rd(sim.R + L.lay['qp'], 1)[0]
            L.call('i264e_cabac_init', sim.R)
            L.call('i264e_cabac_context_init', sim.H, CABAC, 0 if p else 2,
                   qp, 0)
            L.w32(sim.SL + 440, CABAC + 36)
            L.w32(sim.SL + 672, CMD)
            L.wr(CMD, bytes(0x8000))
            L.call('H264E_T21_SliceInit', sim.SL)
            data = struct.unpack('<8192I', L.rd(CMD, 0x8000))
            with open('%s_%s.txt' % (out, 'IP'[p]), 'w') as f:
                for i in range(0, 8192, 2):
                    if not data[i + 1]:
                        break
                    f.write('%08x=%08x\n' % (data[i + 1], data[i]))
            L.wr(sim.SL, keep)
        sim.end(w * h // 40, e.statistics(frame))


if __name__ == '__main__':
    main()
