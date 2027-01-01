#!/usr/bin/env python3
"""gen_soc_status.py: status page per SoC (status/index.html + status/<soc>.html) for the GitHub Pages site.

One hand-kept data file (docs/status/soc-status.json) plus what is read automatically:
  issues      public Lu-Fi/openimp issues by label soc:Txx and severity:* (list API via `gh api`, or --issues FILE)
  light box   docs/lightbox/*.json (newest run per lamp colour, a re-rated copy replaces its original)
  soak        docs/status/soak.json (written by tools/status_soak.py)
  code        --otx DIR = a checkout of open-tx-isp: driver file sizes, flow-test targets (tests/Makefile), last commits
Unknown is shown as "not measured" / "open", never as good.  No private data goes into the pages (scrubbed and checked).
usage: gen_soc_status.py OUT_DIR [--otx DIR] [--issues FILE] [--data FILE] [--offline]
       gen_soc_status.py --check     (schema of the data file, offline render of a fixture, privacy scan; no network)
The pages carry no generation time, only the "as of" dates of their sources, so a run that changes nothing but the time
produces byte-identical files; files are only rewritten when their content differs.
"""
import glob, html, json, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOCS = ["T10", "T20", "T21", "T23", "T30", "T31", "T32", "T33", "T40", "T41"]
REPO = "Lu-Fi/openimp"
SEV = ["critical", "high", "medium", "low"]
BIG = 5000   # lines: a driver file above this is "big"
# words that must never appear on the pages (private data, streamer names)
FORBIDDEN = re.compile(r"(\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b|/mnt/|/home/|lfiebach|fiebach|\bssid\b|FB_IOT|go2rtc|frigate|"
                       r"moonlight|thingino-streamer|livingroom|bedroom|garage|cellar|\.lock\b|\.local\b)", re.I)


def esc(s):
    return html.escape(str(s), quote=True)


def scrub(s):
    s = re.sub(r"\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b", "[addr]", str(s))
    s = re.sub(r"/(?:mnt|home)/\S*", "[path]", s)
    return s


def num(n):
    return f"{n:,}".replace(",", " ")


# ---------- data file ----------
def load_data(path):
    d = json.load(open(path, encoding="utf-8"))
    errs = []
    if d.get("schema") != 1:
        errs.append("schema must be 1")
    steps = [s[0] for s in d.get("plan", {}).get("steps", [])]
    if steps != list("ABCDE"):
        errs.append("plan.steps must be A..E")
    for c in SOCS:
        e = d.get("chips", {}).get(c)
        if not e:
            errs.append(f"chip {c} missing")
            continue
        for k in ("plan_group", "plan_order", "step", "test_camera", "driver_dirs", "machine_like", "notes"):
            if k not in e:
                errs.append(f"{c}: key {k} missing")
        st = e.get("step", {})
        if st.get("letter") not in (None, *steps):
            errs.append(f"{c}: step.letter {st.get('letter')!r} unknown")
        if not st.get("date") or not st.get("source"):
            errs.append(f"{c}: step needs date and source")
        r = e.get("result_test_share")
        if r is not None and not all(k in r for k in ("percent", "date", "source")):
            errs.append(f"{c}: result_test_share needs percent, date, source")
        m = e.get("machine_like")
        if m and not all(k in m for k in ("functions", "lines", "date", "source")):
            errs.append(f"{c}: machine_like needs functions, lines, date, source")
    return d, errs


# ---------- automatic sources ----------
def fetch_issues(path):
    """list of issue dicts (PRs removed) or None when not available"""
    try:
        if path:
            raw = json.load(open(path, encoding="utf-8"))
            if isinstance(raw, dict):
                raw = raw.get("issues", [])
            if raw and isinstance(raw[0], list):
                raw = [x for p in raw for x in p]
        else:
            out = subprocess.run(["gh", "api", "--paginate", "--slurp", f"repos/{REPO}/issues?state=all&per_page=100"],
                                 capture_output=True, text=True, timeout=300, check=True).stdout
            raw = [x for p in json.loads(out) for x in p]
    except (OSError, subprocess.SubprocessError, ValueError):
        return None
    res = []
    for x in raw:
        if "pull_request" in x:
            continue
        labels = [l["name"] if isinstance(l, dict) else l for l in x.get("labels", [])]
        res.append({"n": x["number"], "title": x["title"], "state": x["state"], "labels": labels,
                    "url": x.get("html_url") or x.get("url", ""), "updated": (x.get("updated_at") or "")[:10]})
    return res


