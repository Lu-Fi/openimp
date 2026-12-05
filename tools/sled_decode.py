#!/usr/bin/env python3
"""Decode a reset-PC "sled" address (CPU0 RESET ERROR PC / errorepc) offline.

Mirrors arch/mips/xburst/common/diag_lastpanic.c of the Lu-Fi thingino
kernel 3.10.14 (firmware patches 0107, 0108, 0112, 0113, 0114, 0117).
See docs/RESET_DIAGNOSTICS.md.

  sled_decode.py --layout t21 0xa18ba68c
  sled_decode.py --layout t21 0xa1a3f008 --map System.map   # panic caller -> symbol
  sled_decode.py --selftest

Layouts:
  t21      T21 and T20 (#1083, #1142): class "other" in 16-byte steps,
           Q = (phys - 0x1800000) >> 4; Q[17] = 0: Q[16:14] reason
           (0 = selftest), Q[13:7] Q[6:0] comm chars; Q[17] = 1 (patch
           0117): reason panic, caller bucket = _text + (Q[16:0] << 5).
  t23      T23 / T31 with Linux RAM >= 28 MB: 4-byte steps,
           Q = (phys - 0x1800000) >> 2; Q[19:16] reason, Q[15:14] uptime,
           Q[13:7] Q[6:0] comm chars.
  compact  T23 / T31 with Linux RAM < 28 MB (#1145): 16-byte steps,
           Q[15:12] reason, two 6-bit upper-case chars (+0x20).
"""
import argparse
import bisect
import sys

SL_KLOCK, SL_MOOPS, SL_MLOCK, SL_OTHER, SL_END = 0x0400000, 0x0800000, 0x1000000, 0x1800000, 0x1C00000
REASON = ["none", "oops", "panic", "hung_task", "lockup", "reboot", "restart", "oops_in_irq", "selftest"]
UPQ = ["<10m", "10m-1h", "1h-24h", ">=24h"]
T21_TEXT = 0x80010000  # _text of the T21 3.10.14 kernel (check: System.map "_text")


def rname(r):
    return REASON[r] if r < len(REASON) else "?"


def ch7(c):
    if c == 0:
        return ""
    return "." if c < 0x20 or c == 0x22 or c == 0x7F else chr(c)


def decode(epc, layout, text=T21_TEXT):
    """Return a dict with class, reason, comm2, loc / caller range."""
    if (epc & 0xE0000000) != 0xA0000000:
        return {"class": "none", "note": "not a sled address: stock restart, WDT bite or power-on"}
    p = epc & 0x1FFFFFFF
    if p >= SL_END or p & 3:
        return {"class": "none", "note": "outside the sled area"}
    if p < SL_OTHER:
        if p < SL_MOOPS:
            a = 0x80000000 | (p & 0x3FFFFF)
            cls = "kernel_oops" if p < SL_KLOCK else "kernel_lockup"
        else:
            a = 0xC0000000 | ((p - (SL_MOOPS if p < SL_MLOCK else SL_MLOCK)) & 0x7FFFFF)
            cls = "module_oops" if p < SL_MLOCK else "module_lockup"
        return {"class": cls, "loc": a}
    if layout == "compact":
        q = (p - SL_OTHER) >> 4
        return {"class": "other", "reason": rname((q >> 12) & 0xF), "uptime": "?",
                "comm2": chr(((q >> 6) & 0x3F) + 0x20) + chr((q & 0x3F) + 0x20)}
    if layout == "t21":
        q = (p - SL_OTHER) >> 4
        if q & (1 << 17):
            a = text + ((q & 0x1FFFF) << 5)
            return {"class": "other", "reason": "panic", "caller": (a, a + 31),
                    "text_off": a - text}
        r = (q >> 14) & 7
        return {"class": "other", "reason": rname(r or 8), "uptime": "?",
                "comm2": ch7((q >> 7) & 0x7F) + ch7(q & 0x7F)}
    q = (p - SL_OTHER) >> 2
    return {"class": "other", "reason": rname((q >> 16) & 0xF), "uptime": UPQ[(q >> 14) & 3],
            "comm2": ch7((q >> 7) & 0x7F) + ch7(q & 0x7F)}


