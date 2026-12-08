#!/usr/bin/env python3
"""Section "Kernel driver port from the recovered vendor code (open-tx-isp)": Markdown + HTML card (stdlib).
Data: docs/status/driver_port.json (refreshed locally by tools/status_driver_port.py). Used by gen_api_coverage.update_md and the HTML generator."""
import html
import json
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "docs", "status", "driver_port.json")
TITLE = "Kernel driver port from the recovered vendor code (open-tx-isp)"
INTRO = ("Separate from the streamer-function bars above: this counts functions of the recovered vendor kernel driver that were "
         "ported to open C and proven bit-exact against the recovered code by a host oracle, out of all functions of the recovered "
         "driver. It says nothing about the OpenIMP library. The T32/T33 driver port is merged into open-tx-isp "
         "next; its reference-C oracles stay on the T32 branch until upstream PR #15 lands. Host-proven is not device-tested. T33 has no recovered vendor C: its row counts the "
         "T33-only functions of the vendor module that pass the T33 binary oracle (the vendor instructions run in an emulator "
         "against our C), see its note; 'wired' = proven functions whose port also runs in the driver (the rest are proven ports "
         "that still wait for the vendor block-state layer).")


def wtxt(r):
    s = "; wired %d" % r["wired"] if r.get("wired") is not None else ""
    if r.get("unreachable"):
        s += "; unreachable %d" % r["unreachable"]
    return s


LINK = ("How the ports were made: success rate of the paid API port loop per model, by project and block size: "
        "https://lu-fi.github.io/openimp/port-loop.html")


def load():
    return json.load(open(DATA, encoding="utf-8")) if os.path.exists(DATA) else None


def bar(n, total, width=20):
    k = int(round(width * n / total)) if total else 0
    return "█" * k + "░" * (width - k)


def rows():
    d = load()
    if not d:
        return None, []
    out = []
    for soc in sorted(d["socs"]):
        e = d["socs"][soc]
        out.append(dict(soc=soc, proven=e["proven"], total=e.get("total"), wired=e.get("wired"), unreachable=e.get("unreachable"), branch=e.get("branch"), date=e.get("date"),
                        note=e.get("note", "")))
    return d, out


RTITLE = "Readable C (driver de-lift, open-tx-isp)"
RINTRO = ("Per SoC, three stages (each as functions and as lines of C): readable C = recovered code rewritten without register variables, raw "
          "pointer offsets or goto chains (or Ingenic SDK / own source); proven = readable and checked on the host (tests, coverage, instruction diff); "
          "vendor-proven = proven against the vendor ko in the binary oracle (vendor instructions replayed against our C).")
RSTAGES_HEAD = ["Readable C: no longer machine-like (no register-variable names, raw *(T *)(p + 0x..) accesses, goto chains or magic offsets); "
           "includes SDK source and our own code.",
           "Proven: readable and checked on the host (tests, coverage or instruction diff against the recovered code); also counted: "
           "a proof carried over from the sibling SoC when the vendor machine code (relocations normalised) and our compiled code (or "
           "source) are identical for that function, and functions identical to the Ingenic SDK source of that SoC (own tags, "
           "not vendor-proven).",
           ]


def rstages():
    """stage list; the oracle sentence names the SoCs whose row has vendor_oracle set (from docs/status/driver_port.json)"""
    on = [r["soc"] for r in rrows() if r.get("vendor_oracle")]
    s = "Vendor-proven: proven against the vendor ko in the binary oracle (vdiff / binoracle)"
    s += "; the oracle is set up for %s so far." % ", ".join(on) if on else "; the oracle is not set up for any SoC yet."
    return RSTAGES_HEAD + [s]


def rrows():
    d = load() or {}
    return [dict(soc=k, **v) for k, v in sorted(d.get("readable", {}).items())]


def rnote(r):
    t = r.get("note") or "inventory only"
    if r.get("issue"):
        t += " (openimp #%s)" % r["issue"]
    return t + ("; as of %s" % r["date"] if r.get("date") else "")


