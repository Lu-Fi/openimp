#!/usr/bin/env python3
"""Reference vectors for src/eprc/eprc_t30.c from the OEM T30 rate controller
(development aid).

Runs the rate-control entry points of a vendor T30 1.0.5 libimp.so
(i264e_ratecontrol_init / _start / _is_reenc with i264e parameter [0] = 3,
which drive eprc_default_set_T30 / JZ_VPU_RC_VIDEO_CFG_T30 /
FRAME_START_T30 / FRAME_REPEATE_JUDGE_T30 / FRAME_END_T30) under the unicorn
CPU emulator on synthetic picture sizes and statistics, and prints the
picture type and QP sequence that tests/eprc/eprc_test.c checks
EPRC30_* against.  Nothing from the vendor library is copied into OpenIMP;
it is read from the path you pass.  The emulator, the scenarios and the
picture-size and statistics models are those of tools/eprc_oracle.py.

    tools/eprc_t30_oracle.py T30/lib/1.0.5/uclibc/4.7.2/libimp.so > tests/eprc/eprc_t30_vectors.txt
    tools/eprc_t30_oracle.py LIB --real [--random SEED N [FRAMES]]
    tools/eprc_t30_oracle.py LIB [--real] --slice [--dump DIR] ...  (H.264: a 'B'
        line per picture, CRC-32 of the slice-parameter block and of the
        basic-unit targets of h264_get_mb_qp, Lu-Fi/openimp#217)
    tools/eprc_t30_oracle.py LIB [--real] --regs ...  (as --slice, and after each
        'B' line one 'W' line per coding try of the picture: the macroblock
        rate-control register words that the OEM H264E_T30_SliceInit makes
        of the slice block that try is coded with, #217 step 2)
    tools/eprc_t30_oracle.py LIB --regs-fuzz SEED N  (H264E_T30_SliceInit on N
        random slice blocks: a 'Z' line with the input, then its 'W' line)
    tools/eprc_t30_oracle.py LIB --replay SIZES [--sc "18 numbers"]  (open loop: a 'Y' line with the
        coded size of each picture of SIZES (words 'I<bytes>' / 'P<bytes>', whitespace separated, one
        scenario per file; default scenario H.264 VBR 1920x1080 25 fps max 2000 kbit/s, QP 15..45,
        steps 3/15, static 2, change pos 80, quality 2, GOP 50 as the b58 device clips), then the 'F'
        line of the QP the OEM controller picks; a picture of 'I'/'P' type only sets nothing, the IDR
        positions are those of the controller (picture count % GOP), Lu-Fi/openimp issue "T30 VBR")
    tools/eprc_t30_oracle.py LIB --h265 [--random SEED N [FRAMES]]  (H.265, I265eRatectrl)
    tools/eprc_t30_oracle.py LIB --h265-idle [FRAMES]  (H.265 CBR in a nearly empty scene, #2446)
    tools/eprc_t30_oracle.py LIB --h265-reconf [SEED N]  (H.265 run-time change: I265e::reset)
    tools/eprc_t30_oracle.py LIB --h264-reconf [SEED N]  (H.264 run-time change:
        i264e_idr_reconfig, Lu-Fi/openimp#366)
    tools/eprc_t30_oracle.py LIB --h264-reconf --gop [SEED N]  (GOP and frame rate
        at run time: the IMP glue encoder_get_fps_mask, the IDR pictures, #367)
    tools/eprc_t30_oracle.py LIB --h264-reconf --gop --src NUM DEN [SEED N]  (the
        same with a sensor rate NUM/DEN on the frames instead of 25/1: the
        glue codes at min(sensor, channel rate), 'R' lines, #1001)

The OEM T30 i264e codes an IDR whenever the picture count since the last
IDR is a multiple of the GOP (i264e_ratecontrol_start: [0] % gop).  '--real'
replaces the synthetic statistics by counts in the ranges of a real picture
(and a non-zero channel cmpx, the MAD input), so that the scene classes and
the MAD model run on finite values; the S line then carries a 19th field 1.

The T30 i264e glue (i264e parameters in the T20 layout, controller block E
at i264e parameters + 0x9044c):
  i264e_ratecontrol_init  [40] gop, [44]/[48] size, [188] mode, [192] FIXQP
                          QP, [196]/[200] min/max QP, [216] bit rate,
                          [228] I bias, [232] frame / [236] GOP QP step,
                          [244] static time, [248] max bit rate, [252]
                          change pos, [256] quality, [280]/[284] super-frame
                          sizes (i264e_validate_parameters); a1 > 0: init QP
  i264e_ratecontrol_start handle [0] pictures since IDR, +0x1050 parameters;
                          QP at E+0x228, its check word at E+0x220
  i264e_ratecontrol_is_reenc  handle +0xcf8 coded bytes, +0x2e0 frame type
                          (1 IDR), +0x2e4 QP, +0xb50 cmpx, +0x38c statistics
                          block, +0xba8 the (register, value) table of the 25
                          Helix statistics registers (EPRC30_StatRegs)
  both                    handle +0xbb0 the slice-parameter block
                          (H264E_T30_SliceInit input, E+0x234), +0xba4 the
                          macroblock input block (E+0x8c)
"""
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from eprc_oracle import (Lib, HEAP, SCENARIOS, picture_bytes, random_scenarios,
                         statistics)

# the 25 registers the OEM T30 encoder reads after each picture (soc_vpu
# ioctl 0xc0386307 at 0x13200000 + register), in the order of its table
STAT_REGS = (0x800e4, 0x800e8, 0x800ec, 0x80034, 0x80088, 0x8008c, 0x40094,
             0x40098, 0x4009c, 0x400a0, 0x400b8, 0x400bc, 0x400c0,
             0x80120, 0x80124, 0x80128, 0x8012c, 0x80130, 0x80134, 0x80138,
             0x8013c, 0x80140, 0x80144, 0x80148, 0x8014c)
E_OFF = 0x9044c


