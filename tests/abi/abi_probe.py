#!/usr/bin/env python3
"""Public header ABI probe (#2222, #2311, #2316; reviews E3-15, K-01, K2-03).

Compares our include/imp headers with the vendor headers of the same SoC.

Layout: every typedef'd struct / union / enum of the vendor header must exist
in ours with the same sizeof, every struct member with the same offsetof (a
bit field: the same bits) and every enumerator with the same value.  Both headers are compiled with the same
compiler (the mipsel cross compiler when one is given, so the real o32 layout
is used; else the host compiler); the values are read from the generated
assembly, nothing is run.

Prototypes (--proto): every IMP_ / SU_ / IMPP_ function of the vendor header
must be declared in ours with the same number of arguments, the same return
type and the same argument types.  Scalar typedefs are resolved first
(int32_t = int), const and parameter names do not count.

Known differences are listed in a file (--allow), one "<kind> <name>" per line
with the reason / issue number behind '#'.  They are printed as counts, never
hidden (-v prints each one), and an entry that no longer differs is an error
(stale), so the list can only shrink.

usage: abi_probe.py --vendor <dir with imp/> --ours <include dir>
                    --cc <compiler> [-D...]... [--allow <file>]...
                    [--all-headers | --header <h>...] [--proto]
exit 0 = equal (or only listed differences), 1 = differences, 2 = usage.
"""
import argparse
import collections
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
    """Member designators usable in offsetof, nested anonymous members flattened; bit fields end in ':'."""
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
            if ":" in p:          # bit field: no offsetof, compared by its bits
                m = re.search(r"(" + ID + r")\s*:", p)
                if m:
                    res.append(prefix + m.group(1) + ":")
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


def inc_flags(incdir):
    """The vendor headers include each other as <imp/x.h> and as <x.h>."""
    return ["-I", incdir, "-I", os.path.join(incdir, "imp")]


def include_lines(incdir):
    """Our set has no header for some vendor ones: include what is there."""
    std = ["#include <stdint.h>", "#include <stdbool.h>", "#include <stddef.h>"]
    return std + ["#include <imp/%s>" % h for h in INCLUDES
                  if os.path.exists(os.path.join(incdir, "imp", h))]


def preprocess(cc, incdir, defines):
    src = "\n".join(include_lines(incdir)) + "\n"
    r = subprocess.run([cc, "-E", "-P", "-dD", "-x", "c"] + inc_flags(incdir) + defines + ["-"],
                       input=src, capture_output=True, text=True)
    if r.returncode:
        sys.exit("preprocess failed (%s):\n%s" % (incdir, r.stderr[-2000:]))
    return r.stdout


