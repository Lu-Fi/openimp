#!/usr/bin/env python3
"""Writes include/imp/openimp_abi_<soc>.h: the vendor declarations that our own headers do not have (#2311, #2316).

The files hold types and prototypes only (what a program needs to call the library), in the order of the vendor header of
the SoC, no comments.  A function that no OpenIMP library of the SoC exports (docs/api_exports.json) is left out and stays
in tests/abi/known/<SOC>.txt.  tests/abi/Makefile (`make -C tests/abi ext`) calls this per SoC; `make -C tests/abi check`
compares the result with the vendor headers again.

usage: gen_abi_ext.py --soc T31 --name t31 --vendor <dir with imp/> --cc <mipsel gcc> -D PLATFORM_T31
"""
import argparse
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests", "abi"))
import abi_probe as P  # noqa: E402

FIRST = ["imp_common.h", "imp_system.h", "imp_framesource.h", "imp_ivs.h"]
API = re.compile(r"\b((?:IMP|SU|IMPP)_\w+)\s*\(")


def cpp(cc, incdir, defines, headers, markers):
    P.INCLUDES[:] = headers
    src = "\n".join(P.include_lines(incdir)) + "\n"
    r = subprocess.run([cc, "-E"] + ([] if markers else ["-P"]) + ["-x", "c"] + P.inc_flags(incdir) + defines + ["-"],
                       input=src, capture_output=True, text=True)
    if r.returncode:
        sys.exit("preprocess failed (%s):\n%s" % (incdir, r.stderr[-2000:]))
    return r.stdout


def decls(text, incdir):
    """[(header, declaration)] of the top-level declarations that come from the vendor imp/ directory."""
    out, cur, depth, head, start = [], [], 0, None, None
    for ln in text.splitlines():
        m = re.match(r'#\s*\d+\s+"([^"]*)"', ln)
        if m:
            f = os.path.normpath(m.group(1))
            head = os.path.basename(f) if f.startswith(os.path.normpath(incdir)) else None
            continue
        for ch in ln + "\n":
            if not cur and ch.isspace():
                continue
            if not cur:
                start = head
            cur.append(ch)
            depth += {"{": 1, "}": -1}.get(ch, 0)
            if ch == ";" and depth == 0:
                if start:
                    out.append((start, "".join(cur)))
                cur = []
    return out


def names(d):
    """Names a type declaration defines: the typedef name, the struct / enum tag."""
    res = []
    flat = d
    while "{" in flat:
        i = flat.index("{")
        flat = flat[:i] + " @ " + flat[P.match_brace(flat, i) + 1:]
    fp = re.match(r"typedef\b.*?\(\s*\*\s*(\w+)\s*\)", flat, re.S)
    if fp:
        return [fp.group(1)]
    if flat.startswith("typedef"):
        res += re.findall(r"(\w+)\s*(?:\[[^\]]*\]\s*)*;", flat)
    if "@" in flat:
        res += re.findall(r"\b(?:struct|union|enum)\s+(\w+)\s*@", flat)
    if not res:         # enum { A, B }; is known by its first enumerator
        res = re.findall(r"^enum\s*\{\s*(\w+)", d)
    return res


def tidy(d):
    """Tabs, one member per line, no blank lines."""
    d = re.sub(r"[ \t]+", " ", d)
    out, depth = [], 0
    for ln in d.splitlines():
        ln = ln.strip()
        if not ln:
            continue
        depth -= ln.startswith("}")
        out.append("\t" * max(depth, 0) + ln)
        depth += ln.count("{") - ln.count("}") + ln.startswith("}")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--soc", required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--vendor", required=True)
    ap.add_argument("--cc", required=True)
    ap.add_argument("-D", action="append", default=[], dest="defs")
    a = ap.parse_args()
    defines = ["-D" + d for d in a.defs]
    heads = sorted((h for h in os.listdir(os.path.join(a.vendor, "imp")) if h.endswith(".h")),
                   key=lambda h: (FIRST.index(h) if h in FIRST else len(FIRST), h))
    ours = cpp(a.cc, os.path.join(ROOT, "include"), defines + ["-DOPENIMP_NO_ABI_EXT"], heads, False)
    have = set(re.findall(r"\w+", P.strip(ours)))
    exports = set(json.load(open(os.path.join(ROOT, "docs", "api_exports.json")))[a.soc])
    exports |= {"IMP_" + x for x in exports}

    part = {}
    for head, d in decls(cpp(a.cc, a.vendor, defines, heads, True), a.vendor):
        if d.startswith("typedef") or re.match(r"(struct|union|enum)\b[^(]*\{", d):
            n = names(d)
            if not n:
                sys.exit("no name in: " + d[:200])
            if n[0] in have:
                continue
            have.update(n)
        else:
            m = API.search(d)
            if not m or m.group(1) in have:
                continue
            if m.group(1) not in exports:
                print("not exported %s %s" % (a.name, m.group(1)), file=sys.stderr)
                continue
            have.add(m.group(1))
            d = re.sub(r"\s+", " ", re.sub(r"^extern\s+", "", d)).replace("( ", "(").replace(" )", ")")
        part.setdefault(head, []).append(tidy(d))

    lines = ["/* Generated by tools/gen_abi_ext.py from the vendor interface of the %s; do not edit." % a.soc,
             " * Types and functions of the library that the other headers here do not declare (#2311, #2316).",
             " * Not for direct use: imp_<module>.h includes its part. */"]
    for head in heads:
        if head not in part:
            continue
        tag = "OPENIMP_ABI_PART_" + head[:-2].upper()
        lines += ["", "#if defined(%s) && !defined(%s_DONE)" % (tag, tag), "#define %s_DONE" % tag]
        lines += part[head] + ["#endif"]
    path = os.path.join(ROOT, "include", "imp", "openimp_abi_%s.h" % a.name)
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")
    print("%s: %d types, %d functions" % (os.path.relpath(path, ROOT),
                                          sum(not API.search(x) or x.startswith("typedef") for v in part.values() for x in v),
                                          sum(bool(API.search(x)) and not x.startswith("typedef") for v in part.values() for x in v)))


if __name__ == "__main__":
    main()
