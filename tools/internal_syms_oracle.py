#!/usr/bin/env python3
# Needs python3-unicorn + pyelftools. Unicorn oracle for #1193: runs the vendor libimp
# is_support_simd128 (T10/T20/T21/T23/T30/T31) and ipu_csc_nv12_to_rgba (T21/T31) with the
# libc / kernel seams stubbed, and prints vectors for tests/t31/simd128_test.c and ipu_csc_test.c.
# Usage: VENDOR_LIB=<ingenic-lib dir> tools/internal_syms_oracle.py simd > tests/t31/simd128_vectors.txt
#        VENDOR_LIB=<ingenic-lib dir> tools/internal_syms_oracle.py csc  > tests/t31/ipu_csc_vectors.txt
import sys, os, glob, struct, random
from unicorn import *
from unicorn.mips_const import *
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

LIB = os.environ.get("VENDOR_LIB", "")
SOCS = {  # soc -> vendor libimp (any glibc/uclibc variant has the same code)
    "T10": "T10/lib/3.12.0/glibc/4.7.2", "T20": "T20/lib/3.12.0/glibc/4.7.2",
    "T21": "T21/lib/1.0.33/uclibc/5.4.0", "T23": "T23/lib/1.3.0/uclibc/5.4.0",
    "T30": "T30/lib/1.0.5/uclibc/5.4.0", "T31": "T31/lib/1.1.6/uclibc/4.7.2"}
MAGIC, STOP, STACK = 0x7f000000, 0x7e000000, 0x7d000000

class Vendor:
    def __init__(self, path):
        self.f = open(path, "rb"); elf = ELFFile(self.f)
        self.mu = mu = Uc(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN)
        top = 0
        for seg in elf.iter_segments():
            if seg["p_type"] == "PT_LOAD": top = max(top, seg["p_vaddr"] + seg["p_memsz"])
        mu.mem_map(0, (top + 0xfff) & ~0xfff)
        self.segs = [(seg["p_vaddr"], seg.data(), seg["p_memsz"]) for seg in elf.iter_segments() if seg["p_type"] == "PT_LOAD"]
        self.load_segs()
        for a in (STOP, MAGIC, STACK): mu.mem_map(a, 0x10000)
        dyn = elf.get_section_by_name(".dynamic")
        tags = {t.entry.d_tag: t.entry.d_val for t in dyn.iter_tags()}
        dynsym = elf.get_section_by_name(".dynsym")
        got = elf.get_section_by_name(".got")["sh_addr"]
        local = tags["DT_MIPS_LOCAL_GOTNO"]; gotsym = tags["DT_MIPS_GOTSYM"]; n = tags["DT_MIPS_SYMTABNO"]
        self.stubs = {}; self.got_init = []
        for i in range(gotsym, n):
            sym = dynsym.get_symbol(i); slot = got + 4 * (local + i - gotsym)
            if sym["st_shndx"] == "SHN_UNDEF":
                addr = MAGIC + 0x10 * len(self.stubs); self.stubs[addr] = sym.name
                self.got_init.append((slot, struct.pack("<I", addr)))
        self.patch_got()
        self.sym = {}
        for sec in elf.iter_sections():
            if isinstance(sec, SymbolTableSection):
                for s in sec.iter_symbols():
                    if s["st_shndx"] != "SHN_UNDEF" and s.name: self.sym[s.name] = s["st_value"]
        self.log = []; self.cfg = {}
        mu.hook_add(UC_HOOK_CODE, self.hook, begin=MAGIC, end=MAGIC + 0x1000)
        for name in ("is_video_has_simd128_proc", "get_cpu_id"):
            if name in self.sym:
                mu.hook_add(UC_HOOK_CODE, self.hook_local, begin=self.sym[name], end=self.sym[name])
    def load_segs(self):
        for va, data, memsz in self.segs:
            self.mu.mem_write(va, bytes(data) + b"\0" * (memsz - len(data)))
    def patch_got(self):
        for slot, b in self.got_init: self.mu.mem_write(slot, b)
    def reset(self):   # fresh process state (ipu_inited, fd) for the next vector
        self.load_segs(); self.patch_got()
    def ret(self, v):
        self.mu.reg_write(UC_MIPS_REG_V0, v & 0xffffffff)
        self.mu.reg_write(UC_MIPS_REG_PC, self.mu.reg_read(UC_MIPS_REG_RA))
    def cstr(self, a):
        out = b""
        while True:
            c = bytes(self.mu.mem_read(a, 1))
            if c == b"\0": return out.decode()
            out += c; a += 1
    def hook_local(self, mu, addr, size, ud):
        name = [k for k, v in self.sym.items() if v == addr and k in ("is_video_has_simd128_proc", "get_cpu_id")][0]
        self.ret(self.cfg["proc"] if name == "is_video_has_simd128_proc" else self.cfg["id"])
    def hook(self, mu, addr, size, ud):
        name = self.stubs.get(addr & ~0xf)
        a = [mu.reg_read(r) for r in (UC_MIPS_REG_A0, UC_MIPS_REG_A1, UC_MIPS_REG_A2)]
        if name == "access":
            ok = self.cstr(a[0]) == "/tmp/closesimd" and self.cfg["closesimd"]
            self.ret(0 if ok else 0xffffffff)
        elif name == "open":
            assert self.cstr(a[0]) == "/dev/ipu" and a[1] == 2, (self.cstr(a[0]), a[1])
            self.log.append(("open",)); self.ret(7 if self.cfg["open_ok"] else 0xffffffff)
        elif name == "ioctl":
            k = len([x for x in self.log if x[0] == "ioctl"])
            arg = bytes(mu.mem_read(a[2], 0x98 if a[1] == 0x2000496a else 8))
            self.log.append(("ioctl", a[0], a[1], arg))
            self.ret(0xffffffff if self.cfg["fail_ioctl"] == k else 0)
        elif name in ("pthread_mutex_lock", "pthread_mutex_unlock"):
            self.log.append((name,)); self.ret(0)
        elif name in ("printf", "imp_log_fun", "puts", "perror", "fprintf", "__android_log_print"):
            self.ret(0)
        else:
            raise RuntimeError("unstubbed vendor call %s at %#x" % (name, addr))
    def call(self, fn, args, cfg):
        mu = self.mu; self.cfg = cfg; self.log = []
        mu.mem_write(STOP, b"\0" * 4)
        mu.reg_write(UC_MIPS_REG_SP, STACK + 0xf000)
        mu.mem_write(STACK + 0xe000, os.urandom(0x1000))   # stale stack, as on the device
        mu.reg_write(UC_MIPS_REG_T9, self.sym[fn]); mu.reg_write(UC_MIPS_REG_RA, STOP)
        for r, v in zip((UC_MIPS_REG_A0, UC_MIPS_REG_A1, UC_MIPS_REG_A2, UC_MIPS_REG_A3), args):
            mu.reg_write(r, v & 0xffffffff)
        mu.emu_start(self.sym[fn], STOP, count=20000)
        v = mu.reg_read(UC_MIPS_REG_V0)
        return v - (1 << 32) if v >= 1 << 31 else v

