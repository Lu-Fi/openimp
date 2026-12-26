#!/usr/bin/env python3
"""Where the vendor OSD puts a region with offPos / scalex / scaley (#2441, development aid).

Runs the OSD group update of a vendor libimp.a (object osd.c.o, linked alone
with empty stubs) under the unicorn CPU emulator on random regions and group
attributes and prints one line per case: the inputs and what the vendor hands
to the IPU / drawbox driver or draws into the frame.  tests/t23/osd_place_test.c
draws every case with OpenIMP.  Nothing from the vendor library is copied; it
is read from the path you pass.

    tools/osd_place_oracle.py TOOLPREFIX LIBIMP.A {t23|t32|t33|t40|t41} SEED COUNT
    tools/osd_place_oracle.py TOOLPREFIX LIBIMP.A {t20|t21|t23|t30|t31|t32|t33|t40|t41} SEED COUNT edge
    tools/osd_place_oracle.py TOOLPREFIX LIBIMP.A {t23|t32|t33|t40|t41} SEED COUNT line

`edge` (#2447): covers and pictures with plain group attributes whose corners
are past the frame edges or swapped (T10 3.12.0 has the osd.c.o of T20).
`line` (#2448): horizontal / vertical lines and slashes with plain group
attributes and a line.p0 / linelength that do not belong to the rectangle:
KIND x0 y0 x1 y1 line.p0.x line.p0.y linelength 0 = RESULT

Line: KIND x0 y0 x1 y1 offx offy sx sy = RESULT   (sx / sy as float bits)
  KIND    IMPOsdRgnType: 1 / 2 horizontal / vertical line, 3 rectangle, 4 four
          corners, 5 bitmap, 6 cover, 7 picture, 9 slash; line width 1
          (T20 / T21 / T30 / T31: 4 cover, 5 picture)
  RESULT  I x y w h        one /dev/ipu job (position, size)
          D x y w h        one drawbox job (T40 / T41; the line length as w / h)
          P x0 y0 x1 y1 n  drawn into the frame: bounding box, pixels
          -                nothing
"""
import os
import random
import struct
import subprocess
import sys
import tempfile

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_MIPS, UC_MODE_MIPS32, UC_MODE_LITTLE_ENDIAN, UC_HOOK_CODE
from unicorn.mips_const import (UC_CPU_MIPS32_74KF, UC_MIPS_REG_A0, UC_MIPS_REG_A1, UC_MIPS_REG_A2,
                                UC_MIPS_REG_CP0_STATUS, UC_MIPS_REG_GP, UC_MIPS_REG_RA, UC_MIPS_REG_SP)

W, H = 320, 256
OSD, NODE, CTX, FRAME, SELF, STACK, VIRT, PIC, END = (0x1000000, 0x1800000, 0x1810000, 0x1820000, 0x1830000,
                                                      0x1a00000, 0x1b00000, 0x1c00000, 0x1f00000)
# per library: group list pointer, 'started' flag, flag of the whole OSD, first
# region attribute (all from the group update), chip type
SOC = {
    't20': dict(fn='osd_update', lst=0x6844, on=0x684c, en=None, rgn=0x1a084, cpu=0),
    't21': dict(fn='osd_update', lst=0x6844, on=0x684c, en=None, rgn=0x1a084, cpu=0),
    't30': dict(fn='osd_update', lst=0x6844, on=0x684c, en=None, rgn=0x1a084, cpu=0),
    't31': dict(fn='osd_process', lst=0x9044, on=0x904c, en=None, rgn=0x24094, cpu=0),
    't23': dict(fn='osd_update', lst=0x9050, on=0x9058, en=None, rgn=0x4c + 0x510b8, cpu=0),
    't32': dict(fn='osd_update', lst=0x245c, on=0x2464, en=0x245e0, rgn=0x58 + 0x1b124, cpu=0),
    't33': dict(fn='osd_update', lst=0x245c, on=0x2464, en=0x245b0, rgn=0x58 + 0x1b124, cpu=1),
    't40': dict(fn='osd_process', lst=0x9060, on=0x9068, en=0x12c924, rgn=0x5c + 0x36094, cpu=0),
    't41': dict(fn='osd_process', lst=0x9048, on=0x9050, en=None, rgn=0x44 + 0x24064, cpu=0),
}
HELIX = ('t20', 't21', 't30', 't31')      # region attribute without the line points, other type numbers
STUBS = '''void *memset(void *d, int c, unsigned n) { char *p = d; while (n--) *p++ = c; return d; }
void *memcpy(void *d, const void *s, unsigned n) { char *p = d; const char *q = s; while (n--) *p++ = *q++; return d; }
int access(void) { return -1; }
'''


def fbits(f):
    return struct.unpack('<I', struct.pack('<f', f))[0]