def issue_stats(issues, soc):
    tag = f"soc:{soc}"
    mine = [i for i in issues if tag in i["labels"]]
    def sev(i):
        for s in SEV:
            if f"severity:{s}" in i["labels"]:
                return s
        return "unrated"
    op = [i for i in mine if i["state"] == "open"]
    by = {s: [i for i in op if sev(i) == s] for s in SEV + ["unrated"]}
    return {"open": len(op), "closed": len(mine) - len(op), "by": by}


def lightbox(dirpath):
    """soc -> {lamp_ct: report} newest per lamp colour; a re-rated copy wins over its original of the same day"""
    best = {}
    for f in glob.glob(os.path.join(dirpath, "*.json")):
        try:
            g = json.load(open(f, encoding="utf-8"))
        except ValueError:
            continue
        soc, ga = g.get("soc"), g.get("gate")
        if soc not in SOCS or not isinstance(ga, dict) or "passed" not in ga:
            continue   # older reports without a gate verdict are not rated here
        base = os.path.basename(f)[:-5]
        rec = {"file": base + ".html", "date": g.get("date") or "", "lamp": int(g.get("lamp_ct") or 0), "cam": g.get("alias", ""),
               "passed": bool(ga.get("passed")), "better": ga.get("better", 0), "equal": ga.get("equal", 0),
               "worse": ga.get("worse_n", 0), "invalid": ga.get("invalid", 0), "rerated": "rerated" in base}
        key = (rec["date"], rec["rerated"])
        cur = best.setdefault(soc, {}).get(rec["lamp"])
        if not cur or key > (cur["date"], cur["rerated"]):
            best[soc][rec["lamp"]] = rec
    return best


def soak(path):
    try:
        d = json.load(open(path, encoding="utf-8"))
    except (OSError, ValueError):
        return None
    by = {}
    for c in d.get("cameras", []):
        by.setdefault(c["soc"], []).append(c)
    return {"asof": d.get("asof", ""), "by": by}


def code_info(otx, dirs):
    if not otx or not os.path.isdir(os.path.join(otx, "driver")):
        return None
    files = []
    for d in dirs:
        for f in sorted(glob.glob(os.path.join(otx, "driver", d, "*.[ch]"))):
            with open(f, "rb") as fh:
                files.append((os.path.relpath(f, os.path.join(otx, "driver")), fh.read().count(b"\n")))
    return files


def flow_tests(otx):
    mk = os.path.join(otx or "", "tests", "Makefile")
    if not otx or not os.path.isfile(mk):
        return None
    txt = open(mk, encoding="utf-8", errors="replace").read()
    return set(m.upper() for m in re.findall(r"\b(t\d\d)_flow_check\b", txt))


def commits(otx, dirs, n=4):
    if not otx or not os.path.isdir(os.path.join(otx, "driver")):
        return None
    cmd = ["git", "-C", otx, "log", f"-n{n}", "--format=%cs\t%h\t%s", "--"] + [f"driver/{d}" for d in dirs]
    try:
        out = subprocess.run(cmd, capture_output=True, text=True, timeout=60, check=True).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    return [l.split("\t", 2) for l in out.splitlines() if l.count("\t") == 2]


# ---------- rules: words, not only colours ----------
def badge(kind, text):
    sym = {"ok": "OK", "warn": "!", "bad": "X", "na": "?", "plan": "-"}[kind]
    return f'<span class="b {kind}"><i aria-hidden="true">{sym}</i>{esc(text)}</span>'