class SimT30:
    def __init__(self, lib, mode=3, w=1920, h=1080, gop=25, fps=(25, 1), minqp=15, maxqp=45,
                 bitrate=1000, maxbitrate=2000, frm_step=3, gop_step=15, bias=0,
                 static_time=2, change_pos=80, quality=4, initqp=-1, cqp=0, cmpx=0):
        L = self.L = Lib(lib)
        if L.lay['name'] != 'T30':
            raise RuntimeError('not a T30 library')
        self.H = HEAP + 0x10000             # i264e handle (0x1060 bytes)
        self.D = HEAP + 0x14000             # statistics block (handle +0x38c)
        self.TB = HEAP + 0x15000            # register table (handle +0xba8)
        self.R = HEAP + 0x100000            # i264e parameters (E at +0x9044c)
        self.SL = HEAP + 0x30000            # slice parameters (handle +0xbb0 -> E+0x234)
        self.MI = HEAP + 0x40000            # handle +0xba4 -> E+0x8c (macroblock input)
        self.cmpx = cmpx
        L.wr(HEAP, bytes(0x50000))
        L.wr(self.H, bytes(0x8000))
        L.wr(self.R, bytes(0x92000))
        R = self.R
        sizes = validated_sizes(L, w, h)
        L.call('i264e_param_default', R)
        L.w32(R, 3)                         # the T30 controller
        for o, v in ((40, gop), (44, w), (48, h), (188, mode), (192, cqp), (196, minqp),
                     (200, maxqp), (216, bitrate), (228, bias), (232, frm_step),
                     (236, gop_step), (244, static_time), (248, maxbitrate),
                     (252, change_pos), (256, quality), (396, fps[0]), (400, fps[1]),
                     (280, sizes[0]), (284, sizes[1])):
            L.w32(R + o, v)
        L.call('i264e_ratecontrol_init', R, initqp & 0xffffffff)
        H = self.H
        L.w32(H + 0x1050, R)
        L.w32(H + 0x38c, self.D)
        L.w32(H + 0xba8, self.TB)
        L.w32(H + 0xbb0, self.SL)
        L.w32(H + 0xba4, self.MI)
        for i, o in enumerate(STAT_REGS):
            L.w32(self.TB + 8 * i, o)
        self.E = R + E_OFF
        # h264_get_mb_qp (SAS mode 3) indexes its 9-byte class table on the
        # stack at 9..15, past its end, and reads what earlier calls left
        # there; zero those 7 bytes (sp - 608 + 33) on entry so that the
        # slice block is defined (OpenIMP takes 0 for them, eprc_t30.c)
        from unicorn import UC_HOOK_CODE
        from unicorn.mips_const import UC_MIPS_REG_SP
        def _zero_sas_stack(uc, addr, size, data):
            uc.mem_write(uc.reg_read(UC_MIPS_REG_SP) - 608 + 33, bytes(7))
        a = L.syms.get('h264_get_mb_qp')
        if a is not None:
            L.uc.hook_add(UC_HOOK_CODE, _zero_sas_stack, begin=a, end=a)
        # the basic-unit targets as h264_get_mb_qp leaves them: read at its
        # return address, before later calls reuse that stack
        from unicorn.mips_const import UC_MIPS_REG_RA
        self.bu_targets = b''
        self._ret_hooks = set()
        def _at_return(uc, addr, size, data):
            tp = struct.unpack('<I', bytes(uc.mem_read(self.SL + 0x1e4, 4)))[0]
            nt = min(struct.unpack('<i', bytes(uc.mem_read(self.SL + 0x1d8, 4)))[0], 128)
            self.bu_targets = bytes(uc.mem_read(tp, 4 * nt)) if tp and nt > 0 else b''
        def _on_entry(uc, addr, size, data):
            self.bu_targets = b''
            ra = uc.reg_read(UC_MIPS_REG_RA)
            if ra not in self._ret_hooks:
                self._ret_hooks.add(ra)
                uc.hook_add(UC_HOOK_CODE, _at_return, begin=ra, end=ra)
        if a is not None:
            L.uc.hook_add(UC_HOOK_CODE, _on_entry, begin=a, end=a)

    def qp(self):
        return self.L.rd(self.E + 0x228, 1)[0]

    def reconf(self, mode, gop, fps, minqp, maxqp, bitrate, maxbitrate, frm_step, gop_step,
               bias, static_time, change_pos, quality, cqp=0):
        """i264e_idr_reconfig (0x4b4e8), at an IDR picture after
        i264e_ratecontrol_start of the running controller: the latched
        fields (i264e_reconfig_fps_set 0x4d090: flag 0x20 -> [396]/[400];
        the GOP flags 0x40/0x80 -> [40]; the rate-control flag 0x8 ->
        [188]..[256]) go into the i264e parameters, then
        i264e_ratecontrol_init(param, c_clip3(QP of this picture, [196],
        [200])) and i264e_ratecontrol_start again on the same handle"""
        L, R = self.L, self.R
        qp_old = self.qp()
        for o, v in ((40, gop), (188, mode), (192, cqp), (196, minqp), (200, maxqp),
                     (216, bitrate), (228, bias), (232, frm_step), (236, gop_step),
                     (244, static_time), (248, maxbitrate), (252, change_pos),
                     (256, quality), (396, fps[0]), (400, fps[1])):
            L.w32(R + o, v)
        L.call('i264e_ratecontrol_init', R, min(max(qp_old, minqp), maxqp))
        L.call('i264e_ratecontrol_start', self.H)
        return self.qp()

    def slice_init_line(self, p_slice):
        """the 'W' line of the picture about to be coded: H264E_T30_SliceInit
        on the slice block as rate control left it; the basic-unit targets
        are read through +0x1e4 (h264_get_mb_qp's stack, intact right after
        the call), none (zero) when +0x1e4 is 0"""
        blk = self.L.rd(self.SL, 0x1204)
        tp = struct.unpack_from('<I', blk, 0x1e4)[0]
        tg = self.bu_targets if tp else b''
        return slice_init_regs(self.L, blk, p_slice, tg)

    def start(self, since):
        L = self.L
        L.w32(self.H, since)
        L.call('i264e_ratecontrol_start', self.H)
        return self.qp()

    def end(self, nbytes, regs, idr, qp):
        L = self.L
        for i, v in enumerate(regs):
            L.w32(self.TB + 8 * i + 4, v)
        L.w32(self.H + 0xcf8, nbytes)
        L.w32(self.H + 0x2e0, 1 if idr else 3)
        L.w32(self.H + 0x2e4, qp)
        L.w32(self.H + 0xb50, self.cmpx)
        return L.call('i264e_ratecontrol_is_reenc', self.H)


