#!/usr/bin/env python3
"""Vectors for the T23 intra refresh (GDR) and the start QP of a channel.

Runs i264e_ratecontrol_start (JZ_VPU_RC_FRAME_START_T21 + h264_api_enc) of
a vendor T23 libimp.so under the emulator of tools/eprc_oracle.py with the
picture words IMP_Encoder_SetGDRCfg / RequestGDR / SetChnInitQP end in.

    tools/eprc_gdr_oracle.py LIBIMP_T23_1.3.0 > tests/eprc/eprc_gdr_vectors.txt

S mode w h gop minqp maxqp bitrate initqp
F since enable request cycle frames | type qp +976 +984 +985 mv0 first end
  (the macroblocks 0x9000 of the map; all others must be 0x8000 when a
  picture refreshes and 0 when not: "end" is then -1)
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import eprc_oracle as eo  # noqa: E402

BUF = eo.HEAP + 0x48000

SCENARIOS = [
    # mode w h gop minqp maxqp kbit init | enable cycle frames requests
    (1, 1920, 1080, 25, 15, 45, 2000, 0, 1, 10, 4, ()),
    (2, 1920, 1080, 50, 15, 45, 2000, 30, 1, 12, 6, (7,)),
    (3, 1280, 720, 60, 20, 45, 1000, 22, 0, 0, 0, (5, 20, 21, 40)),
    (1, 640, 360, 300, 15, 48, 500, 51, 1, 25, 10, (50, 90)),
    (2, 640, 360, 30, 15, 48, 500, 1, 1, 3, 10, ()),
    (1, 2304, 1296, 40, 15, 45, 3000, 0, 1, 120, 2, (3,)),
    (1, 640, 64, 100, 15, 45, 300, 0, 1, 9, 7, (13,)),
    (0, 1280, 720, 50, 15, 45, 1000, 40, 1, 8, 3, (11,)),
]


def main():
    lib = sys.argv[1]
    for n, sc in enumerate(SCENARIOS):
        (mode, w, h, gop, minqp, maxqp, br, init, enable, cycle, frames,
         requests) = sc
        extra = eo.validated_vbv(lib, w, h)
        extra[204] = 0
        s = eo.Sim(lib, mode=mode, w=w, h=h, gop=gop, minqp=minqp,
                   maxqp=maxqp, bitrate=br, maxbitrate=br, extra=extra)
        L = s.L
        L.w32(s.R + 11832, BUF)
        L.w8(s.F + 0x1e8, 0xff)
        L.w8(s.F + 0x1e9, init if init else 0xff)
        print('S', mode, w, h, gop, minqp, maxqp, br, init)
        mbs = ((w + 15) // 16) * ((h + 15) // 16)
        for f in range(130):
            since = f % gop
            req = int(f in requests)
            fr = 5 if req else frames
            L.w32(s.H, since)
            for o, v in ((4344, enable), (4348, req), (4352, cycle),
                         (4356, fr)):
                L.w32(s.H + o, v)
            L.call('i264e_ratecontrol_start', s.H)
            t = L.rd(s.SL, 1)[0]
            qp = L.rd(s.R + L.lay['qp'], 1)[0]
            f976, f984, f985 = (L.rd(s.SL + o, 1)[0] for o in (976, 984, 985))
            mv0 = int(L.r32(s.SL + 36) == 0)
            first, end = 0, 0
            if f976:
                m = struct.unpack('<%dH' % mbs, L.rd(L.r32(s.SL + 980),
                                                     2 * mbs))
                intra = [i for i, v in enumerate(m) if v == 0x9000]
                if intra:
                    first, end = intra[0], intra[-1] + 1
                    assert len(intra) == end - first
                    assert all(v in (0x8000, 0x9000) for v in m)
                else:
                    assert not any(m)
                    end = -1
            print('F', since, enable, req, cycle, fr, t, qp, f976, f984,
                  f985, mv0, first, end)
            size = eo.picture_bytes(f, qp, since == 0, w * h, n % 2)
            s.end(size, eo.statistics(f))


if __name__ == '__main__':
    main()