def step_info(e, plan):
    st = e["step"]
    names = {s[0]: s[1] for s in plan["steps"]}
    if st.get("letter") is None:
        return "plan", "Not started", 0
    L = st["letter"]
    return "warn", f"Step {L} {names[L]}: {st['state']}", "ABCDE".index(L) + 1


def box_words(r):
    if r["worse"]:
        return "bad", f'{r["worse"]} row{"" if r["worse"] == 1 else "s"} worse than stock'
    if r["invalid"]:
        return "warn", f'no row worse than stock, {r["invalid"]} rows not valid: run again'
    return ("ok", "no row worse than stock") if r["passed"] else ("warn", "not passed")


def box_info(rep, note=None):
    if note:
        return "warn", "Box: " + note["text"], sorted((rep or {}).values(), key=lambda r: r["lamp"]) or None
    if not rep:
        return "na", "Box: no rated run", None
    runs = sorted(rep.values(), key=lambda r: r["lamp"])
    kinds = [box_words(r)[0] for r in runs]
    if "bad" in kinds:
        return "bad", "Box: rows worse", runs
    if "warn" in kinds:
        return "warn", "Box: rerun needed", runs
    return "ok", "Box: no row worse", runs


def soak_info(sk, soc, e):
    p = e["soak"]["passed"]
    live = [c for c in (sk or {"by": {}})["by"].get(soc, []) if c.get("online")]
    run = max(live, key=lambda c: c.get("stable_days") or 0) if live else None
    if run:
        return "warn", f"Soak: running {run.get('stable_days') or 0:.1f} d" + (", one passed" if p else ""), run
    if p:
        return "ok", f"Soak: passed {p['end'][:10]}", None
    return "na", "Soak: no passed soak on record", None


def issue_info(st):
    if st is None:
        return "na", "Issues: not measured"
    h = len(st["by"]["critical"]) + len(st["by"]["high"])
    m = len(st["by"]["medium"])
    txt = f"Issues: {h} high, {m} medium open"
    return ("bad" if h else "warn" if m else "ok"), txt