def encode_t21_caller(caller, text=T21_TEXT):
    """Sled phys for a panic() call site (jal address) on the T21 layout."""
    q = (caller - text) >> 5
    assert 0 <= q < (1 << 17)
    return 0xA0000000 | (SL_OTHER + (((1 << 17) | q) << 4))


def load_map(path):
    syms = []
    with open(path) as f:
        for line in f:
            parts = line.split()
            if len(parts) == 3 and parts[1] in "tTwW":
                syms.append((int(parts[0], 16), parts[2]))
    syms.sort()
    return syms


def symbols_in(syms, lo, hi):
    """Names of the functions that cover [lo, hi]."""
    addrs = [a for a, _ in syms]
    i = max(bisect.bisect_right(addrs, lo) - 1, 0)
    out = []
    while i < len(syms) and syms[i][0] <= hi:
        a, n = syms[i]
        out.append("%s+0x%x" % (n, max(lo - a, 0)) if a <= lo else "%s (starts 0x%08x)" % (n, a))
        i += 1
    return out


def selftest():
    vec = [
        ("t21", 0xA18BA68C, {"reason": "panic", "comm2": "th"}),   # .24 reset 2026-12-05 (A + 12 jitter)
        ("t21", 0xA18BD714, {"reason": "panic", "comm2": "zq"}),   # .27 proof panic 2026-12-01
        ("t21", 0xA1979650, {"reason": "reboot", "comm2": "re"}),  # planned reboot
        ("t23", 0xA012345C, {"class": "kernel_oops", "loc": 0x8012345C}),  # selftest loc
    ]
    ok = True
    for lay, epc, exp in vec:
        d = decode(epc, lay)
        for k, v in exp.items():
            if d.get(k) != v:
                print("FAIL %s 0x%08x %s=%r want %r" % (lay, epc, k, d.get(k), v))
                ok = False
    for caller in (T21_TEXT, T21_TEXT + 0x36E928 - 8, 0x8008F014):
        epc = encode_t21_caller(caller)
        for jitter in (0, 4, 8, 12):
            d = decode(epc + jitter, "t21")
            lo, hi = d.get("caller", (0, 0))
            if not lo <= caller <= hi:
                print("FAIL caller 0x%08x jitter %d -> %r" % (caller, jitter, d))
                ok = False
        if not (SL_OTHER <= (epc & 0x1FFFFFFF) < SL_END):
            print("FAIL caller 0x%08x outside the window" % caller)
            ok = False
    print("sled_decode selftest: %s" % ("OK" if ok else "FAIL"))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("epc", nargs="?", help="errorepc / RESET ERROR PC, hex")
    ap.add_argument("--layout", choices=["t21", "t23", "compact"], default="t21")
    ap.add_argument("--text", default="0x%x" % T21_TEXT, help="_text of the crashed kernel (default 0x80010000)")
    ap.add_argument("--map", help="System.map of the image that crashed (maps loc / caller to functions)")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.epc:
        ap.error("epc missing")
    text = int(a.text, 16)
    syms = load_map(a.map) if a.map else None
    if syms:
        t = [x for x, n in syms if n == "_text"]
        text = t[0] if t else text
    d = decode(int(a.epc, 16), a.layout, text)
    out = " ".join("%s=%s" % (k, ("0x%08x-0x%08x" % v) if k == "caller" else
                               ("0x%08x" % v) if k in ("loc",) else ("0x%06x" % v) if k == "text_off" else v)
                   for k, v in d.items())
    print(out)
    if syms and ("caller" in d or "loc" in d):
        lo, hi = d["caller"] if "caller" in d else (d["loc"], d["loc"])
        print("in: " + ", ".join(symbols_in(syms, lo, hi)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
