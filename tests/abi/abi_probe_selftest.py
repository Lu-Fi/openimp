#!/usr/bin/env python3
"""abi_probe.py finds one difference of every kind, keeps listed ones quiet and refuses stale entries."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
VENDOR = """
#include <stdint.h>
typedef enum { A0, A1, A2 } IMPEnum;
typedef struct { int a; union { short b; int c; }; } IMPOff;
typedef struct { int a; int b; } IMPSize;
typedef union { unsigned key; struct { unsigned x : 1; unsigned y : 1; unsigned r : 30; }; } IMPBits;
typedef struct { int only; } IMPGone;
typedef struct { struct { int m; } in; int n; } IMPMem;
typedef struct { int q; } IMPOldName;
int32_t IMP_Same(int num, const IMPSize *s, uint8_t v[4], void (*cb)(int, void *));
int IMP_Argc(int num, unsigned char *v);
void IMP_Ret(int num);
int IMP_Arg(int num, unsigned char *v);
int IMP_Gone(void);
int IMP_Alias(IMPOldName *p);
"""
OURS = """
#include <stdint.h>
typedef enum { A0, A1 = 5, A2 } IMPEnum;
typedef struct { short a; union { short b; int c; }; char pad[1]; } IMPOff;
typedef struct { int a; int b; int c; } IMPSize;
typedef union { unsigned key; struct { unsigned y : 1; unsigned x : 1; unsigned r : 30; }; } IMPBits;
typedef struct { struct { int k; } in; int n; } IMPMem;
typedef struct { int q; } IMPNewName;
typedef IMPNewName IMPOldName;
int IMP_Same(int n, IMPSize *size, unsigned char *v, void (*callback)(int chn, void *p));
int IMP_Argc(unsigned char v);
int IMP_Ret(int num);
int IMP_Arg(int num, unsigned char v);
int IMP_Alias(IMPNewName *p);
"""
WANT = {"enum IMPEnum.A1", "enum IMPEnum.A2", "size IMPOff", "size IMPSize", "bits IMPBits.x",
        "bits IMPBits.y", "missing-type IMPGone", "missing-member IMPMem.in.m", "proto-argc IMP_Argc", "proto-ret IMP_Ret",
        "proto-arg IMP_Arg.1", "missing-proto IMP_Gone"}


def main():
    cc = sys.argv[1] if len(sys.argv) > 1 else "cc"
    with tempfile.TemporaryDirectory() as td:
        for d, text in (("vendor", VENDOR), ("ours", OURS)):
            os.makedirs(os.path.join(td, d, "imp"))
            with open(os.path.join(td, d, "imp", "imp_x.h"), "w") as f:
                f.write(text)

        def run(allow):
            fn = os.path.join(td, "known.txt")
            with open(fn, "w") as f:
                f.write("".join("%s  # why\n" % a for a in sorted(allow)))
            r = subprocess.run([sys.executable, os.path.join(HERE, "abi_probe.py"), "--vendor", os.path.join(td, "vendor"),
                                "--ours", os.path.join(td, "ours"), "--cc", cc, "--all-headers", "--proto", "--allow", fn],
                               capture_output=True, text=True)
            got = {" ".join(ln.split()[1:3]) for ln in r.stdout.splitlines() if ln.startswith("DIFF:")}
            return r.returncode, got, r.stdout + r.stderr

        rc, got, out = run(set())
        if rc != 1 or got != WANT:
            sys.exit("abi probe selftest FAIL: rc %d, missing %s, extra %s\n%s" % (rc, WANT - got, got - WANT, out))
        rc, got, out = run(WANT)
        if rc != 0 or got or "%d listed" % len(WANT) not in out:
            sys.exit("abi probe selftest FAIL: listed differences rc %d\n%s" % (rc, out))
        rc, got, out = run(WANT | {"size IMPMem"})
        if rc != 1 or "STALE" not in out:
            sys.exit("abi probe selftest FAIL: stale entry accepted\n%s" % out)
    print("abi probe selftest: %d kinds of difference found, listed ones quiet, stale entry refused" % len(WANT))


main()