def libpath(soc):
    return glob.glob("%s/%s/libimp.so" % (LIB, SOCS[soc]))[0]

def gen_simd():
    for soc in SOCS:
        v = Vendor(libpath(soc))
        for proc in (0, 1):
            for cid in list(range(-2, 40)) + [0x7fffffff, -0x80000000]:
                for cl in (0, 1):
                    r = v.call("is_support_simd128", (), {"proc": proc, "id": cid & 0xffffffff, "closesimd": cl})
                    print("S %s %d %d %d %d" % (soc, proc, cid, cl, r))

def gen_csc(n=400):
    rnd = random.Random(1193)
    for soc in ("T21", "T31"):
        v = Vendor(libpath(soc))
        cases = [(1, 1), (2, 2), (3, 5), (16, 16), (17, 15), (160, 96), (320, 240), (640, 360), (1280, 720), (1920, 1088), (0, 0), (-1, 7)]
        cases += [(rnd.randrange(1, 2048), rnd.randrange(1, 2048)) for _ in range(n)]
        for w, h in cases:
            src = rnd.getrandbits(32) & ~0xfff; dst = rnd.getrandbits(32) & ~0xfff
            for open_ok, fail in ((1, -1), (0, -1), (1, 1)):   # fail=1: the START ioctl (2nd ioctl) fails
                v.reset()
                r = v.call("ipu_csc_nv12_to_rgba", (src, dst, w, h), {"open_ok": open_ok, "fail_ioctl": fail, "proc": 0, "id": 0, "closesimd": 0})
                st = [x for x in v.log if x[0] == "ioctl" and x[2] == 0x2000496a]
                f = (0,) * 7
                if st:   # words the vendor sets: cmd bg_w bg_h bg_fmt bg_buf_p out_fmt ch0.buf_p
                    p = struct.unpack("<38I", st[0][3]); f = (p[0], p[1], p[2], p[3], p[4], p[5], p[13])
                print("C %s %u %u %d %d %d %d %d %u %u %u %u %u %u %u" % (soc, src, dst, w, h, open_ok, fail, r, *f))

if __name__ == "__main__":
    {"simd": gen_simd, "csc": gen_csc}[sys.argv[1]]()
