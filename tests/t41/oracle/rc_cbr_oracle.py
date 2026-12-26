#!/usr/bin/env python3
"""Regenerate traces/rc_cbr_40.trc (#2384) and traces/rc_cbr_gop1.trc (#2417)
from the vendor T41 libimp.

Runs the vendor CBR software rate controller (I1Oi constructor, setParam
oIIo, then per picture getPictureQP iIIo, lOlI, model update o0OI and the
selector o1II, in the order of UpdateRateCtrl in ChannelMngr.c.o) under
unicorn with the 40 completions of rate_control_test.c and writes the raw
440-byte controller object after every picture.  Nothing of OpenIMP runs
here.  rate_control_test.c derives its expected hashes from this file.

rc_cbr_gop1.trc holds CBR channels of GOP length 1 (every picture an IDR):
per picture the inputs, the QP the vendor asks for and the controller fields
the GOP 1 path keeps.

usage: rc_cbr_oracle.py <vendor T41 libimp.so> [--check]
  default: write the traces; --check: compare with the files in the repository
Needs python3 with unicorn and pyelftools, and readelf.
"""
import hashlib
import os
import random
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../../tools/t31_rc_emu'))
import emu  # noqa: E402
from unicorn import UC_HOOK_CODE  # noqa: E402
from unicorn.mips_const import (UC_MIPS_REG_PC, UC_MIPS_REG_RA,  # noqa: E402
                                UC_MIPS_REG_SP, UC_MIPS_REG_T9,
                                UC_MIPS_REG_V0)

TRACE = os.path.join(HERE, '../traces/rc_cbr_40.trc')
TRACE_GOP1 = os.path.join(HERE, '../traces/rc_cbr_gop1.trc')
TEST = os.path.join(HERE, '../rate_control_test.c')
MD5 = {'db7c16e02f87d0f5a088c24ce0739171': 'libimp T41 1.2.6 uclibc 7.2.0',
       '1f0da1f794c673d11532b42a166d1723': 'libimp T41 1.2.5 uclibc'}
STATE = 440


class T41(emu.Lib):
    def __init__(self, path):
        super().__init__(path)
        # allocator object: vtable 4 = alloc(self, size), 12 = map(self, handle)
        self.stub = 0x70080000
        self.uc.mem_write(self.stub, b'\x08\x00\xe0\x03\x00\x00\x00\x00' * 4)
        self.uc.hook_add(UC_HOOK_CODE, self._alloc, begin=self.stub,
                         end=self.stub + 31)
        self.allocator = self.stub + 0x100
        self.w32(self.allocator, self.allocator + 16)
        for i in range(4):
            self.w32(self.allocator + 16 + 4 * i, self.stub + 8 * i)

    def _stub(self, uc, addr, size, user):
        name = self.stubs.get(addr, '?')
        if name not in ('memset', 'memcpy'):
            raise RuntimeError('unexpected import ' + name)
        super()._stub(uc, addr, size, user)

    def _alloc(self, uc, addr, _size, _user):
        slot = (addr - self.stub) // 8
        arg = uc.reg_read(emu.A[1])
        if slot == 1:
            ret = self.new(arg)
        elif slot == 3:
            ret = arg
        else:
            raise RuntimeError('unexpected allocator call %d' % slot)
        uc.reg_write(UC_MIPS_REG_V0, ret)
        uc.reg_write(UC_MIPS_REG_PC, uc.reg_read(UC_MIPS_REG_RA))

    def new(self, size, data=b''):
        addr = self.brk
        self.brk += (size + 15) & ~15
        self.wr(addr, data + bytes(size - len(data)))
        return addr

    def callv(self, fn, *args):
        """o32 call, arguments 5.. on the stack"""
        uc = self.uc
        sp = emu.STACK - 0x100
        for i, value in enumerate(args[4:]):
            self.w32(sp + 16 + 4 * i, value)
        for reg, value in zip(emu.A, args[:4]):
            uc.reg_write(reg, value & 0xffffffff)
        uc.reg_write(UC_MIPS_REG_SP, sp)
        uc.reg_write(UC_MIPS_REG_T9, fn)
        uc.reg_write(UC_MIPS_REG_RA, emu.END)
        uc.emu_start(fn, emu.END, count=5_000_000)
        if uc.reg_read(UC_MIPS_REG_PC) != emu.END:
            raise RuntimeError('no return from %x' % fn)
        return uc.reg_read(UC_MIPS_REG_V0)


def fixtures():
    """(bits, field_20, field_1c, is_idr) of rate_control_test.c; the hashes
    behind them are not read"""
    text = open(TEST, encoding='ascii').read()
    text = text[text.index('test_oem_full_trace_controller(void)'):]
    text = text[text.index('fixtures[] = {'):]
    text = text[:text.index('};')]
    rows = re.findall(r'\{ (\d+)u, (\d+)u, (\d+)u, ([01]), 0x', text)
    assert len(rows) == 40
    return [tuple(int(v) for v in row) for row in rows]