# ---------- html ----------
CSS = """:root{--bg:#f5f6f8;--fg:#17202a;--mut:#5c6773;--card:#ffffff;--line:#dde2e8;--acc:#3e63dd;--acc-soft:#e8edfd;
  --ok:#1a7f4b;--ok-soft:#e3f4ea;--warn:#a15c00;--warn-soft:#fdf0dc;--plan:#6b7280;--plan-soft:#eef0f3;--bad:#c0362c;--bad-soft:#fbe7e5;
  --shadow:0 1px 2px rgba(16,24,40,.06),0 1px 3px rgba(16,24,40,.08)}
@media (prefers-color-scheme:dark){:root{--bg:#0f1216;--fg:#e6e9ee;--mut:#97a1ad;--card:#171b21;--line:#272d36;--acc:#7c9cff;--acc-soft:#1c2440;
  --ok:#4cc38a;--ok-soft:#15281f;--warn:#f0b35a;--warn-soft:#2c2214;--plan:#8b93a0;--plan-soft:#1f242b;--bad:#ff7b72;--bad-soft:#341a19;--shadow:none}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.55 Inter,system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;-webkit-font-smoothing:antialiased;overflow-wrap:anywhere}
a{color:var(--acc);text-decoration:none}a:hover{text-decoration:underline}
.wrap{max-width:1100px;margin:0 auto;padding:0 16px}
header.top{position:sticky;top:0;z-index:5;background:var(--bg);border-bottom:1px solid var(--line)}
header.top .wrap{display:flex;flex-wrap:wrap;gap:4px 14px;align-items:center;min-height:44px;font-size:.9em}
h1{font-size:1.5em;margin:20px 0 4px;line-height:1.25}h2{font-size:1.1em;margin:0 0 8px}
.mut{color:var(--mut)}.small{font-size:.86em}
.card,.sec{background:var(--card);border:1px solid var(--line);border-radius:12px;box-shadow:var(--shadow);padding:12px 16px;margin:12px 0}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(320px,1fr));gap:12px;margin:12px 0}.grid .card{margin:0}
.card h2 a{color:var(--fg)}
.b{display:inline-flex;align-items:center;gap:6px;border-radius:999px;padding:1px 10px 1px 4px;font-size:.84em;font-weight:600;margin:2px 4px 2px 0;border:1px solid transparent}
.b i{font-style:normal;font-size:.78em;min-width:1.6em;text-align:center;border-radius:999px;padding:0 4px;background:currentColor}
.b i{color:inherit;-webkit-text-fill-color:var(--card)}
.b.ok{color:var(--ok);background:var(--ok-soft);border-color:var(--ok)}.b.warn{color:var(--warn);background:var(--warn-soft);border-color:var(--warn)}
.b.bad{color:var(--bad);background:var(--bad-soft);border-color:var(--bad)}.b.na,.b.plan{color:var(--plan);background:var(--plan-soft);border-color:var(--plan)}
.steps{display:flex;gap:4px;margin:8px 0}.steps span{flex:1;text-align:center;font-size:.78em;padding:2px 0;border-radius:6px;border:1px solid var(--line);color:var(--mut)}
.steps.sm{margin:4px 0 6px}.steps.sm span{font-size:.72em;padding:0}.steps span.done{background:var(--plan-soft);color:var(--fg)}
.steps span.on{background:var(--acc-soft);color:var(--acc);border-color:var(--acc);font-weight:700}
.three{display:grid;grid-template-columns:repeat(auto-fit,minmax(250px,1fr));gap:12px;margin:12px 0}.three .card{margin:0}
.three h2{font-size:.95em;color:var(--mut);text-transform:uppercase;letter-spacing:.04em}
.big{font-size:1.15em;font-weight:650;margin:0 0 4px}
ul{margin:.3em 0;padding-left:1.2em}li{margin:.15em 0}
dl{display:grid;grid-template-columns:max-content 1fr;gap:3px 12px;margin:.3em 0}dt{color:var(--mut)}dd{margin:0}
@media (max-width:520px){dl{grid-template-columns:1fr}dt{margin-top:6px}}
.src{color:var(--mut);font-size:.82em}
"""


def page(title, body, rel=""):
    return (f'<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">\n'
            f'<meta name="color-scheme" content="light dark"><title>{esc(title)}</title><style>\n{CSS}</style></head><body>\n'
            f'<header class="top"><div class="wrap"><b>OpenIMP status</b><a href="{rel}index.html">All chips</a>'
            f'<a href="{rel}../index.html">Start page</a><a href="{rel}../feature-matrix.html">Feature matrix</a></div></header>\n'
            f'<div class="wrap">{body}</div></body></html>\n')


def ctx_load(a):
    data, errs = load_data(a["data"])
    iss = None if a["offline"] else fetch_issues(a["issues"])
    return {"data": data, "errs": errs, "issues": iss, "lb": lightbox(a["lightbox"]), "soak": soak(a["soak"]),
            "otx": a["otx"], "flow": flow_tests(a["otx"])}


def summary(ctx, soc):
    e = ctx["data"]["chips"][soc]
    plan = ctx["data"]["plan"]
    st = ctx["issues"] and issue_stats(ctx["issues"], soc)
    sk, bk = step_info(e, plan), box_info(ctx["lb"].get(soc), e.get("box_note"))
    return {"e": e, "step": sk, "box": bk, "soak": soak_info(ctx["soak"], soc, e), "iss": issue_info(st), "st": st}


def asof_box(runs):
    return max(r["date"] for r in runs) if runs else ""


def bar_html(n, plan, small=False):
    cls = "steps sm" if small else "steps"
    return f'<div class="{cls}" role="img" aria-label="plan step: {"none started" if n == 0 else "in step " + "ABCDE"[n - 1]}">' + "".join(
        f'<span class="{"on" if i + 1 == n else "done" if i + 1 < n else ""}">{s[0]}{"" if small else " " + esc(s[1])}</span>' for i, s in enumerate(plan["steps"])) + "</div>"