def link(pre, lib, tmp, cpu):
    obj, stub, src, elf = (os.path.join(tmp, n) for n in ('osd.o', 'stub.o', 'stub.c', 'osd.elf'))
    with open(obj, 'wb') as f:
        subprocess.run(['ar', 'p', lib, 'osd.c.o'], stdout=f, check=True)
    und = subprocess.run([pre + 'nm', '-u', obj], capture_output=True, text=True, check=True).stdout.split()
    with open(src, 'w') as f:
        f.write(STUBS)
        for n in und:
            if n not in ('U', 'memset', 'memcpy', 'access'):
                f.write('int %s(void) { return %d; }\n' % (n, cpu if n == 'system_get_cpu_type' else 0))
    subprocess.run([pre + 'gcc', '-c', '-O1', '-w', '-ffreestanding', '-fno-builtin', '-fno-pic', '-mno-abicalls',
                    '-G0', '-o', stub, src], check=True)
    subprocess.run([pre + 'ld', '-Ttext=0x100000', '-e', '0', '--unresolved-symbols=ignore-all', '--no-warnings',
                    '-o', elf, obj, stub], check=True, stderr=subprocess.DEVNULL)
    return elf


class Osd:
    def __init__(self, soc, elf):
        self.c = SOC[soc]
        self.soc = soc
        uc = self.uc = Uc(UC_ARCH_MIPS, UC_MODE_MIPS32 + UC_MODE_LITTLE_ENDIAN)
        uc.ctl_set_cpu_model(UC_CPU_MIPS32_74KF)
        uc.mem_map(0, 0x2000000)
        self.sym = {}
        with open(elf, 'rb') as f:
            e = ELFFile(f)
            for s in e.iter_segments():
                if s['p_type'] == 'PT_LOAD':
                    uc.mem_write(s['p_vaddr'], s.data())
            for s in e.get_section_by_name('.symtab').iter_symbols():
                self.sym[s.name] = s['st_value']
        uc.mem_write(PIC, b'\xaa' * (W * H))
        self.log = []
        for n in ('ipu_osd', 'dbox_osd'):
            if n in self.sym:
                a = self.sym[n]
                uc.hook_add(UC_HOOK_CODE, self.stub, user_data=n, begin=a, end=a)

    def w32(self, a, *v):
        self.uc.mem_write(a, struct.pack('<%dI' % len(v), *[x & 0xffffffff for x in v]))

    def words(self, a, n):
        return struct.unpack('<%di' % n, self.uc.mem_read(a, n * 4))

    def stub(self, uc, addr, size, n):
        if n == 'ipu_osd':
            per = {'t32': 11, 't33': 11, 't20': 7, 't21': 7, 't30': 7, 't31': 9}.get(self.soc, 8)
            p = self.words(uc.reg_read(UC_MIPS_REG_A0), 7 + 4 * per)
            # cmd, bg w / h / fmt / phys / virt, mask colour (T31: in the channel),
            # then the channels: fmt, alpha, x, y, w, h, phys, virt
            x = 8 if self.soc == 't31' else 9
            if p[0]:                # T23 sends an empty job for a dropped region
                assert p[0] == 1, p
                self.log.append(('I',) + p[x:x + 4])
        elif n == 'dbox_osd':
            p = self.words(uc.reg_read(UC_MIPS_REG_A0), 14)
            self.log.append(('D',) + p[5:9])

    def run(self, kind, x0, y0, x1, y1, ox, oy, sx, sy, line=None):
        uc, c = self.uc, self.c
        uc.mem_write(OSD, bytes(0x4000) if c['lst'] < 0x4000 else bytes(0xa000))
        self.w32(OSD + c['lst'], NODE)
        self.w32(OSD + c['on'], 1)
        if c['en']:
            self.w32(OSD + c['en'], 1)
        # node: handle, state, group attribute (9 words), links
        self.w32(NODE, 0, 1, 1, ox, oy, sx, sy, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
        r = OSD + c['rgn']
        uc.mem_write(r, bytes(0x80))
        fmt = 0x11 if kind in (6, 7) else 8
        self.w32(r, kind, x0, y0, x1, y1, x0, y0)
        if self.soc in HELIX:
            self.w32(r + 20, 0x11, PIC if kind == 5 else 0xffffffff)
        elif kind in (5, 7):
            self.w32(r + 28, fmt, PIC)
        else:
            ln = x1 - x0 + 1 if kind == 1 else y1 - y0 + 1
            self.w32(r + 28, fmt, 0xffffffff, 1, ln, 0)
            if line:
                self.w32(r + 20, line[0], line[1], fmt, 0xffffffff, 1, line[2], 0)
        uc.mem_write(FRAME, bytes(0x400))
        self.w32(FRAME + 8, W, H, 0)
        self.w32(FRAME + 0x18, VIRT, VIRT)
        uc.mem_write(VIRT, bytes(W * H * 3 // 2))
        self.w32(CTX, OSD, SELF, 0)
        uc.mem_write(SELF, bytes(0x100))
        self.log = []
        # CU1; FR as the library was built: 0 = o32 fp32, 1 = the 64-bit FPU of T40 / T41
        st = uc.reg_read(UC_MIPS_REG_CP0_STATUS) & ~0x04000000
        uc.reg_write(UC_MIPS_REG_CP0_STATUS, st | (0x24000000 if self.soc in ('t40', 't41') else 0x20000000))
        uc.reg_write(UC_MIPS_REG_SP, STACK)
        uc.reg_write(UC_MIPS_REG_GP, self.sym.get('_gp', 0))
        uc.reg_write(UC_MIPS_REG_RA, END)
        uc.reg_write(UC_MIPS_REG_A0, CTX)
        uc.reg_write(UC_MIPS_REG_A1, FRAME)
        uc.reg_write(UC_MIPS_REG_A2, 0)
        uc.emu_start(self.sym[c['fn']], END, count=200000000)
        if self.log:
            assert len(self.log) == 1, self.log
            k = self.log[0]
            return '%s %d %d %d %d' % k
        y = uc.mem_read(VIRT, W * H)
        px = [i for i in range(W * H) if y[i]]
        if not px:
            return '-'
        xs, ys = [i % W for i in px], [i // W for i in px]
        return 'P %d %d %d %d %d' % (min(xs), min(ys), max(xs), max(ys), len(px))


def edge(osd, soc, rnd, count):
    """covers and pictures over the frame edges, corners in any order"""
    def pair(n):
        v = [rnd.choice((0, 1, n - 2, n - 1, n, n + 1, rnd.randrange(0, n), rnd.randrange(0, n),
                         rnd.randrange(-40, n + 40))) for _ in range(2)]
        if v[0] == v[1]:
            v[1] += rnd.choice((-7, 0, 5))
        return v
    for i in range(count):
        k = ((4, 5) if soc in HELIX else (6, 6) if soc == 't33' else (6, 7))[i & 1]
        (x0, x1), (y0, y1) = pair(W), pair(H)
        if i & 2:
            x0, x1, y0, y1 = min(x0, x1), max(x0, x1), min(y0, y1), max(y0, y1)
        a = (k, x0, y0, x1, y1, 0, 0, 0, 0)
        print('%d %d %d %d %d %d %d %08x %08x = %s' % (a + (osd.run(*a),)))


def lines(osd, rnd, count):
    for i in range(count):
        k = (1, 2, 9)[i % 3]
        x0, y0 = rnd.randrange(0, W), rnd.randrange(0, H)
        x1, y1 = rnd.randrange(0, W), rnd.randrange(0, H)
        if i % 7:                   # else a horizontal / vertical type with a sloping rectangle
            x1, y1 = (x1, y0) if k == 1 else (x0, y1) if k == 2 else (x1, y1)
        a, line = (k, x0, y0, x1, y1), (rnd.randrange(0, W // 2), rnd.randrange(0, H // 2), rnd.randrange(2, 120))
        print('%d %d %d %d %d %d %d %x 0 = %s' % (a + line + (osd.run(*a, 0, 0, fbits(1.0), fbits(1.0), line=line),)))


def main():
    pre, lib, soc, seed, count = sys.argv[1:4] + [int(v) for v in sys.argv[4:6]]
    rnd = random.Random('%s-%d' % (soc, seed))
    with tempfile.TemporaryDirectory() as tmp:
        osd = Osd(soc, link(pre, lib, tmp, SOC[soc]['cpu']))
    if sys.argv[6:] == ['edge']:
        print('# tools/osd_place_oracle.py %s %d %d edge, frame %dx%d' % (soc, seed, count, W, H))
        edge(osd, soc, rnd, count)
        return
    if sys.argv[6:] == ['line']:
        print('# tools/osd_place_oracle.py %s %d %d line, frame %dx%d' % (soc, seed, count, W, H))
        lines(osd, rnd, count)
        return
    kinds = {'t23': (1, 2, 3, 5, 6, 7, 9), 't32': (1, 2, 3, 5, 6, 7, 9), 't33': (1, 2, 3, 9)}.get(
        soc, (1, 2, 3, 4, 5, 6, 7, 9))
    print('# tools/osd_place_oracle.py %s %d %d, frame %dx%d' % (soc, seed, count, W, H))
    for i in range(count):
        k = kinds[i % len(kinds)]
        x0, y0 = rnd.randrange(0, W - 2), rnd.randrange(0, H - 2)
        x1, y1 = rnd.randrange(x0 + 1, W), rnd.randrange(y0 + 1, H)
        if k == 1:
            y1 = y0
        elif k == 2:
            x1 = x0
        ox = rnd.choice((0, 1, -1, rnd.randrange(-W, W), rnd.randrange(-40, 40)))
        oy = rnd.choice((0, 1, -1, rnd.randrange(-H, H), rnd.randrange(-40, 40)))
        pick = [1.0, 1.0, 0.5, 0.25, 2.0, 1.5, 0.37, 0.75, rnd.uniform(0.01, 4.0)]
        # scale 0: 1.0 inside the vendor, except in its slash / T23-type line drawer
        if k in (4, 5, 6, 7) or (k == 3 and soc in ('t40', 't41')):
            pick.append(0.0)
        a = (k, x0, y0, x1, y1, ox, oy, fbits(rnd.choice(pick)), fbits(rnd.choice(pick)))
        print('%d %d %d %d %d %d %d %08x %08x = %s' % (a + (osd.run(*a),)))


if __name__ == '__main__':
    main()