def validated_sizes(L, w, h):
    """param[280], param[284] after i264e_validate_parameters."""
    R = HEAP + 0x200000
    L.wr(R, bytes(0x1000))
    L.call('i264e_param_default', R)
    L.w32(R + 44, w)
    L.w32(R + 48, h)
    L.call('i264e_validate_parameters', R)
    return L.r32(R + 280), L.r32(R + 284)


def real_statistics(frame, w, h):
    """statistics(frame) scaled into the ranges of a real picture, and the
    channel cmpx (as the test)."""
    regs = list(statistics(frame))
    mbs = ((w + 15) // 16) * ((h + 15) // 16)
    k = (frame // 20) % 5
    regs[0] = ((regs[0] % max(1, mbs // (1 + k))) & 0x7fff) | \
              (((regs[4] % max(1, mbs // 3)) & 0x7fff) << 16)
    regs[1] = (regs[1] % (mbs * (1 + 20 * k))) & 0x7ffffff
    regs[2] = (regs[2] % (mbs * (1 + 10 * k))) & 0x7ffffff
    for j in (10, 11, 12):
        regs[j] = regs[j] % max(1, mbs)
    cmpx = 1 + (regs[3] % 40000) * (1 + (frame // 30) % 3)
    return regs, cmpx



# ------------------------------------------------- H264E_T30_SliceInit (#217)
# The OEM hwicodec_pf_h264e_t30_enc copies the first 500 bytes of the
# i264e slice block into a zeroed per-buffer block, sets +0x100..+0x10c
# (+0x108 the command list) and +0x1f1/+0x1f2, and calls
# H264E_T30_SliceInit on it.  Byte 0 is the slice type (0 I, 1 P) there.
MBRC_REGS = (0x40074, 0x4007c, 0x40080, 0x40084, 0x40088, 0x4008c, 0x40090,
             0x40078, 0x400a4, 0x400a8, 0x400ac, 0x400b0, 0x400b4, 0x400c8,
             0x4006c)
BU_REGS = (0x80158, 0x8010c, 0x80108, 0x80104, 0x80100)
SI_BLK, SI_LIST, SI_TGT, SI_QPT = (HEAP + 0x2000000, HEAP + 0x2010000,
                                   HEAP + 0x2040000, HEAP + 0x2050000)


def slice_init_regs(L, blk, p_slice, targets=b''):
    """the 'W' line fields of one OEM H264E_T30_SliceInit run on blk"""
    b = bytearray(0x1204)
    b[:500] = blk[:500]
    b[0] = 1 if p_slice else 0
    struct.pack_into('<I', b, 0x108, SI_LIST)
    struct.pack_into('<I', b, 0x1e4, SI_TGT)
    L.wr(SI_BLK, b)
    L.wr(SI_LIST, bytes(0x30000))
    L.wr(SI_TGT, targets + bytes(0x1000))
    L.call('H264E_T30_SliceInit', SI_BLK)
    regs, tgt, bu = {}, [], False
    for i in range(0x6000):
        value, cmd = struct.unpack('<II', L.rd(SI_LIST + 8 * i, 8))
        if not cmd & 0x80000000:
            break
        a = cmd & 0xffffc
        if 0x80800 <= a < 0x80a00:
            tgt.append(value)
        elif a in MBRC_REGS or a in BU_REGS:
            regs.setdefault(a, value)
            bu = bu or a in BU_REGS
        if cmd & 0x40000000:
            break
    tw = b''.join(struct.pack('<I', v) for v in tgt[:128])
    return 'W %s %d %d %s %08x' % (
        ' '.join('%08x' % regs.get(a, 0) for a in MBRC_REGS), int(bu),
        min(len(tgt), 128), ' '.join('%08x' % regs.get(a, 0) for a in BU_REGS),
        zlib.crc32(tw))


def fuzz_target(k, salt):
    """the basic-unit target k of a --regs-fuzz block (eprc_t30_test.c)"""
    return (k * 0x9e3779b1 + salt) & 0xffffffff


def main_regs_fuzz(lib, seed, n):
    import random
    L = Lib(lib)
    rnd = random.Random(seed)
    L.wr(SI_QPT, bytes(rnd.getrandbits(8) for _ in range(0x1000)))
    for _ in range(n):
        p = rnd.getrandbits(1)
        # the geometry of tools/t30_oem_slice_order.py, random macroblock
        # rate-control fields +0x184..+0x1f3 (the rest stays zero)
        b = bytearray(500)
        mbw, mbh = rnd.choice(((120, 68), (80, 45), (40, 23)))
        b[1], b[2], b[4] = mbw, mbh, mbh - 1
        struct.pack_into('<II', b, 8, mbw * 16, mbh * 16)
        b[0x184:500] = bytes(rnd.getrandbits(8) for _ in range(500 - 0x184))
        b[0x187] = rnd.choice((0, 0, 1, rnd.getrandbits(8)))
        if b[0x187]:
            cnt = rnd.randrange(0, 300)
        else:
            cnt = rnd.getrandbits(32)
        struct.pack_into('<I', b, 0x188, cnt)
        struct.pack_into('<I', b, 0x18c, SI_QPT)
        struct.pack_into('<i', b, 0x1e8, rnd.choice((-1, 0, 1, 2, 3, rnd.getrandbits(31))))
        b[0x1c7] = rnd.choice((0, 1, 2, 3, rnd.getrandbits(8)))
        bu = p and struct.unpack_from('<i', b, 0x1e8)[0] > 1 and b[0x1c7]
        if bu:
            struct.pack_into('<I', b, 0x1d8, rnd.choice((0, 1, rnd.randrange(0, 129),
                                                         rnd.randrange(129, 200))))
        for o in (0x190, 0x191, 0x192, 0x193, 0x1e0, 0x1c8, 0x1e1):
            b[o] = rnd.choice((0, 1, 3, 0x7f, 0x80, 0xff, rnd.getrandbits(8)))
        nt = struct.unpack_from('<I', b, 0x1d8)[0] if bu else 0
        salt = struct.unpack_from('<I', b, 0x1cc)[0]
        tg = b''.join(struct.pack('<I', fuzz_target(k, salt)) for k in range(min(nt, 200)))
        print('Z %d %s' % (p, bytes(b[0x184:0x1f4]).hex()))
        print(slice_init_regs(L, bytes(b), p, tg))


def main_h264_reconf(lib, args):
    """Run-time parameter changes on an H.264 channel (IMP_Encoder_SetChnFrmRate,
    SetChnAttrRcMode, SetGOPSize: i264e_reconfig_*_set only latch the
    change, i264e_encode runs i264e_idr_reconfig when the picture is an
    IDR, #366).  Scenario A (S line) for some pictures, then 'R' + the 18
    fields of scenario B (the size of A) before the IDR picture where the
    change applies: its F line carries the QP of the restarted controller
    (EPRC30_FrameStart, EPRC30_Reinit from the QP the old controller chose
    for that picture, EPRC30_FrameStart).  The first pairs change only the
    frame rate (the #366 case: 25 -> 10 and back), then random pairs."""
    import random
    seed, n = (int(args[0]), int(args[1])) if len(args) > 1 else (0x366, 16)
    rnd = random.Random(seed)
    pool = list(SCENARIOS) + random_scenarios(seed, n)
    pairs = []
    for a in SCENARIOS[:5]:
        b = list(a)
        b[4] = 10 if a[4] != 10 else 25
        pairs.append((a, b))
    for _ in range(n):
        a, b = rnd.choice(pool), list(rnd.choice(pool))
        pairs.append((a, b))
    for k, (a, b) in enumerate(pairs):
        b = list(b)
        b[1], b[2] = a[1], a[2]
        (mode, w, h, gop, fps, minqp, maxqp, br, mbr, fstep, gstep, bias, static,
         cpos, qual, bgmul, initqp, idr) = a[:18]
        s = SimT30(lib, mode=mode, w=w, h=h, gop=gop, fps=(fps, 1), minqp=minqp,
                   maxqp=maxqp, bitrate=br, maxbitrate=mbr, frm_step=fstep, gop_step=gstep,
                   bias=bias, static_time=static, change_pos=cpos, quality=qual,
                   initqp=initqp)
        print('S', ' '.join(str(v) for v in a))
        # the request lands mid-GOP; the vendor applies it at the next IDR
        change = gop * rnd.randint(1, 3)
        frames = change + 2 * b[3] + rnd.randint(1, b[3])
        g, f0 = gop, 0
        for f in range(frames):
            since = (f - f0) % g if f < change else f - change
            if f >= change:
                g = b[3]
                since = (f - change) % g
            is_idr = since % g == 0
            qp = s.start(since)
            if f == change:
                print('R', ' '.join(str(v) for v in b))
                qp = s.reconf(b[0], b[3], (b[4], 1), b[5], b[6], b[7], b[8], b[9], b[10],
                              b[11], b[12], b[13], b[14])
            out = [qp]
            size = picture_bytes(f, qp, is_idr, w * h, k % 2)
            regs = statistics(f)
            while s.end(size, regs, is_idr, qp) == 1:
                qp = s.qp()
                out.append(qp)
                size = max(size // 2, 20)
            print('F', since, ' '.join(str(v) for v in out))


def main_h264_gop(lib, args):
    """IDR pictures of an H.264 channel under IMP_Encoder_SetChnFrmRate and
    SetGOPSize at run time (#367).  The vendor IMP glue encoder_get_fps_mask
    (run here on a channel record: +8 type 1, +0x38/+0x3c frame rate, +0x40
    GOP, +0xc0 mask, +0xc8/+0xcc source rate, +0xd0/+0xd4 rate and +0xd8 GOP
    asked for, +0x394 the i264e handle) runs before every source picture and
    hands frame rate and GOP to i264e_set_param 5 / 7; i264e_reconfig_fps_set
    / _gop_set only latch them (handle +0x913b4 flags 0x20 / 0x80, GOP at
    +0x91668), i264e_encode takes them in i264e_idr_reconfig when the picture
    is an IDR, which it is when the pictures since the last IDR reach the GOP
    (i264e_ratecontrol_start: [0] % gop) or when the glue's channel +0xe0
    flag (set with every rate or GOP it sends) reaches the picture (+8, fenc
    +0x44: i264e_decide_slice_type_and_rd forces an IDR).  Source 25/1; a picture is coded
    when bit 0 of the mask is set.  Output per scenario:
        G fps_num fps_den gop pictures      (CreateChn)
        E picture r num den | E picture g gop   (before that coded picture)
        I idr-picture ...
    A scenario where the vendor reaches GOP 0 (under one second: its
    i264e_ratecontrol_init divides by it) or a rate it builds no picture
    mask for is left out ('#' line)."""
    import random
    src = (25, 1)
    if '--src' in args:
        # #1001: the sensor rate the FrameSource writes on the frame (+0x28 /
        # +0x2c); the glue's encoder rate (+0x38/+0x3c, i264e parameter 5)
        # becomes min(sensor, channel rate): 'S num den' heads the output,
        # 'R picture num den' gives every rate the glue sent (before that
        # coded picture)
        i = args.index('--src')
        src = (int(args[i + 1]), int(args[i + 2]))
        del args[i:i + 3]
        print('S %d %d' % src)
    seed, n = (int(args[0]), int(args[1])) if len(args) > 1 else (0x367, 24)
    rnd = random.Random(seed)
    L = Lib(lib)
    CH, FR, H = HEAP + 0x200000, HEAP + 0x210000, HEAP + 0x300000
    fixed = [
        ((25, 1), 50, [(60, 'r', 10, 1), (200, 'r', 25, 1)]),     # the issue's case
        ((25, 1), 30, [(40, 'g', 60)]),
        ((25, 1), 50, [(17, 'g', 30), (140, 'g', 75), (300, 'g', 100)]),
        ((25, 1), 60, [(33, 'r', 15, 1), (150, 'g', 45)]),
        ((15, 1), 30, [(20, 'r', 25, 2), (90, 'r', 20, 1)]),
        ((25, 1), 50, [(10, 'r', 20, 1), (10, 'g', 20)]),         # both before one picture
    ]
    # the rate's den * the source's num at most 64: above, the glue builds
    # no picture mask (log, -1) and the channel codes nothing
    rates = [(25, 1), (20, 1), (15, 1), (10, 1), (5, 1), (25, 2), (12, 5)]
    scen = list(fixed)
    for _ in range(n):
        fps = rnd.choice(rates)
        ev, f = [], 0
        for _ in range(rnd.randint(1, 4)):
            f += rnd.randint(1, 120)
            if rnd.random() < 0.5:
                ev.append((f, 'r') + rnd.choice(rates))
            else:
                ev.append((f, 'g', rnd.randint(1, 8) * rnd.choice((5, 10, 25))))
        scen.append((fps, rnd.randint(1, 6) * 25, ev))
    from math import gcd
    for fps, gop, ev in scen:
        # CreateChn (T30X device b59: GOP 30 at 25/1 -> GetGOPSize 50): the
        # GOP rounded up to a multiple of num * den of the reduced rate
        gd = gcd(fps[0], fps[1])
        unit = (fps[0] // gd) * (fps[1] // gd)
        cgop = -(-gop // unit) * unit
        L.wr(CH, bytes(0x1000)); L.wr(FR, bytes(0x100)); L.wr(H, bytes(0x93000))
        L.w32(CH + 8, 1); L.w32(CH + 0x394, H)
        for o, v in ((0x38, fps[0]), (0x3c, fps[1]), (0x40, cgop), (0xd0, fps[0]),
                     (0xd4, fps[1]), (0xd8, cgop)):
            L.w32(CH + o, v)
        L.w32(FR + 0x28, src[0]); L.w32(FR + 0x2c, src[1])
        pics, idrs, lines, applied, since, pend = 0, [], [], None, 0, None
        bad = None
        frames = (max(e[0] for e in ev) + 200) * 2
        for f in range(frames):
            for e in ev:
                if e[0] == f:
                    if e[1] == 'r':
                        L.w32(CH + 0xd0, e[2]); L.w32(CH + 0xd4, e[3])
                        lines.append('E %d r %d %d' % (pics, e[2], e[3]))
                    else:
                        L.w32(CH + 0xd8, e[2])
                        lines.append('E %d g %d' % (pics, e[2]))
            L.w32(H + 0x913b4, 0)
            rate0 = (L.r32(CH + 0x38), L.r32(CH + 0x3c))
            mask = L.call('encoder_get_fps_mask', CH, FR)
            rate1 = (L.r32(CH + 0x38), L.r32(CH + 0x3c))
            if src != (25, 1) and rate1 != rate0 and mask != 0xffffffff:
                lines.append('R %d %d %d' % ((pics,) + rate1))
            if L.r32(H + 0x913b4) & 0xc0:
                pend = L.r32(H + 0x91668)
            if mask == 0xffffffff:
                bad = 'no picture mask (rate den * source num > 64)'
                break
            if not mask & 1:
                continue
            # channel +0xe0, set whenever the glue sent a rate or GOP, goes
            # to the picture (+8 -> fenc +0x44): i264e_decide_slice_type_and_rd
            # codes that picture as an IDR (and i264e_idr_reconfig applies)
            force = L.r32(CH + 0xe0) != 0
            L.w32(CH + 0xe0, 0)
            if applied is None or since >= applied or force:
                if pend is not None:
                    applied, pend = pend, None
                if not applied:
                    bad = 'GOP 0'
                    break
                idrs.append(pics)
                since = 0
            since += 1
            pics += 1
        if bad:
            print('# G %d %d %d: the vendor reaches %s' % (fps[0], fps[1], gop, bad))
            continue
        print('G %d %d %d %d' % (fps[0], fps[1], gop, pics))
        for l in lines:
            print(l)
        print('I', ' '.join(str(i) for i in idrs))


def main_replay(lib, args):
    """--replay SIZES [--sc ...]: see the module help."""
    sizes = [int(w[1:]) for w in open(args[0]).read().split()]
    sc = (2, 1920, 1080, 50, 25, 15, 45, 2000, 2000, 3, 15, 0, 2, 80, 2, 0, -1, 50)
    if len(args) > 2 and args[1] == '--sc':
        sc = tuple(int(x) for x in args[2].split())
    (mode, w, h, gop, fps, minqp, maxqp, br, mbr, fstep, gstep, bias, static,
     cpos, qual, bgmul, initqp, idr) = sc[:18]
    s = SimT30(lib, mode=mode, w=w, h=h, gop=gop, fps=(fps, 1), minqp=minqp, maxqp=maxqp,
               bitrate=br, maxbitrate=mbr, frm_step=fstep, gop_step=gstep, bias=bias,
               static_time=static, change_pos=cpos, quality=qual, initqp=initqp)
    print('S', ' '.join(str(v) for v in sc) + ' 1')
    for f, size in enumerate(sizes):
        since = f % idr
        is_idr = since % gop == 0
        qp = s.start(since)
        out = [qp]
        regs, s.cmpx = real_statistics(f, w, h)
        print('Y', size)
        while s.end(size, regs, is_idr, qp) == 1:
            qp = s.qp()
            out.append(qp)
            size = max(size // 2, 20)
        print('F', since, ' '.join(str(v) for v in out))


def main():
    lib = sys.argv[1]
    args = sys.argv[2:]
    if '--replay' in args:
        i = args.index('--replay')
        return main_replay(lib, args[i + 1:])
    if '--h264-reconf' in args:
        args.remove('--h264-reconf')
        if '--gop' in args:
            args.remove('--gop')
            return main_h264_gop(lib, args)
        return main_h264_reconf(lib, args)
    if '--h265-reconf' in args:
        args.remove('--h265-reconf')
        return main_h265_reconf(lib, args)
    if '--h265-idle' in args:
        args.remove('--h265-idle')
        return main_h265_idle(lib, args)
    if '--h265' in args:
        args.remove('--h265')
        return main_h265(lib, args)
    if '--regs-fuzz' in args:
        i = args.index('--regs-fuzz')
        return main_regs_fuzz(lib, int(args[i + 1]), int(args[i + 2]))
    real = '--real' in args
    if real:
        args.remove('--real')
    regs_line = '--regs' in args
    if regs_line:
        args.remove('--regs')
        args.append('--slice')
    # --slice: after each picture a 'B' line, the CRC-32 of the slice-parameter
    # block (0x1204 bytes, +0x1e4 zeroed: h264_get_mb_qp stores a stack address
    # there) and of the basic-unit targets it points to; --dump DIR also writes
    # each block to DIR/<scenario>_<picture>.bin
    slice_crc = '--slice' in args
    if slice_crc:
        args.remove('--slice')
    dump = None
    if '--dump' in args:
        i = args.index('--dump')
        dump = args[i + 1]
        del args[i:i + 2]
    frames = 200 if real else 120
    scenarios = SCENARIOS
    if len(args) > 1 and args[0] == '--sc':
        # explicit scenarios: --sc "18 numbers;18 numbers" [FRAMES]
        scenarios = [tuple(int(x) for x in t.split()) for t in args[1].split(';')]
        frames = int(args[2]) if len(args) > 2 else frames
        args = []
    if len(args) > 2 and args[0] == '--random':
        scenarios = random_scenarios(int(args[1]), int(args[2]))
        frames = int(args[3]) if len(args) > 3 else 150
    for n, sc in enumerate(scenarios):
        (mode, w, h, gop, fps, minqp, maxqp, br, mbr, fstep, gstep, bias, static,
         cpos, qual, bgmul, initqp, idr) = sc[:18]
        s = SimT30(lib, mode=mode, w=w, h=h, gop=gop, fps=(fps, 1), minqp=minqp,
                   maxqp=maxqp, bitrate=br, maxbitrate=mbr, frm_step=fstep, gop_step=gstep,
                   bias=bias, static_time=static, change_pos=cpos, quality=qual,
                   initqp=initqp)
        print('S', ' '.join(str(v) for v in sc) + (' 1' if real else ''))
        for f in range(frames):
            since = f % idr
            is_idr = since % gop == 0
            if slice_crc or dump:
                s.L.w32(s.SL + 0x1e4, 0)        # set again only by a basic-unit run
            qp = s.start(since)
            out = [qp]
            words = [s.slice_init_line(not is_idr)] if regs_line else []
            size = picture_bytes(f, qp, is_idr, w * h, n % 2)
            if real:
                regs, s.cmpx = real_statistics(f, w, h)
            else:
                regs = statistics(f)
            while True:
                if slice_crc or dump:
                    L_ = s.L
                    L_.w32(s.SL + 0x1e4, 0)     # set again only by a basic-unit run
                r = s.end(size, regs, is_idr, qp)
                if r != 1:
                    break
                qp = s.qp()
                out.append(qp)
                if regs_line:
                    words.append(s.slice_init_line(not is_idr))
                size = max(size // 2, 20)
            print('F', since, ' '.join(str(v) for v in out))
            if slice_crc or dump:
                blk = bytearray(s.L.rd(s.SL, 0x1204))
                # +0x1e4: the address of h264_get_mb_qp's basic-unit target
                # array (on its stack, still intact right after the call)
                tp = struct.unpack_from('<I', blk, 0x1e4)[0]
                nt = min(struct.unpack_from('<i', blk, 0x1d8)[0], 128)
                tg = s.L.rd(tp, 4 * nt) if tp and nt > 0 else b''   # 0: none this picture
                blk[0x1e4:0x1e8] = bytes(4)
                if slice_crc:
                    print('B %08x %08x' % (zlib.crc32(bytes(blk)), zlib.crc32(tg)))
                for line in words:
                    print(line)
                if dump:
                    open(os.path.join(dump, '%d_%d.bin' % (n, f)), 'wb').write(bytes(blk))



# ---------------------------------------------------------------- H.265
# The i265e glue (I265eRatectrl, i265e object = i265e_param_t copy at +0):
#   rcInit(this, i265e)     E = this + 0x60; i265e +0x14/+0x18 fps, +0x1c gop,
#                           +0x28/+0x2c size, +0x48 mode, +0x4c QP, +0x50 bit
#                           rate, +0x60 double, +0x70/+0x74 frame/GOP QP step,
#                           +0x9c/+0xa0 max/min QP, +0xa4 I bias, +0xa8 static
#                           time, +0xac, +0xb4 change pos, +0xb8 quality
#   rcStart(this, common)   common +0x28 = frame: +0x778 slice type (2 I),
#                           +0xd54 parameter block (E+0x234), +0xd4c (E+0x8c);
#                           QP at frame +0x77c
#   rcReEncode / rcEnd(this, task)  task +0x28 = frame: +0xea0 bytes, +0xd44
#                           the (register, value) list of the 19 Radix
#                           statistics registers
STAT_REGS_265 = (0x40088, 0x4008c, 0x400a0, 0x400a4, 0x400b0, 0x400b8, 0x40028,
                 0x4002c, 0x200a0, 0x200a4, 0x200a8, 0x200ac, 0x200b0, 0x200b4,
                 0x200b8, 0x200bc, 0x20128, 0x2012c, 0x20130)
RC265 = dict(init='_ZN8I265E_NS13I265eRatectrl6rcInitEP5i265e',
             start='_ZN8I265E_NS13I265eRatectrl7rcStartERNS_15I265eEncodeTaskERNS_17I265eEncodeCommonE',
             end='_ZN8I265E_NS13I265eRatectrl5rcEndEPNS_15I265eEncodeTaskE',
             reenc='_ZN8I265E_NS13I265eRatectrl10rcReEncodeEPNS_15I265eEncodeTaskE')


class SimT30H265:
    def __init__(self, lib, mode=1, w=1920, h=1080, gop=50, fps=(25, 1), minqp=15, maxqp=45,
                 bitrate=1000, frm_step=3, gop_step=15, bias=0, static_time=2, change_pos=80,
                 quality=4, qp=42, fluct=2):
        L = self.L = Lib(lib)
        self.TH = HEAP + 0x10000            # I265eRatectrl
        self.P = HEAP + 0x11000             # i265e (param copy)
        self.F = HEAP + 0x20000             # frame (0x2100)
        self.C = HEAP + 0x13000             # encode common / task (+0x28 = frame)
        self.IO = HEAP + 0x14000            # statistics list
        self.BLK = HEAP + 0x30000           # parameter block 0x1204
        self.MI = HEAP + 0x40000
        L.wr(HEAP, bytes(0x50000))
        L.call('i265e_param_default', self.P)
        P = self.P
        for o, v in ((0x14, fps[0]), (0x18, fps[1]), (0x1c, gop), (0x28, w), (0x2c, h),
                     (0x48, mode), (0x4c, qp), (0x50, bitrate), (0x70, frm_step),
                     (0x74, gop_step), (0x9c, maxqp), (0xa0, minqp), (0xa4, bias),
                     (0xa8, static_time), (0xac, fluct), (0xb4, change_pos), (0xb8, quality)):
            L.w32(P + o, v)
        L.call(RC265['init'], self.TH, P)
        self.E = self.TH + 0x60
        F = self.F
        L.w32(F + 0xd54, self.BLK)
        L.w32(F + 0xd4c, self.MI)
        L.w32(F + 0xd44, self.IO)
        L.w32(self.C + 0x28, F)
        for i, o in enumerate(STAT_REGS_265):
            L.w32(self.IO + 8 * i, 0x13600000 + o)

    def qp(self):
        return self.L.r32(self.F + 0x77c) & 0xff

    def reconf(self, mode, gop, fps, minqp, maxqp, bitrate, frm_step, gop_step, bias,
               static_time, change_pos, quality, qp, fluct):
        """I265eReconfig::ReconfigIdrFrame writes the latched fields into the
        i265e parameters, I265e::reset (0x5bea4 in the 5.4.0 build) ends with
        rcInit on the same I265eRatectrl"""
        L, P = self.L, self.P
        for o, v in ((0x14, fps[0]), (0x18, fps[1]), (0x1c, gop), (0x48, mode), (0x4c, qp),
                     (0x50, bitrate), (0x70, frm_step), (0x74, gop_step), (0x9c, maxqp),
                     (0xa0, minqp), (0xa4, bias), (0xa8, static_time), (0xac, fluct),
                     (0xb4, change_pos), (0xb8, quality)):
            L.w32(P + o, v)
        L.call(RC265['init'], self.TH, P)

    def start(self, idr):
        self.L.w32(self.F + 0x778, 2 if idr else 1)
        self.L.call(RC265['start'], self.TH, self.C)
        return self.qp()

    def end(self, nbytes, regs):
        L = self.L
        for i, v in enumerate(regs):
            L.w32(self.IO + 8 * i + 4, v)
        L.w32(self.F + 0xea0, nbytes)
        if L.call(RC265['reenc'], self.TH, self.C) == 1:
            return 1
        L.call(RC265['end'], self.TH, self.C)
        return 0


# H.265 scenarios: mode w h gop fps minqp maxqp bitrate frame-step gop-step
# I-bias static-time change-pos quality qp fluct
SCENARIOS_265 = [
    (1, 1920, 1080, 50, 25, 15, 45, 2000, 3, 15, 0, 2, 80, 4, 42, 2),
    (2, 1920, 1080, 50, 25, 15, 45, 2000, 3, 15, 0, 2, 80, 4, 42, 2),
    (3, 1280, 720, 30, 15, 20, 51, 1000, 3, 15, 0, 2, 80, 2, 38, 2),
    (0, 1920, 1080, 25, 25, 15, 45, 2000, 3, 15, 0, 2, 80, 4, 32, 2),
    (1, 2304, 1296, 40, 20, 10, 51, 3000, 2, 10, -2, 3, 90, 3, 35, 4),
    (2, 640, 360, 20, 15, 22, 48, 500, 4, 8, 1, 1, 60, 6, 40, 1),
]


def random_scenarios_265(seed, n):
    import random
    rnd = random.Random(seed)
    out = []
    for _ in range(n):
        w, h = rnd.choice([(640, 360), (1280, 720), (1920, 1080), (2304, 1296),
                           (2560, 1440), (800, 448), (352, 288)])
        mn = rnd.randint(5, 30)
        mx = rnd.randint(max(mn + 1, 35), 51)
        out.append((rnd.choice([0, 1, 2, 3]), w, h, rnd.choice([10, 20, 25, 30, 50, 60, 100]),
                    rnd.choice([5, 10, 15, 20, 25, 30]), mn, mx,
                    rnd.choice([200, 500, 1000, 2000, 4000, 8000]), rnd.randint(1, 6),
                    rnd.randint(1, 20), rnd.randint(-3, 3), rnd.randint(1, 5),
                    rnd.randint(20, 100), rnd.randint(1, 7), rnd.randint(mn, mx),
                    rnd.randint(0, 5)))
    return out


def main_h265(lib, args):
    """'H' scenario lines and per picture 'G IDR CRC-BLOCK CRC-MAP QP...':
    the CRC-32 of the parameter block (0x1204 bytes, the QP-map address at
    +0xb4 as 0) and of the QP map after the last decision."""
    import zlib
    scenarios, frames = SCENARIOS_265, 120
    if len(args) > 2 and args[0] == '--random':
        scenarios = random_scenarios_265(int(args[1]), int(args[2]))
        frames = int(args[3]) if len(args) > 3 else 150
    if len(args) > 1 and args[0] == '--sc':
        # explicit scenarios: --sc "16 numbers;16 numbers" [FRAMES]
        scenarios = [tuple(int(x) for x in t.split()) for t in args[1].split(';')]
        frames = int(args[2]) if len(args) > 2 else frames
    for n, sc in enumerate(scenarios):
        (mode, w, h, gop, fps, minqp, maxqp, br, fstep, gstep, bias, static, cpos,
         qual, qp0, fluct) = sc
        s = SimT30H265(lib, mode=mode, w=w, h=h, gop=gop, fps=(fps, 1), minqp=minqp,
                       maxqp=maxqp, bitrate=br, frm_step=fstep, gop_step=gstep, bias=bias,
                       static_time=static, change_pos=cpos, quality=qual, qp=qp0,
                       fluct=fluct)
        L = s.L
        print('H', ' '.join(str(v) for v in sc))
        for f in range(frames):
            idr = f % gop == 0
            qp = s.start(idr)
            out = [qp]
            size = picture_bytes(f, qp, idr, w * h, n % 2)
            regs = list(statistics(f)[:19])
            while s.end(size, regs) == 1:
                out.append(s.qp())
                size = max(size // 2, 20)
            blk = bytearray(L.rd(s.BLK, 0x1204))
            blk[0xb4:0xb8] = bytes(4)
            mi = L.rd(s.MI, L.r32(s.E + 0x90))
            print('G', int(idr), '%08x' % zlib.crc32(bytes(blk)), '%08x' % zlib.crc32(mi),
                  ' '.join(str(v) for v in out))


# CBR channels for --h265-idle: bit rate, GOP
IDLE_265 = [(2000, 50), (500, 25), (128, 250)]


def main_h265_idle(lib, args):
    """A nearly empty 1080p25 scene (#2446): the picture size hardly depends
    on the QP.  'I kbps gop' and the QP of each picture ('Q' lines); the size
    and statistics model is idle_model() of the test."""
    frames = int(args[0]) if args else 200
    px = 1920 * 1080
    for br, gop in IDLE_265:
        s = SimT30H265(lib, mode=1, w=1920, h=1080, gop=gop, fps=(25, 1), minqp=15, maxqp=45,
                       bitrate=br, frm_step=3, gop_step=15, bias=0, static_time=2,
                       change_pos=80, quality=4, qp=35, fluct=2)
        qps = []
        for f in range(frames):
            idr = f % gop == 0
            qp = s.start(idr)
            qps.append(qp)
            size = int(((0.0004 if idr else 0.000002) * px * 2 ** ((26 - qp) / 6.0)) +
                       (1600 if idr else 800)) // 8
            regs = [0] * 19
            regs[1], regs[2], regs[6] = 16, 4, 103696
            regs[15] = int(px * 0.050008 * 256 * 2 ** ((qp - 26) / 12.0) / 64)
            if s.end(size, regs) == 1:
                raise RuntimeError('unexpected re-encode')
        print('I', br, gop)
        for i in range(0, frames, 25):
            print('Q', ' '.join(str(q) for q in qps[i:i + 25]), flush=True)


def main_h265_reconf(lib, args):
    """Run-time parameter changes (IMP_Encoder_SetChnAttrRcMode,
    SetChnFrmRate, SetGOPSize on an H.265 channel): scenario A for some GOPs,
    then at an IDR the rate-control fields of scenario B (the size stays A's)
    through rcInit on the same controller, as I265e::reset does.  Prints the
    H line of A, 'R' + B's 16 fields (size of A) before the IDR picture where
    the change applies, then G lines as --h265."""
    import random
    import zlib
    seed, n = (int(args[0]), int(args[1])) if len(args) > 1 else (0x208, 12)
    rnd = random.Random(seed)
    pool = SCENARIOS_265 + random_scenarios_265(seed, n)
    for k in range(n):
        a, b = rnd.choice(pool), list(rnd.choice(pool))
        b[1], b[2] = a[1], a[2]
        (mode, w, h, gop, fps, minqp, maxqp, br, fstep, gstep, bias, static, cpos,
         qual, qp0, fluct) = a
        s = SimT30H265(lib, mode=mode, w=w, h=h, gop=gop, fps=(fps, 1), minqp=minqp,
                       maxqp=maxqp, bitrate=br, frm_step=fstep, gop_step=gstep, bias=bias,
                       static_time=static, change_pos=cpos, quality=qual, qp=qp0,
                       fluct=fluct)
        L = s.L
        print('H', ' '.join(str(v) for v in a))
        change = gop * rnd.randint(1, 3)
        frames = change + 2 * b[3] + rnd.randint(1, b[3])
        g, f0 = gop, 0
        for f in range(frames):
            if f == change:
                print('R', ' '.join(str(v) for v in b))
                s.reconf(b[0], b[3], (b[4], 1), b[5], b[6], b[7], b[8], b[9], b[10], b[11],
                         b[12], b[13], b[14], b[15])
                g, f0 = b[3], f
            idr = (f - f0) % g == 0
            qp = s.start(idr)
            out = [qp]
            size = picture_bytes(f, qp, idr, w * h, k % 2)
            regs = list(statistics(f)[:19])
            while s.end(size, regs) == 1:
                out.append(s.qp())
                size = max(size // 2, 20)
            blk = bytearray(L.rd(s.BLK, 0x1204))
            blk[0xb4:0xb8] = bytes(4)
            mi = L.rd(s.MI, L.r32(s.E + 0x90))
            print('G', int(idr), '%08x' % zlib.crc32(bytes(blk)), '%08x' % zlib.crc32(mi),
                  ' '.join(str(v) for v in out))


if __name__ == '__main__':
    main()