def ml_text(m):
    return f'{m["functions"]} functions / {num(m["lines"])} lines'


def overview(ctx):
    plan = ctx["data"]["plan"]
    cards = []
    order = sorted(SOCS, key=lambda s: (ctx["data"]["chips"][s]["plan_order"], s))
    for soc in order:
        s = summary(ctx, soc)
        e = s["e"]
        st = e["step"]
        stline = "not started" if st.get("letter") is None else esc(st["state"])
        cards.append(f'<div class="card"><h2><a href="{soc.lower()}.html">{soc}</a> <span class="mut small">{stline}</span></h2>'
                     f'{bar_html(s["step"][2], plan, True)}'
                     f'{badge(*s["box"][:2])}{badge(*s["soak"][:2])}{badge(*s["iss"])}'
                     f'<div class="small mut">Machine-like: {e["machine_like"]["functions"]} fn / {num(e["machine_like"]["lines"])} lines</div></div>')
    prep = ctx["data"].get("preparation")
    body = ('<h1>Status per chip</h1><p class="mut">How far is each chip on the chip-by-chip plan, what is missing, does it run stable. '
            'Every value names its source and date on the chip page. Unknown values say <b>not measured</b>, they are never shown as good.</p>'
            + (f'<div class="sec small"><b>{esc(prep["text"])}</b> <span class="src">({esc(prep["date"])})</span></div>' if prep else "")
            + '<div class="sec small"><b>Badges</b> carry a word, not only a colour: '
            f'{badge("ok", "OK")}{badge("warn", "Partly / open")}{badge("bad", "Worse / high issues")}{badge("na", "Not measured")}</div>'
            f'<div class="grid">{"".join(cards)}</div>'
            '<p class="src">Chips are in plan order. Steps: ' + esc("; ".join(f"{a} {b}" for a, b, _ in plan["steps"])) + '. Sources: public issues, light-box reports (lightbox/), the soak summary, the open-tx-isp source tree and docs/status/soc-status.json.</p>')
    return page("OpenIMP status per chip", body)