def controller(lib, rate, options=1, gop_length=50, fps=(25, 1000), qp=34,
               bounds=(34, 51, 34, 51)):
    """new vendor controller, set up as the CBR branch of the encoder glue
    does it: eRCMode CONST_BITRATE, delays in 90 kHz ticks, frame rate, clock
    ratio, target and maximum bit rate, initial QP, min / max QP per picture
    type (P and I; B as P), IP and PB delta automatic, eRcOptions"""
    min_p, max_p, min_i, max_i = bounds
    rc = bytearray(96)
    struct.pack_into('<III', rc, 0, 1, 216000, 270000)
    struct.pack_into('<HHII', rc, 12, fps[0], fps[1], rate, rate)
    struct.pack_into('<h', rc, 28, qp)
    struct.pack_into('<3h3h', rc, 30, min_p, min_p, min_i, max_p, max_p, max_i)
    struct.pack_into('<hh', rc, 42, -1, -1)
    struct.pack_into('<I', rc, 52, options)
    gop = bytearray(32)
    struct.pack_into('<IH', gop, 0, 2, gop_length)      # default GOP
    ctx = lib.callv(lib.syms['I1Oi'], lib.allocator, 0, 0)
    vt = [lib.r32(ctx + 4 * i) for i in range(6)]
    lib.callv(vt[1], ctx, lib.new(96, bytes(rc)), lib.new(32, bytes(gop)))
    return ctx, vt


