#!/usr/bin/env python3
"""Encoder header ABI probe (#2222, review E3-15).

Compares our include/imp/imp_common.h + imp_encoder.h with the vendor
headers of the same SoC: every typedef'd struct / union / enum of the vendor header must
exist in ours with the same sizeof, every struct member with the same
offsetof and every enumerator with the same value.  Both headers are
compiled with the same compiler (the mipsel cross compiler when one is
given, so the real o32 layout is used; else the host compiler); the values
are read from the generated assembly, nothing is run.

usage: enc_abi_probe.py --vendor <dir with imp/> --ours <include dir>
                        --cc <compiler> [-D...]... [--allow <file>]
exit 0 = equal (or only allowed differences), 1 = differences, 2 = usage.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

ID = r"[A-Za-z_]\w*"


def strip(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    return re.sub(r"^\s*#.*$", " ", text, flags=re.M)


def match_brace(text, i):
    depth = 0
    for j in range(i, len(text)):
        if text[j] == "{":
            depth += 1
        elif text[j] == "}":
            depth -= 1
            if depth == 0:
                return j
    raise ValueError("unbalanced braces")


def split_top(body, sep):
    out, depth, cur = [], 0, []
    for ch in body:
        if ch in "{(":
            depth += 1
        elif ch in "})":
            depth -= 1
        if ch == sep and depth == 0:
            out.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    out.append("".join(cur))
    return [x.strip() for x in out if x.strip()]


def members(body, prefix=""):
    """Member designators usable in offsetof, nested anonymous members flattened."""
    res = []
    for decl in split_top(body, ";"):
        if "{" in decl:
            i = decl.index("{")
            j = match_brace(decl, i)
            inner = members(decl[i + 1:j], "")
            name = decl[j + 1:].strip()
            if re.fullmatch(ID, name or "-"):
                res += [prefix + name] + [prefix + name + "." + m for m in inner]
            elif not name:
                res += [prefix + m for m in inner]
            continue
        fp = re.search(r"\(\s*\*\s*(" + ID + r")\s*\)", decl)
        if fp:
            res.append(prefix + fp.group(1))
            continue
        pieces = split_top(decl, ",")
        for n, p in enumerate(pieces):
            if ":" in p:          # bit field: no offsetof
                continue
            p = re.sub(r"\[[^\]]*\]", "", p).strip()
            m = re.search(r"(" + ID + r")\s*$", p)
            if m and (n > 0 or len(p.split()) > 1 or "*" in p):
                res.append(prefix + m.group(1))
    return res


def parse(text):
    """{name: ('struct'|'union', [members]) | ('enum', {enumerator: expr})}"""
    text = strip(text)
    types = {}
    for m in re.finditer(r"\btypedef\s+(struct|union|enum)\s*(" + ID + r")?\s*\{", text):
        i = m.end() - 1
        j = match_brace(text, i)
        t = re.match(r"\s*(" + ID + r")\s*;", text[j + 1:])
        if not t:
            continue
        body = text[i + 1:j]
        if m.group(1) == "enum":
            enums = {}
            for e in split_top(body, ","):
                k = re.match(r"(" + ID + r")", e)
                if k:
                    enums[k.group(1)] = 1
            types[t.group(1)] = ("enum", enums)
        else:
            types[t.group(1)] = (m.group(1), members(body))
    # plain typedef aliases (typedef IMPEncoderX IMPEncoderY;)
    aliases = {m.group(2): m.group(1) for m in
               re.finditer(r"\btypedef\s+(" + ID + r")\s+(" + ID + r")\s*;", text)}
    for name, target in aliases.items():
        seen = set()
        while target in aliases and target not in types and target not in seen:
            seen.add(target)
            target = aliases[target]
        types.setdefault(name, types.get(target, ("alias", [])))
    return types


INCLUDES = ["imp_common.h", "imp_encoder.h"]


def preprocess(cc, incdir, defines):
    src = "".join("#include <imp/%s>\n" % h for h in INCLUDES)
    r = subprocess.run([cc, "-E", "-P", "-dD", "-x", "c", "-I", incdir] + defines + ["-"],
                       input=src, capture_output=True, text=True)
    if r.returncode:
        sys.exit("preprocess failed (%s):\n%s" % (incdir, r.stderr[-2000:]))
    return r.stdout


def values(cc, incdir, defines, exprs, extra):
    lines = ['#include <stddef.h>'] + ['#include <imp/%s>' % h for h in INCLUDES] + \
        ['const unsigned int oi_abi_probe[] = {']
    lines += ['    (unsigned int)(%s),' % e for e in exprs] + ['    0u', '};', '']
    with tempfile.TemporaryDirectory() as td:
        c = os.path.join(td, "probe.c")
        s = os.path.join(td, "probe.s")
        with open(c, "w") as f:
            f.write("\n".join(lines))
        r = subprocess.run([cc, "-std=gnu99", "-O0", "-S", "-I", incdir] + defines + extra +
                           ["-o", s, c], capture_output=True, text=True)
        if r.returncode:
            sys.exit("probe compile failed (%s):\n%s" % (incdir, r.stderr[-3000:]))
        asm = open(s).read().splitlines()
    out, on = [], False
    for ln in asm:
        if re.match(r"\s*oi_abi_probe:", ln):
            on = True
            continue
        if on:
            v = re.match(r"\s*\.(?:long|word|4byte|int)\s+(-?\d+)\s*$", ln)
            if v:
                out.append(int(v.group(1)) & 0xffffffff)
            elif re.match(r"\s*\.(?:size|section|text|data|globl|align|p2align|type)\b", ln) or \
                    re.match(r"\s*" + ID + r":", ln) or re.match(r"\s*\.(?:space|zero)\b", ln):
                if out:
                    break
    if len(out) != len(exprs) + 1:
        sys.exit("probe: read %d values, expected %d" % (len(out), len(exprs) + 1))
    return out[:-1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vendor", required=True)
    ap.add_argument("--ours", required=True)
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    ap.add_argument("--allow", help="file: one '<kind> <type>[.<member>]' per allowed difference (# comments)")
    ap.add_argument("--ours-flag", action="append", default=[], help="extra flag for our header only")
    ap.add_argument("-D", action="append", default=[], dest="defs")
    ap.add_argument("--header", action="append", default=None,
                    help="vendor header(s) under imp/ whose types are compared (default imp_common.h + imp_encoder.h)")
    ap.add_argument("--type", action="append", default=[], metavar="HEADER:TYPE",
                    help="one more vendor type from a header that is not compared whole (#2235)")
    a = ap.parse_args()
    a.header = a.header or ["imp_common.h", "imp_encoder.h"]
    for h in a.header:
        if h not in INCLUDES:
            INCLUDES.append(h)
    defines = ["-D" + d for d in a.defs]
    allow = set()
    if a.allow:
        for ln in open(a.allow):
            ln = ln.split("#", 1)[0].strip()
            if ln:
                allow.add(" ".join(ln.split()[:2]))

    vend = {}
    for h in a.header:
        vend.update(parse(open(os.path.join(a.vendor, "imp", h)).read()))
    for ht in a.type:
        h, t = ht.split(":", 1)
        if h not in INCLUDES:
            INCLUDES.append(h)
        got = parse(open(os.path.join(a.vendor, "imp", h)).read())
        if t not in got:
            sys.exit("probe: vendor %s has no type %s" % (h, t))
        vend[t] = got[t]
    ours_txt = preprocess(a.cc, a.ours, defines)
    ours = parse(ours_txt)

    diffs = []
    exprs, keys = [], []
    for name in sorted(vend):
        kind, mem = vend[name]
        if name not in ours:
            diffs.append(("missing-type", name, ""))
            continue
        exprs.append("sizeof(%s)" % name)
        keys.append(("size", name))
        if kind in ("struct", "union"):
            om = set(ours[name][1])
            for m in mem:
                if m not in om:
                    diffs.append(("missing-member", "%s.%s" % (name, m), ""))
                    continue
                exprs.append("offsetof(%s, %s)" % (name, m))
                keys.append(("offset", "%s.%s" % (name, m)))
        elif kind == "enum":
            oe = ours[name][1] if ours[name][0] == "enum" else {}
            for e in mem:
                if e not in oe and not re.search(r"\b%s\b" % e, ours_txt):
                    diffs.append(("missing-enumerator", "%s.%s" % (name, e), ""))
                    continue
                exprs.append(e)
                keys.append(("enum", "%s.%s" % (name, e)))

    vv = values(a.cc, a.vendor, defines, exprs, [])
    ov = values(a.cc, a.ours, defines, exprs, a.ours_flag)
    for k, x, y in zip(keys, vv, ov):
        if x != y:
            diffs.append((k[0], k[1], "vendor %d ours %d" % (x, y)))

    bad = [d for d in diffs if "%s %s" % (d[0], d[1]) not in allow]
    for d in diffs:
        tag = "allowed" if d not in bad else "DIFF"
        print("%s: %s %s %s" % (tag, d[0], d[1], d[2]))
    print("enc-abi-probe %s: %d vendor types, %d values compared, %d differences (%d allowed)" %
          (" ".join(a.defs), len(vend), len(exprs), len(bad), len(diffs) - len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