def v2(r):
    """three-stage numbers or None (row not yet refreshed with the v2 fields)"""
    if "fn_total" not in r:
        return None
    T, LT = max(r["fn_total"], 1), max(r["lines_total"], 1)
    g = lambda k: (r["fn_" + k], r["lines_" + k])
    return T, LT, g("readable"), g("proven"), g("vendor")


def stage(n, N, ln, LN, oracle=True):
    return "%d/%d (%.1f %%) | %d lines (%.1f %%)" % (n, N, 100.0 * n / N, ln, 100.0 * ln / LN)


def extra(r):
    """#1293: proofs with their own tag inside 'proven' (never counted as vendor-proven)"""
    x = []
    if r.get("fn_twin"):
        x.append("%d via sibling SoC (identical vendor code and C)" % r["fn_twin"])
    if r.get("fn_sdk"):
        x.append("%d equal to the Ingenic SDK source" % r["fn_sdk"])
    return "; ".join(x)


def vtxt(r, nv, lv, T, LT):
    if not r.get("vendor_oracle"):
        return "0 (oracle not set up)"
    return stage(nv, T, lv, LT)


def md_readable():
    rs = rrows()
    if not rs:
        return []
    o = ["### " + RTITLE, "", RINTRO, "", "| SoC | 1 readable C (functions, lines) | 2 proven | 3 vendor-proven | stacked bar | note |", "|---|---|---|---|---|---|"]
    for r in rs:
        v = v2(r)
        if not v:
            o.append("| %s | %d/%d (%.1f %%; before %d) | - | - | `%s` | %s |" % (r["soc"], r["proven"], r["total"], 100.0 * r["proven"] / r["total"],
                                                                         r["base_proven"], bar(r["proven"], r["total"]), rnote(r)))
            continue
        T, LT, rd, pv, vp = v
        o.append("| %s | %s | %s | %s | `%s` | %s; before: %d proven, %.1f %% machine lines |" % (
            r["soc"], stage(rd[0], T, rd[1], LT).replace(" | ", ", "), stage(pv[0], T, pv[1], LT).replace(" | ", ", ") + (" (incl. %s)" % extra(r) if extra(r) else ""),
            vtxt(r, vp[0], vp[1], T, LT).replace(" | ", ", "), bar(pv[0], T), rnote(r), r["base_proven"], r["base_pct_machine_lines"]))
    o.append("")
    o += ["Stages: " + " ".join("%d. %s" % (i + 1, s) for i, s in enumerate(rstages())), ""]
    return o


def html_readable():
    tr = []
    for r in rrows():
        v = v2(r)
        if not v:
            pct = 100.0 * r["proven"] / r["total"]
            tr.append("<tr><td>%s</td><td colspan='3' class='small'>%d/%d readable and proven (%.1f %%); not yet refreshed to the three-stage view</td>"
                      "<td><div class=\"pb\"><i class=\"b-dev\" style=\"width:%.2f%%\"></i><i class=\"b-gap\" style=\"width:%.2f%%\"></i></div></td>"
                      "<td class='small'>%s</td></tr>" % (html.escape(r["soc"]), r["proven"], r["total"], pct, pct, 100 - pct, html.escape(rnote(r))))
            continue
        T, LT, rd, pv, vp = v
        cell = lambda n, ln: "%d/%d <span class='small'>(%.1f %%)</span><br><span class='small'>%d lines (%.1f %%)</span>" % (
            n, T, 100.0 * n / T, ln, 100.0 * ln / LT)
        vend = cell(*vp) if r.get("vendor_oracle") else "0 <span class='small'>(oracle not set up)</span>"
        seg = [("b-vp", vp[1], "vendor-proven"), ("b-pv", pv[1] - vp[1], "proven"), ("b-rd", rd[1] - pv[1], "readable"), ("b-mc", LT - rd[1], "machine")]
        bar_ = "".join("<i class=\"%s\" style=\"width:%.2f%%\" title=\"%s: %d lines\"></i>" % (c, 100.0 * max(n, 0) / LT, nm, n) for c, n, nm in seg)
        note = "%s (before: %d proven, %.1f %% machine lines)" % (rnote(r), r["base_proven"], r["base_pct_machine_lines"])
        tr.append("<tr><td>%s</td><td class='c'>%s</td><td class='c'>%s</td><td class='c'>%s</td><td><div class=\"pb\">%s</div></td><td class='small'>%s</td></tr>" % (
            html.escape(r["soc"]), cell(*rd), cell(*pv) + ("<br><span class='small'>incl. %s</span>" % html.escape(extra(r)) if extra(r) else ""),
            vend, bar_, html.escape(note)))
    if not tr:
        return ""
    lg = ('<div class="lg"><span><b class="b-vp">&nbsp;</b> vendor-proven</span><span><b class="b-pv">&nbsp;</b> proven</span>'
          '<span><b class="b-rd">&nbsp;</b> readable</span><span><b class="b-mc">&nbsp;</b> machine-like</span><span>(bar = share of lines)</span></div>')
    st = "<ol class=\"small\">%s</ol>" % "".join("<li>%s</li>" % html.escape(s) for s in rstages())
    return ('<h3>%s</h3><p class="small">%s</p>%s<table class="mi"><thead><tr><th>SoC</th><th>1 readable C</th><th>2 proven</th><th>3 vendor-proven</th>'
            '<th>stacked bar</th><th>note</th></tr></thead><tbody>%s</tbody></table>%s' % (html.escape(RTITLE), html.escape(RINTRO), lg, "".join(tr), st))


