#!/usr/bin/env python3
"""Regenerate traces/scaling_vendor.txt: CRC-32 of the hardware scaling-list
tables the vendor libraries make (#2413, review E1a-44 / E1a-46).

Runs AL_<codec>_GenerateHwScalingList and AL_<codec>_WriteEncHwScalingList of
the vendor libimp.so under unicorn.  Lists: "default" = the H.264 / H.265
default lists in the block t40_ep1.c hands over (the list values are read from
that file), "random" = bytes 1..255 of random_block() below, which
scaling_vendor_test.c makes the same way.  No OpenIMP table code runs here.

usage: scaling_oracle.py <T31 libimp.so> <T40 libimp.so> <T41 libimp.so>
                         [--check]
Needs python3 with unicorn and pyelftools, and readelf.
"""
import hashlib
import os
import re
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../../tools/t31_rc_emu'))
import emu  # noqa: E402
from unicorn.mips_const import (UC_MIPS_REG_PC, UC_MIPS_REG_RA,  # noqa: E402
                                UC_MIPS_REG_SP, UC_MIPS_REG_T9)

OUT = os.path.join(HERE, '../traces/scaling_vendor.txt')
EP1 = os.path.join(HERE, '../../../src/t40/t40_ep1.c')
SOCS = ('t31', 't40', 't41')
MD5 = {'t31': {'6ba997693eb23c0d5e6a5fc14b56a818': '1.1.6 uclibc'},
       't40': {'7f00f86192011fa6505b4afbe65f1ba0': '1.3.1 uclibc'},
       't41': {'db7c16e02f87d0f5a088c24ce0739171': '1.2.6 uclibc'}}
SIZE = {'avc': 0x15e0, 'hevc': 0x6200}


def random_block():
    """0x600 bytes 1..255, the same generator as in scaling_vendor_test.c"""
    x = 2413
    out = bytearray()
    for _ in range(0x600):
        x = (x * 1103515245 + 12345) & 0xffffffff
        out.append((x >> 16) % 255 + 1)
    return bytes(out)


def array(name):
    text = open(EP1, encoding='ascii').read()
    text = re.search(r'%s\[0x[0-9a-f]+\] = \{([^}]*)\}' % name, text).group(1)
    return bytes(int(v, 0) for v in text.replace(',', ' ').split())


def default_block(codec):
    block = bytearray(0x600)
    if codec == 'avc':
        big = array('avc_default_scaling_8x8')
        small = array('avc_default_scaling_4x4')
        block[0x1bc:0x1fc] = big[:0x40]
        block[0x27c:0x2bc] = big[0x40:]
        for i in range(6):
            block[0x3c + i * 0x40:0x4c + i * 0x40] = \
                small[:16] if i < 3 else small[16:]
        return bytes(block)
    big = array('hevc_default_scaling_8x8')
    for matrix in range(6):
        block[0x3c + matrix * 0x40:0x4c + matrix * 0x40] = bytes([16]) * 16
        for size in (1, 2, 3):
            if size == 3 and matrix not in (0, 3):
                continue
            at = 0x3c + (size * 6 + matrix) * 0x40
            block[at:at + 0x40] = big[:0x40] if matrix < 3 else big[0x40:]
        block[0x30 + matrix] = 16
    block[0x36] = block[0x39] = 16
    return bytes(block)


def call(lib, name, *args):
    uc = lib.uc
    for reg, value in zip(emu.A, args):
        uc.reg_write(reg, value)
    uc.reg_write(UC_MIPS_REG_SP, emu.STACK - 0x100)
    uc.reg_write(UC_MIPS_REG_T9, lib.syms[name])
    uc.reg_write(UC_MIPS_REG_RA, emu.END)
    uc.emu_start(lib.syms[name], emu.END, count=20_000_000)
    if uc.reg_read(UC_MIPS_REG_PC) != emu.END:
        raise RuntimeError('no return from ' + name)


def table(lib, soc, codec, block):
    lists, scratch, out = (lib.brk + i * 0x10000 for i in range(3))
    lib.wr(lists, block)
    lib.wr(scratch, bytes(0x8000))
    lib.wr(out, b'\x5a' * 0x8000)
    name = codec.upper()
    generate = 'AL_%s_GenerateHwScalingList' % name
    write = 'AL_%s_WriteEncHwScalingList' % name
    if (soc, codec) == ('t41', 'avc'):      # chroma mode 1 = 4:2:0
        call(lib, generate, lists, 1, scratch)
        call(lib, write, lists, scratch, 1, out)
    else:
        call(lib, generate, lists, scratch)
        call(lib, write, lists, scratch, out)
    data = lib.rd(out, 0x8000)
    if data[SIZE[codec]:] != b'\x5a' * (0x8000 - SIZE[codec]):
        raise RuntimeError('%s %s writes past its table' % (soc, codec))
    return zlib.crc32(data[:SIZE[codec]])


def main():
    args = [a for a in sys.argv[1:] if a != '--check']
    if len(args) != 3:
        sys.exit(__doc__)
    out = ['# SoC codec lists CRC-32 of the vendor table, written by',
           '# tests/t41/oracle/scaling_oracle.py']
    for soc, path in zip(SOCS, args):
        md5 = hashlib.md5(open(path, 'rb').read()).hexdigest()
        if md5 not in MD5.get(soc, {}):
            sys.exit('%s: not a known vendor library: md5 %s' % (soc, md5))
        lib = emu.Lib(path)
        for codec in ('avc', 'hevc'):
            for kind, block in (('default', default_block(codec)),
                                ('random', random_block())):
                out.append('%s %s %s %08x' % (soc, codec, kind, table(
                    lib, soc, codec, block)))
    out = '\n'.join(out) + '\n'
    if '--check' in sys.argv:
        same = open(OUT, encoding='ascii').read() == out
        print('identical' if same else 'DIFFERENT')
        sys.exit(0 if same else 1)
    with open(OUT, 'w', encoding='ascii') as f:
        f.write(out)


if __name__ == '__main__':
    main()
