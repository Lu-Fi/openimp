#!/usr/bin/env python3
"""pinrec.py SCRIPT ARGS...: pinned call vectors of the vendor T33 / T32 "eprc" controller (#2507).

Runs one scenario script of this directory (rand3.py .. rand6.py: H.264; diff265.py, rand265p.py: H.265)
with the vendor library under unicorn, but writes down every controller entry call instead of comparing it
with a C build (no E33SO needed).  tests/t32/eprc33pin_test.c replays the calls on src/eprc/eprc_t33_*.c:

  S <264|265> <e> <text>          a new controller, all memory zero; e: the controller block's address
  D <region> <offset> <hex>       input bytes that changed since the last call's result (region P: the
                                  encoder's memory at eprc_oracle.HEAP, B: the state block, T: the patched .data words)
  Z <region> <offset> <n>         n input bytes that changed to zero
  C <fn> <P> <B> <T>              the entry call (0 default_set, 1 VIDEO_CFG, 2 FRAME_START, 3 FRAME_END) and the
                                  vendor's memory after it, a 64-bit sum a region (Region.h64)

The scratch area 0x8000..0x10000 of P is left out, as in diff.py.  OUT=<file>: where to write (default stdout).
CALLS=<n>: stop after n calls (the pinned files hold such prefixes, chosen by line coverage).
E33LIB: the vendor 2.2.0 libimp.so (its rate-control objects are byte-identical to the T33 2.0.2.1 ones).
"""
import ctypes
import os
import struct
import sys
from operator import mul

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = open(os.environ['OUT'], 'w') if os.environ.get('OUT') else sys.stdout
CALLS = int(os.environ.get('CALLS', '0'))
SKIP = (0x8000, 0x10000)
TPL = {'264': (0x200c4c, 0x228), '265': (0x2014b4, 4)}      # md_ctrl_set; cnst_pmd_qp_thrd+8


PAGE = 4096
M64 = (1 << 64) - 1


def mults(n):
    """odd 64-bit multipliers, splitmix64 of the word index"""
    r = []
    for i in range(1, n + 1):
        z = i * 0x9e3779b97f4a7c15 & M64
        z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9 & M64
        z = (z ^ z >> 27) * 0x94d049bb133111eb & M64
        r.append((z ^ z >> 31) | 1)
    return r


MUL = mults(0x180000 // 8)


class Region:
    """a region after the last call, with the 64-bit sum of every page (word * multiplier)"""

    def __init__(self, name, size):
        self.name, self.m = name, bytes(size)
        self.sums = [0] * ((size + PAGE - 1) // PAGE)

    def pages(self, new):
        if new != self.m:
            for p in range(len(self.sums)):
                if new[p * PAGE:p * PAGE + PAGE] != self.m[p * PAGE:p * PAGE + PAGE]:
                    yield p

    def emit(self, new):
        """the bytes of @new that differ from the last result, in 8-byte steps"""
        runs = []
        for p in self.pages(new):
            for i in range(p * PAGE, min(p * PAGE + PAGE, len(new)), 8):
                if new[i:i + 8] != self.m[i:i + 8]:
                    if runs and i - runs[-1][1] <= 16:
                        runs[-1][1] = i
                    else:
                        runs.append([i, i])
        for a0, a1 in runs:
            c = new[a0:a1 + 8]
            if any(c):
                OUT.write('D %s %x %s\n' % (self.name, a0, c.hex()))
            else:
                OUT.write('Z %s %x %x\n' % (self.name, a0, len(c)))

    def store(self, new):
        for p in list(self.pages(new)):
            b = new[p * PAGE:p * PAGE + PAGE]
            b += bytes(-len(b) % 8)
            self.sums[p] = sum(map(mul, struct.unpack('<%dQ' % (len(b) // 8), b), MUL[p * PAGE // 8:])) & M64
        self.m = new

    def h64(self):
        return sum(self.sums) & M64


def pin_ret(self, uc, addr, size, _):
    if not self.pending or addr != self.pending[1]:
        return
    name, _ra, before = self.pending
    self.pending = None
    after = self.snap()
    g = sys.modules['__main__'].__dict__
    codec = '264' if 'H264' in name else '265'
    t, tn = TPL[codec][0] - g['GB'], TPL[codec][1]

    def cut(s):
        return (bytes(s[0][:SKIP[0]]) + bytes(SKIP[1] - SKIP[0]) + bytes(s[0][SKIP[1]:]), bytes(s[1]),
                bytes(s[2][t:t + tn]))
    if not hasattr(self, 'pin'):
        ea = g['PB'] + 0x360 if codec == '264' else g['EA']
        OUT.write('S %s %x %s\n' % (codec, ea, ' '.join(sys.argv)))
        self.pin = [Region(r, n) for r, n in zip('PBT', (len(before[0]), len(before[1]), tn))]
    for r, new in zip(self.pin, cut(before)):
        r.emit(new)
    for r, new in zip(self.pin, cut(after)):
        r.store(new)
    OUT.write('C %d %x %x %x\n' % ((g['FN'][name],) + tuple(r.h64() for r in self.pin)))
    self.calls += 1
    gd = [i for i in range(len(before[2])) if before[2][i] != after[2][i] and not t <= i < t + tn] \
        if before[2] != after[2] else []
    if gd:
        sys.exit('%s: the vendor changed other .data bytes: %s' % (name, [hex(i + g['GB']) for i in gd[:8]]))

    if self.calls == CALLS:             # a pinned scenario may stop early
        OUT.close()
        os._exit(0)


class NoSo:
    e33_call = None


def main():
    global OUT
    script = os.path.join(HERE, sys.argv[1])
    sys.argv = sys.argv[1:]
    ctypes.CDLL = lambda *a, **k: NoSo()
    src = open(script).read()
    text = OUT
    for q in ("split(\"if __name__\")[0])", "split('if __name__')[0])"):
        src = src.replace(q, q + '\nHarness.ret = PIN_RET')
    if 'PIN_RET' not in src:            # diff265.py itself: it has the class
        src = src.replace("if __name__ == '__main__':", "Harness.ret = PIN_RET\nif __name__ == '__main__':")
    assert 'PIN_RET' in src
    g = sys.modules['__main__'].__dict__
    g.update(PIN_RET=pin_ret, __file__=script)
    if text is sys.stdout:
        sys.stdout = sys.stderr         # the scripts' own report
    exec(compile(src, script, 'exec'), g)


if __name__ == '__main__':
    main()