def chip_page(ctx, soc):
    s = summary(ctx, soc)
    e, st, plan = s["e"], s["st"], ctx["data"]["plan"]
    m = e["machine_like"]
    box_runs = s["box"][2]
    share = e.get("result_test_share")
    flows = ctx["flow"]
    miss = []
    if e["step"].get("letter") is None:
        miss.append("Plan step A (secure) has not started.")
    else:
        miss.append(f'Plan step {e["step"]["letter"]}: {esc(e["step"]["state"])}.')
    miss.append(f'{m["functions"]} function{"" if m["functions"] == 1 else "s"} still look machine-made ({num(m["lines"])} lines, counted {esc(m["date"])}).')
    miss.append(f'Result tests run {share["percent"]} % of the stock code (measured {esc(share["date"])}).' if share else "Share of stock code run by result tests: not measured.")
    if flows is not None and soc not in flows:
        miss.append("No flow test for this chip yet.")
    if st and (st["by"]["critical"] or st["by"]["high"]):
        miss.append(f'{len(st["by"]["critical"]) + len(st["by"]["high"])} open high/critical issues.')
    first = (f'<h1>{soc} status</h1><p class="mut">Test camera: {esc(e["test_camera"])}. Plan group {e["plan_order"]} of 8 ({esc(e["plan_group"])}).</p>'
             f'<div class="three"><div class="card"><h2>How far</h2><p class="big">{esc(s["step"][1])}</p>{bar_html(s["step"][2], plan)}'
             f'<p>Flow test (emulator): <b>{"not measured" if flows is None else ("present" if soc in flows else "absent")}</b></p>'
             f'<p class="src">Source: plan, set {esc(e["step"]["date"])}. {esc(e["step"]["source"])}</p></div>'
             f'<div class="card"><h2>What is missing</h2><ul>{"".join(f"<li>{x}</li>" for x in miss)}</ul></div>'
             f'<div class="card"><h2>Runs stable?</h2><p>{badge(*s["box"][:2])}</p><p>{badge(*s["soak"][:2])}</p><p>{badge(*s["iss"])}</p></div></div>')
    # 1 picture result
    note = e.get("box_note")
    boxh = f'<p><b>{esc(note["text"][0].upper() + note["text"][1:])}</b> <span class="src">({esc(note["date"])})</span>. Last rated runs below.</p>' if note else ""
    if box_runs:
        li = ""
        for r in box_runs:
            k, w = box_words(r)
            li += (f'<li>{r["lamp"]} K, {esc(r["date"])}: {badge(k, w)} better {r["better"]} / equal {r["equal"]}'
                   f'{" (re-rated)" if r["rerated"] else ""} &ndash; <a href="../lightbox/{esc(r["file"])}">report</a></li>')
        boxh += f'<ul>{li}</ul><p class="src">Source: light-box reports (json next to each report), newest per lamp colour, as of {esc(asof_box(box_runs))}. Camera: {esc(e["test_camera"])}. Vendor and open stack measured in the same box.</p>'
    elif not note:
        boxh = '<p>No rated light-box run for this chip: <b>open</b>.</p>'
    # 2 stability
    so = e["soak"]
    lines = []
    if so["passed"]:
        p = so["passed"]
        lines.append(f'<li><b>Passed</b>: 72 h without reset, ended {esc(p["end"][:10])} ({p["hours"]} h), version {esc(p["image"])}. <span class="src">Source: {esc(p["source"])}.</span></li>')
    else:
        lines.append("<li>No passed soak on record.</li>")
    run = s["soak"][2]
    if ctx["soak"] is None:
        lines.append("<li>Running now: not measured.</li>")
    elif run:
        lines.append(f'<li>Running now: {run.get("stable_days") or 0:.1f} d without reset (a pass needs 3 d). <span class="src">As of {esc(ctx["soak"]["asof"])}.</span></li>')
    else:
        lines.append("<li>No soak running now.</li>")
    iss = {i["n"]: i for i in (ctx["issues"] or [])}
    for n in so["unexplained"]:
        ti = esc(scrub(iss[n]["title"])) if n in iss else "unexplained reset"
        lines.append(f'<li>Known unexplained reset: <a href="https://github.com/{REPO}/issues/{n}">#{n}</a> {ti}</li>')
    sh = f'<ul>{"".join(lines)}</ul>'
    # 3 issues
    if st is None:
        ih = "<p>Issue data not available: <b>not measured</b>.</p>"
    else:
        lst = ""
        for sv in ("critical", "high", "medium"):
            if st["by"][sv]:
                lst += f'<h3 class="small">Open {sv} ({len(st["by"][sv])})</h3><ul>' + "".join(
                    f'<li><a href="{esc(i["url"])}">#{i["n"]}</a> {esc(scrub(i["title"]))}</li>' for i in sorted(st["by"][sv], key=lambda i: i["n"])) + "</ul>"
        ih = (f'<p>Open {st["open"]}: high/critical {len(st["by"]["critical"]) + len(st["by"]["high"])}, medium {len(st["by"]["medium"])}, '
              f'low {len(st["by"]["low"])}, unrated {len(st["by"]["unrated"])}. Closed {st["closed"]}.</p>{lst or "<p>No open critical/high/medium issues.</p>"}'
              f'<p class="src">Source: public issues with label soc:{soc} (issue list API). Issues without a soc label are not counted.</p>')
    # 4 code
    files = code_info(ctx["otx"], e["driver_dirs"])
    if files is None:
        ch = "<p>Source tree not read: <b>not measured</b>.</p>"
    else:
        tot = sum(n for _, n in files)
        big = sorted([f for f in files if f[1] >= BIG], key=lambda f: -f[1])
        ch = (f'<dl><dt>Driver files</dt><dd>{len(files)} C files, {num(tot)} lines</dd>'
              f'<dt>Big files (&ge; {BIG})</dt><dd>{"; ".join(f"{esc(os.path.basename(f))} {num(n)}" for f, n in big) or "none"}</dd></dl>')
    fl = "not measured" if flows is None else ("present" if soc in flows else "absent")
    ch += f'<dl><dt>Flow test (emulator)</dt><dd>{fl}</dd>'
    ch += f'<dt>Result-test share of stock code</dt><dd>{(str(share["percent"]) + " % <span class=src>(" + esc(share["source"]) + ", " + esc(share["date"]) + ")</span>") if share else "not measured"}</dd>'
    ch += f'<dt>Machine-like functions</dt><dd>{ml_text(m)} <span class="src">({esc(m["source"])}, {esc(m["date"])})</span></dd></dl>'
    com = commits(ctx["otx"], e["driver_dirs"])
    cl = ("<p>not measured</p>" if com is None else "<ul>" + "".join(f'<li>{esc(d)} <code>{esc(h)}</code> {esc(scrub(t)[:110])}</li>' for d, h, t in com) + "</ul>")
    notes = "".join(f"<li>{esc(n)}</li>" for n in e["notes"])
    body = (first + f'<div class="sec"><h2>1. Picture result (light box, vendor vs open)</h2>{boxh}</div>'
            f'<div class="sec"><h2>2. Stability (72 h soak)</h2>{sh}</div>'
            f'<div class="sec"><h2>3. Open issues</h2>{ih}</div>'
            f'<div class="sec"><h2>4. Code and tests</h2>{ch}<h3 class="small">Last driver changes</h3>{cl}'
            f'<p class="src">Source: open-tx-isp next, git log of the driver directory.</p></div>'
            + (f'<div class="sec"><h2>Notes</h2><ul>{notes}</ul></div>' if notes else ""))
    return page(f"{soc} status", body)


