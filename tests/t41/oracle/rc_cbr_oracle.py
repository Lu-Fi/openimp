#!/usr/bin/env python3
"""Regenerate traces/rc_cbr_40.trc from the vendor T41 libimp (#2384).

Runs the vendor CBR software rate controller (I1Oi constructor, setParam
oIIo, then per picture getPictureQP iIIo, lOlI, model update o0OI and the
selector o1II, in the order of UpdateRateCtrl in ChannelMngr.c.o) under
unicorn with the 40 completions of rate_control_test.c and writes the raw
440-byte controller object after every picture.  Nothing of OpenIMP runs
here.  rate_control_test.c derives its expected hashes from this file.

usage: rc_cbr_oracle.py <vendor T41 libimp.so> [--check]
  default: write the trace; --check: compare with the file in the repository
Needs python3 with unicorn and pyelftools, and readelf.
"""
import hashlib
import os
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


def run(path):
    lib = T41(path)
    # rate control parameters as the CBR branch of the encoder glue sets them:
    # eRCMode CONST_BITRATE, delays in 90 kHz ticks, frame rate, clock ratio,
    # target and maximum bit rate, initial QP, min / max QP per picture type,
    # IP and PB delta automatic, eRcOptions SCN_CHG_RES
    rc = bytearray(96)
    struct.pack_into('<III', rc, 0, 1, 216000, 270000)
    struct.pack_into('<HHII', rc, 12, 25, 1000, 8000000, 8000000)
    struct.pack_into('<h', rc, 28, 34)
    struct.pack_into('<3h3h', rc, 30, 34, 34, 34, 51, 51, 51)
    struct.pack_into('<hh', rc, 42, -1, -1)
    struct.pack_into('<I', rc, 52, 1)
    gop = bytearray(32)
    struct.pack_into('<IH', gop, 0, 2, 50)      # default GOP, length 50

    ctx = lib.callv(lib.syms['I1Oi'], lib.allocator, 0, 0)
    vt = [lib.r32(ctx + 4 * i) for i in range(6)]
    lib.callv(vt[1], ctx, lib.new(96, bytes(rc)), lib.new(32, bytes(gop)))
    states = [lib.rd(ctx, STATE)]
    qp_out, filler = lib.new(16), lib.new(16)
    for bits, field_20, field_1c, is_idr in fixtures():
        pic = bytearray(64)
        # +4 flags: 1 = IDR, 2 = used as reference; +16 type: 2 = I, 1 = P
        struct.pack_into('<I', pic, 4, 3 if is_idr else 2)
        struct.pack_into('<I', pic, 16, 2 if is_idr else 1)
        pic = lib.new(64, bytes(pic))
        lib.callv(vt[5], ctx, pic, qp_out)
        # 100 blocks, so that the block counters are the percentages (oOIo)
        stats = bytearray(128)
        struct.pack_into('<3I', stats, 28, field_1c, field_20, 100)
        stats[60:62] = lib.rd(qp_out, 2)        # coded at the QP it asked for
        stats = lib.new(128, bytes(stats))
        lib.w32(filler, 0)
        lib.callv(vt[2], ctx, stats, bits, 0, filler)
        lib.callv(vt[3], ctx, pic, stats, bits, filler)
        lib.callv(vt[4], ctx, pic, stats, bits, 0, 0)
        states.append(lib.rd(ctx, STATE))
    return states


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
    if '--check' in sys.argv:
        same = open(TRACE, encoding='ascii').read() == out
        print('%s: %s' % (MD5[md5], 'trace identical' if same else 'DIFFERENT'))
        sys.exit(0 if same else 1)
    os.makedirs(os.path.dirname(TRACE), exist_ok=True)
    with open(TRACE, 'w', encoding='ascii') as f:
        f.write(out)


if __name__ == '__main__':
    main()