def picture(lib, ctx, vt, bits, field_20, field_1c, is_idr, field_14=0):
    """one picture; bits may be a function of the QP the controller asks for,
    field_20 / 1c / 14 are the percentages the controller will see.
    Returns (bits, QP)"""
    pic = bytearray(64)
    # +4 flags: 1 = IDR, 2 = used as reference; +16 type: 2 = I, 1 = P
    struct.pack_into('<I', pic, 4, 3 if is_idr else 2)
    struct.pack_into('<I', pic, 16, 2 if is_idr else 1)
    pic = lib.new(64, bytes(pic))
    qp_out, filler = lib.new(16), lib.new(16)
    lib.callv(vt[5], ctx, pic, qp_out)
    coded = lib.rd(qp_out, 2)       # coded at the QP it asked for
    qp = struct.unpack('<h', coded)[0]
    if callable(bits):
        bits = bits(qp)
    # 100 blocks, so that the block counters are the percentages (oOIo)
    stats = bytearray(128)
    struct.pack_into('<I', stats, 20, bits * field_14 // 100)
    struct.pack_into('<3I', stats, 28, field_1c, field_20, 100)
    stats[60:62] = coded
    stats = lib.new(128, bytes(stats))
    lib.callv(vt[2], ctx, stats, bits, 0, filler)
    lib.callv(vt[3], ctx, pic, stats, bits, filler)
    # UpdateRateCtrl hands the filler size (at least 8 bytes) on in bits
    size = struct.unpack('<i', lib.rd(filler, 4))[0]
    lib.callv(vt[4], ctx, pic, stats, bits, 0,
              max(size, 8) * 8 if size > 0 else 0)
    return bits, qp


def run(path):
    lib = T41(path)
    ctx, vt = controller(lib, 8000000)
    states = [lib.rd(ctx, STATE)]
    for fixture in fixtures():
        picture(lib, ctx, vt, *fixture)
        states.append(lib.rd(ctx, STATE))
    return states


# GOP length 1 (#2417): rate, fps numerator / denominator (reduced), eRcOptions,
# initial QP, (min P, max P, min I, max I), pictures.  A picture source is one
# of the functions below.
def encoder(shape):
    """bits like an encoder: complexity / 2^(QP/6), complexity from shape"""
    def source(i, rnd, budget):
        level = shape(i, rnd)
        return lambda qp: max(1, int(budget * level * 2 ** ((34 - qp) / 6)))
    return source


def fixed(shape):
    """bits that do not follow the QP, relative to the budget per picture"""
    return lambda i, rnd, budget: max(1, min(int(budget * shape(i, rnd)),
                                             0x1fffffff))


STEADY = encoder(lambda i, rnd: 1.0)
NOISY = encoder(lambda i, rnd: rnd.uniform(0.3, 3.0))
SCENES = encoder(lambda i, rnd: (0.2, 6.0, 1.0)[i // 13 % 3])
HUGE = fixed(lambda i, rnd: 40.0 if i < 20 else 0.01)
TINY = fixed(lambda i, rnd: 0.0)
FLIP = fixed(lambda i, rnd: (30.0, 0.0)[i % 2])
RANDOM = fixed(lambda i, rnd: rnd.choice((0.001, 0.1, 0.5, 0.9, 1.0, 1.1, 2.0,
                                          5.0, 20.0)))
WIDE = (10, 48, 10, 48)
GOP1 = [
    # name, rate, fps, options, QP, bounds, source, pictures
    ('steady-1fps', 500000, (1, 1), 1, 30, WIDE, STEADY, 60),
    ('noisy-1fps', 2000000, (1, 1), 1, 30, WIDE, NOISY, 60),
    ('scenes-25fps', 8000000, (25, 1), 1, 34, WIDE, SCENES, 80),
    ('noisy-30fps', 20000000, (30, 1), 1, 26, (15, 48, 15, 48), NOISY, 60),
    ('noisy-7.5fps', 4000000, (15, 2), 1, 34, WIDE, NOISY, 60),
    ('steady-1of2', 300000, (1, 2), 1, 38, WIDE, STEADY, 40),
    ('noisy-15fps-low', 64000, (15, 1), 1, 45, (20, 51, 20, 51), NOISY, 60),
    ('huge', 1000000, (25, 1), 1, 30, (0, 51, 0, 51), HUGE, 80),
    ('tiny', 1000000, (25, 1), 1, 30, (0, 51, 0, 51), TINY, 60),
    ('flip', 1000000, (10, 1), 1, 30, (0, 51, 0, 51), FLIP, 60),
    ('random', 3000000, (12, 1), 1, 30, (0, 51, 0, 51), RANDOM, 80),
    ('random-1fps', 100000, (1, 1), 1, 30, (0, 51, 0, 51), RANDOM, 60),
    ('i-window', 2000000, (25, 1), 1, 30, (15, 48, 25, 40), SCENES, 60),
    ('min-is-max', 2000000, (25, 1), 1, 30, (35, 35, 35, 35), NOISY, 20),
    ('max-rate', 200000000, (60, 1), 1, 20, (0, 51, 0, 51), NOISY, 40),
    ('options-0', 2000000, (25, 1), 0, 30, WIDE, SCENES, 60),
    ('options-static', 2000000, (25, 1), 5, 30, WIDE, NOISY, 60),
    ('options-sc-prevent', 2000000, (25, 1), 17, 30, WIDE, RANDOM, 60),
]


def run_gop1(path, cases=None):
    """list of the case tuples and, per picture, (bits, field_20, field_1c,
    field_14, QP, controller object)"""
    out = []
    lib = T41(path)
    for index, case in enumerate(cases or GOP1):
        _, rate, (num, den), options, qp, bounds, source, count = case
        rnd = random.Random(2417 + index)
        # uFrameRate = reduced numerator, uClkRatio = denominator * 1000
        ctx, vt = controller(lib, rate, options, 1, (num, den * 1000), qp,
                             bounds)
        out.append(case)
        for i in range(count):
            bits = source(i, rnd, rate * den / num)
            fields = (rnd.choice((0, 0, 0, 20, 90, 96, 100)),
                      rnd.choice((100, 100, 100, 80, 29, 0)),)
            field_14 = rnd.choice((0, 0, 80))
            bits, qp = picture(lib, ctx, vt, bits, *fields, 1, field_14)
            out.append((bits,) + fields + (field_14, qp, lib.rd(ctx, STATE)))
    return out


def gop1_trace(path):
    out = ['# vendor T41 CBR rate controller, GOP length 1, written by',
           '# tests/t41/oracle/rc_cbr_oracle.py',
           '# case: name rate fps_num fps_den eRcOptions iInitialQP'
           ' min_p max_p min_i max_i pictures',
           '# picture: bits field_20% field_1c% field_14% QP | after it:'
           ' running QP (+120),',
           '# I model QP (+324) and scale (+360), history +184 +188 +192,'
           ' target +228']
    for row in run_gop1(path):
        if len(row) == 8:
            name, rate, fps, options, qp, bounds, _, count = row
            out.append('case %s %s' % (name, ' '.join('%d' % v for v in (
                (rate,) + fps + (options, qp) + bounds + (count,)))))
            continue
        state = row[5]
        word = [struct.unpack_from('<I', state, a)[0]
                for a in (324, 360, 184, 188, 192, 228)]
        running = struct.unpack_from('<h', state, 120)[0]
        out.append(' '.join('%d' % v for v in
                            row[:5] + (running,) + tuple(word)))
    return '\n'.join(out) + '\n'


def main():
    args = [a for a in sys.argv[1:] if a != '--check']
    if len(args) != 1:
        sys.exit(__doc__)
    md5 = hashlib.md5(open(args[0], 'rb').read()).hexdigest()
    if md5 not in MD5:
        sys.exit('not a known vendor library: md5 ' + md5)
    out = ['# vendor T41 CBR controller object (440 bytes from +40, hex words)',
           '# after setParam and after each of the 40 pictures;',
           '# written by tests/t41/oracle/rc_cbr_oracle.py']
    for state in run(args[0]):
        # +0..+36 are function pointers
        words = struct.unpack_from('<%dI' % ((STATE - 40) // 4), state, 40)
        out.append(' '.join('%x' % w for w in words))
    out = '\n'.join(out) + '\n'
    failed = 0
    for name, text in ((TRACE, out), (TRACE_GOP1, gop1_trace(args[0]))):
        if '--check' not in sys.argv:
            with open(name, 'w', encoding='ascii') as f:
                f.write(text)
            continue
        same = open(name, encoding='ascii').read() == text
        failed += not same
        print('%s: %s %s' % (MD5[md5], os.path.basename(name),
                             'identical' if same else 'DIFFERENT'))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