def md():
    d, rs = rows()
    if not d:
        return ""
    o = ["## " + TITLE, "", "<!-- GENERATED by tools/driver_port.py from docs/status/driver_port.json. Do not edit by hand. -->", "",
         INTRO, "", LINK, "", "| SoC | proven / all | progress | note |", "|---|--:|---|---|"]
    for r in rs:
        if r["total"]:
            o.append("| %s | %d/%d (%.1f %%%s) | `%s` | %s; as of %s |" % (r["soc"], r["proven"], r["total"], 100.0 * r["proven"] / r["total"],
                                                                        wtxt(r), bar(r["proven"], r["total"]), r["note"], r["date"]))
        else:
            o.append("| %s | 0 %% (not started) | `%s` | %s |" % (r["soc"], bar(0, 1), r["note"]))
    o.append("")
    o += md_readable()
    return "\n".join(o) + "\n"


def html_card():
    d, rs = rows()
    if not d:
        return ""
    tr = []
    for r in rs:
        if r["total"]:
            pct = 100.0 * r["proven"] / r["total"]
            num = "%d/%d <span class='small'>(%.1f %%%s)</span>" % (r["proven"], r["total"], pct, html.escape(wtxt(r)))
            un = 100.0 * (r.get("unreachable") or 0) / r["total"]
            pb = ('<div class="pb"><i class="b-dev" style="width:%.2f%%" title="%d of %d"></i>%s<i class="b-gap" style="width:%.2f%%"></i></div>'
                  % (pct, r["proven"], r["total"],
                     ('<i class="b-q" style="width:%.2f%%" title="unreachable: no vendor entry reaches it"></i>' % un) if un else "", 100 - pct - un))
            note = "%s (as of %s)" % (r["note"], r["date"])
        else:
            num, note = "0 % <span class='small'>(not started)</span>", r["note"]
            pb = '<div class="pb"><i class="b-gap" style="width:100%"></i></div>'
        tr.append("<tr><td>%s</td><td class='c'>%s</td><td>%s</td><td class='small'>%s</td></tr>" % (
            html.escape(r["soc"]), num, pb, html.escape(note)))
    return ('<section class="card" id="driver-port"><h2>%s</h2><p class="small">%s</p><p class="small">How the ports were made: <a href="port-loop.html">success rate of the paid API port loop per model</a>, by project and block size.</p>'
            '<table class="mi"><thead><tr><th>SoC</th><th>proven / all functions</th><th>progress</th><th>note</th></tr></thead><tbody>%s</tbody></table>%s</section>'
            % (html.escape(TITLE), html.escape(INTRO), "".join(tr), html_readable()))