def values(cc, incdir, defines, exprs, extra):
    lines = include_lines(incdir) + ['const unsigned int oi_abi_probe[] = {']
    lines += ['    (unsigned int)(%s),' % e for e in exprs] + ['    0u', '};', '']
    with tempfile.TemporaryDirectory() as td:
        c = os.path.join(td, "probe.c")
        s = os.path.join(td, "probe.s")
        with open(c, "w") as f:
            f.write("\n".join(lines))
        r = subprocess.run([cc, "-std=gnu99", "-O0", "-w", "-S"] + inc_flags(incdir) + defines + extra +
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


def base_type(t, scalars):
    """Canonical type text: scalar typedefs resolved, const and spaces dropped."""
    t = re.sub(r"\b(const|volatile|struct|enum|union|extern|IN|OUT)\b", " ", t)
    stars = t.count("*")
    words = t.replace("*", " ").split()
    seen = set()
    while len(words) == 1 and words[0] in scalars and words[0] not in seen:
        seen.add(words[0])
        target = scalars[words[0]]
        stars += target.count("*")
        words = target.replace("*", " ").split()
    words = [w for w in words if w != "signed"]
    if "int" in words and len(words) > 1:
        words.remove("int")
    return " ".join(sorted(words) or ["int"]) + "*" * stars


BASIC = {"void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "_Bool", "bool"}


def param_type(p, scalars):
    """Type of one parameter: drops the name, an array counts as a pointer."""
    fp = re.match(r"(.*)\(\s*\*\s*(?:" + ID + r")?\s*\)\s*\((.*)\)\s*$", p, re.S)
    if fp:
        return "fn:" + base_type(fp.group(1), scalars) + "(" + params(fp.group(2), scalars, True) + ")"
    arrays = len(re.findall(r"\[[^\]]*\]", p))
    p = re.sub(r"\[[^\]]*\]", " ", p)
    toks = re.findall(ID + r"|\*", p)
    words = [w for w in toks if w != "*" and w not in ("const", "volatile", "struct", "enum", "union", "IN", "OUT")]
    if len(words) > 1 and toks[-1] == words[-1] and words[-1] not in BASIC:
        toks = toks[:-1]
    return base_type(" ".join(toks), scalars) + "*" * arrays


def params(text, scalars, joined=False):
    ps = [x for x in split_top(text, ",") if x]
    ps = [] if ps == ["void"] else [param_type(p, scalars) for p in ps]
    return ", ".join(ps) if joined else ps


def prototypes(cc, incdir, defines, extra):
    """{function: (return type, [parameter types])} of the declared IMP API."""
    src = "\n".join(include_lines(incdir)) + "\n"
    r = subprocess.run([cc, "-E", "-P", "-x", "c"] + inc_flags(incdir) + defines + extra + ["-"],
                       input=src, capture_output=True, text=True)
    if r.returncode:
        sys.exit("preprocess failed (%s):\n%s" % (incdir, r.stderr[-2000:]))
    text = strip(r.stdout)
    alias = {}
    for m in re.finditer(r"\btypedef\s+([\w\s*]+?)(\**)\s*(" + ID + r")\s*;", text):
        alias[m.group(3)] = m.group(1) + m.group(2)
    # anonymous enums are the type of their name: keep it
    out = {}
    for m in re.finditer(r"(?:^|(?<=[;}]))([\w\s*]*?)\b((?:IMP|SU|IMPP)_\w+)\s*\(", text):
        i = m.end() - 1
        depth = 0
        for j in range(i, len(text)):
            depth += {"(": 1, ")": -1}.get(text[j], 0)
            if depth == 0:
                break
        if not re.match(r"\s*(?:__attribute__\s*\(\(.*?\)\)\s*)?;", text[j + 1:j + 200], re.S):
            continue
        out[m.group(2)] = (base_type(m.group(1), alias), params(text[i + 1:j], alias))
    return out, alias


def proto_diffs(vend, ours):
    (vend, _), (ours, alias) = vend, ours
    out = []

    def same(x, y):         # a vendor type name may be a typedef of our name
        return x == y or base_type(x, alias) == base_type(y, alias)

    for f in sorted(vend):
        vr, vp = vend[f]
        if f not in ours:
            out.append(("missing-proto", f, ""))
            continue
        r, p = ours[f]
        if len(vp) != len(p):
            out.append(("proto-argc", f, "vendor (%s) ours (%s)" % (", ".join(vp), ", ".join(p))))
            continue
        if not same(vr, r):
            out.append(("proto-ret", f, "vendor %s ours %s" % (vr, r)))
        for n, (x, y) in enumerate(zip(vp, p)):
            if not same(x, y):
                out.append(("proto-arg", "%s.%d" % (f, n), "vendor %s ours %s" % (x, y)))
    return out


def bitfields(cc, incdir, defines, fields, extra):
    """{(type, member): data directives of an object with only that bit field set to 1}"""
    if not fields:
        return {}
    lines = include_lines(incdir) + ["const %s oi_bit_%d = { .%s = 1 };" % (t, n, m)
                                     for n, (t, m) in enumerate(fields)] + [""]
    with tempfile.TemporaryDirectory() as td:
        c = os.path.join(td, "bits.c")
        s = os.path.join(td, "bits.s")
        with open(c, "w") as f:
            f.write("\n".join(lines))
        r = subprocess.run([cc, "-std=gnu99", "-O0", "-w", "-S"] + inc_flags(incdir) + defines + extra +
                           ["-o", s, c], capture_output=True, text=True)
        if r.returncode:
            sys.exit("bit field probe compile failed (%s):\n%s" % (incdir, r.stderr[-3000:]))
        out, cur = {}, None
        for ln in open(s):
            m = re.match(r"\s*oi_bit_(\d+):", ln)
            if m:
                cur = out.setdefault(fields[int(m.group(1))], [])
            elif re.match(r"\s*\.(?:size|globl|type|section|align|p2align)\b", ln) or re.match(ID + ":", ln):
                cur = None
            elif cur is not None and re.match(r"\s*\.", ln):
                cur.append(" ".join(ln.split()))
    if len(out) != len(fields) or not all(out.values()):
        sys.exit("bit field probe: read %d objects, expected %d" % (len(out), len(fields)))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vendor", required=True)
    ap.add_argument("--ours", required=True)
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    ap.add_argument("--allow", action="append", default=[],
                    help="file: one '<kind> <name>' per known difference (# reason)")
    ap.add_argument("--name", default="enc-abi-probe", help="name in the output")
    ap.add_argument("--all-headers", action="store_true", help="every header of the vendor imp/ directory")
    ap.add_argument("--proto", action="store_true", help="compare the function prototypes too")
    ap.add_argument("--stale-ok", action="store_true", help="a listed difference that is gone is no error")
    ap.add_argument("--list", action="store_true", help="print the unlisted differences in the --allow format")
    ap.add_argument("-v", action="store_true", dest="verbose", help="print the listed differences too")
    ap.add_argument("--ours-flag", action="append", default=[], help="extra flag for our header only")
    ap.add_argument("-D", action="append", default=[], dest="defs")
    ap.add_argument("--header", action="append", default=None,
                    help="vendor header(s) under imp/ whose types are compared (default imp_common.h + imp_encoder.h)")
    ap.add_argument("--type", action="append", default=[], metavar="HEADER:TYPE",
                    help="one more vendor type from a header that is not compared whole (#2235)")
    a = ap.parse_args()
    if a.all_headers:
        a.header = [h for h in sorted(os.listdir(os.path.join(a.vendor, "imp"))) if h.endswith(".h")]
        first = ["imp_common.h", "imp_system.h", "imp_framesource.h", "imp_ivs.h"]   # used by others without #include
        a.header.sort(key=lambda h: (first.index(h) if h in first else len(first), h))
        INCLUDES[:] = a.header
    a.header = a.header or ["imp_common.h", "imp_encoder.h"]
    for h in a.header:
        if h not in INCLUDES:
            INCLUDES.append(h)
    defines = ["-D" + d for d in a.defs]
    allow = set()
    for fn in a.allow:
        for ln in open(fn):
            ln = ln.split("#", 1)[0].strip()
            if ln:
                allow.add(" ".join(ln.split()[:2]))

    vend = {}
    for h in a.header:
        vend.update(parse(open(os.path.join(a.vendor, "imp", h), errors="replace").read()))
    for ht in a.type:
        h, t = ht.split(":", 1)
        if h not in INCLUDES:
            INCLUDES.append(h)
        got = parse(open(os.path.join(a.vendor, "imp", h), errors="replace").read())
        if t not in got:
            sys.exit("probe: vendor %s has no type %s" % (h, t))
        vend[t] = got[t]
    ours_txt = preprocess(a.cc, a.ours, defines)
    ours = parse(ours_txt)

    diffs = []
    exprs, keys, bits = [], [], []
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
                    diffs.append(("missing-member", "%s.%s" % (name, m.rstrip(":")), ""))
                    continue
                if m.endswith(":"):
                    bits.append((name, m[:-1]))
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

    vb = bitfields(a.cc, a.vendor, defines, bits, [])
    ob = bitfields(a.cc, a.ours, defines, bits, a.ours_flag)
    for t, m in bits:
        if vb[(t, m)] != ob[(t, m)]:
            diffs.append(("bits", "%s.%s" % (t, m), "vendor {%s} ours {%s}" %
                          ("; ".join(vb[(t, m)]), "; ".join(ob[(t, m)]))))

    if a.proto:
        vp = prototypes(a.cc, a.vendor, defines, [])
        diffs += proto_diffs(vp, prototypes(a.cc, a.ours, defines, a.ours_flag))

    found = {"%s %s" % (d[0], d[1]) for d in diffs}
    bad = [d for d in diffs if "%s %s" % (d[0], d[1]) not in allow]
    stale = [] if a.stale_ok else sorted(allow - found)
    for d in diffs:
        if d in bad and a.list:
            print("%s %s  # %s" % d)
        elif d in bad or a.verbose or not a.proto:
            print("%s: %s %s %s" % ("DIFF" if d in bad else "allowed", d[0], d[1], d[2]))
    for x in stale:
        print("STALE: listed difference is gone, remove the line: %s" % x)
    known = collections.Counter(d[0] for d in diffs if d not in bad)
    print("%s %s: %d vendor types%s, %d values compared, %d differences, %d stale (%d listed%s)" %
          (a.name, " ".join(a.defs), len(vend), ", %d prototypes" % len(vp[0]) if a.proto else "",
           len(exprs) + len(bits), len(bad), len(stale), len(diffs) - len(bad),
           "".join(", %s %d" % k for k in sorted(known.items()))))
    return 1 if bad or stale else 0


if __name__ == "__main__":
    sys.exit(main())