def render(ctx):
    files = {"index.html": overview(ctx)}
    for soc in SOCS:
        files[f"{soc.lower()}.html"] = chip_page(ctx, soc)
    return files


def check_out(files):
    bad = []
    for n, t in files.items():
        txt = re.sub(r"<style>.*?</style>", "", t, flags=re.S)
        m = FORBIDDEN.search(txt)
        if m:
            bad.append(f"{n}: forbidden text {m.group(0)!r}")
        if re.search(r"<script|https?://(?!github\.com/Lu-Fi/)", txt, re.I):
            bad.append(f"{n}: external reference or script")
    return bad


def main(argv):
    a = {"data": os.path.join(ROOT, "docs/status/soc-status.json"), "issues": None, "otx": None, "offline": False,
         "lightbox": os.path.join(ROOT, "docs/lightbox"), "soak": os.path.join(ROOT, "docs/status/soak.json")}
    out, check, i = None, False, 0
    while i < len(argv):
        x = argv[i]
        if x == "--check":
            check = True
        elif x == "--offline":
            a["offline"] = True
        elif x in ("--otx", "--issues", "--data"):
            i += 1
            a[x[2:]] = argv[i]
        elif x.startswith("-"):
            sys.exit(__doc__)
        else:
            out = x
        i += 1
    if check:
        a["offline"] = True
        a["otx"] = None
    ctx = ctx_load(a)
    if ctx["errs"]:
        print("\n".join("soc-status.json: " + e for e in ctx["errs"]))
        return 1
    files = render(ctx)
    bad = check_out(files)
    if bad:
        print("\n".join(bad))
        return 1
    if check:
        # determinism + every SoC has a page and a card
        if files != render(ctx_load(a)):
            print("render is not deterministic")
            return 1
        for soc in SOCS:
            if f'href="{soc.lower()}.html"' not in files["index.html"]:
                print("overview misses", soc)
                return 1
        print(f"soc-status: ok ({len(files)} pages)")
        return 0
    if not out:
        sys.exit(__doc__)
    os.makedirs(out, exist_ok=True)
    for n, t in files.items():
        p = os.path.join(out, n)
        if not os.path.exists(p) or open(p, encoding="utf-8").read() != t:
            open(p, "w", encoding="utf-8").write(t)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
