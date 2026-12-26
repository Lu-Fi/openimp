#!/usr/bin/env python3
"""declared_exports.py --soc T31 [--cc CC] -D PLATFORM_T31 ...: every IMP function that include/imp declares for the SoC
is exported by its library (docs/api_exports.json, made from libimp.so by tools/status_data.py).  A program that calls
another one compiles and fails at link time (#2526).  Exit 1 and one line per function otherwise."""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import abi_probe  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def undeclared(cc, incdir, defines, exports):
    protos, _ = abi_probe.prototypes(cc, incdir, defines, ["-D_Static_assert(c,m)="])
    have = {n if n.startswith("IMP") or n.startswith("SU_") else "IMP_" + n for n in exports}
    imp = [n for n in protos if n.startswith("IMP_")]
    return len(imp), sorted(n for n in imp if n not in have)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--soc", required=True)
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--include", default=os.path.join(ROOT, "include"))
    ap.add_argument("--exports", default=os.path.join(ROOT, "docs", "api_exports.json"))
    ap.add_argument("-D", dest="defines", action="append", default=[])
    a = ap.parse_args()
    imp = os.path.join(a.include, "imp")
    abi_probe.INCLUDES = sorted(h for h in os.listdir(imp) if h.endswith(".h") and not h.startswith("openimp_abi"))
    with open(a.exports) as f:
        exports = json.load(f)[a.soc]
    total, bad = undeclared(a.cc, a.include, ["-D" + d for d in a.defines], exports)
    for n in bad:
        print("FAIL %s: include/imp declares %s, libimp.so does not export it" % (a.soc, n))
    if total < 200:
        sys.exit("FAIL %s: only %d declared functions found" % (a.soc, total))
    if bad:
        sys.exit(1)
    print("header exports %s: %d declared functions, all exported" % (a.soc, total))


if __name__ == "__main__":
    main()
