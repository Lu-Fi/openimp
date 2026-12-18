#!/usr/bin/env python3
"""Split the still machine-lifted driver functions of every SoC into two classes (de-lift inventories, heuristic, no per-function judging).

  rename-only : class machine, but no goto, no raw memory access, no magic address and >= 2 register-style names (a0..a3, v0, s0.., t0..)
                for params / locals: otherwise structured code that mostly needs renaming
  really machine: every other machine function

Input: DIR/<soc>/INVENTORY.tsv of the de-lift loop (columns class regvar rawmem gotos magic scope); common-scope rows are not counted,
as in the card total.   Usage: delift_machine_split.py DIR [--update docs/status/driver_port.json] [--samples N]
--update stores machine_rename_only / machine_really per SoC (the pages show them as a footnote line)."""
import argparse, csv, json, os


def split(inv):
    a, b = [], []
    for r in csv.DictReader(open(inv, encoding="utf-8"), delimiter="\t"):
        if r.get("scope", "soc") == "common" or r["class"] != "machine":
            continue
        ro = int(r["rawmem"]) == 0 and int(r["gotos"]) == 0 and int(r["magic"]) == 0 and int(r["regvar"]) >= 2
        (a if ro else b).append(r["function"])
    return a, b


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--update")
    ap.add_argument("--samples", type=int, default=0)
    o = ap.parse_args()
    d = json.load(open(o.update)) if o.update else None
    print("| SoC | rename-only | really machine | machine total |\n|---|---|---|---|")
    for soc in sorted(os.listdir(o.dir)):
        f = os.path.join(o.dir, soc, "INVENTORY.tsv")
        if soc == "common" or not os.path.isfile(f):
            continue
        a, b = split(f)
        print("| %s | %d | %d | %d |" % (soc.upper(), len(a), len(b), len(a) + len(b)))
        if o.samples:
            print("  rename-only: %s\n  really machine: %s" % (", ".join(a[:o.samples]), ", ".join(b[:o.samples])))
        if d and soc.upper() in d["readable"]:
            d["readable"][soc.upper()].update(machine_rename_only=len(a), machine_really=len(b))
    if d:
        json.dump(d, open(o.update, "w"), indent=1, ensure_ascii=False)
        open(o.update, "a").write("\n")
