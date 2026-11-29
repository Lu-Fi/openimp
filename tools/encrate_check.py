#!/usr/bin/env python3
"""encrate_check.py SOC LOG [--sensor N] - check an apitest 'encrate' run (#1001) against the vendor rule.

SOC t20|t21|t10|t30.  LOG holds the 'encrate: ...' lines of APITEST_CASES=encrate (device or QEMU).  The six
'above*' scenarios are scenarios 7..12 of tools/gop_t2x_model.py (the vendor IMP glue of T20 3.12.0 / T21 1.0.33
as read from the disassembly; T10 = the T20 library; T30 1.0.5 runs the same arithmetic in encoder_get_fps_mask,
with the T30 CreateChn rounding to num * den like T20): their IDR pictures must be the model's.  Scenario 'cbr'
(25 fps channel, GOP 50, sensor N): IDR every 2 s at the sensor rate (2 * N pictures), and the kbit/s it prints
(bytes at the sensor rate) are reported against the target.  Prints one line per scenario and 'encrate_check:
PASS|FAIL'.  Exit 1 on FAIL.
"""
import os
import re
import subprocess
import sys


def model(soc):
    here = os.path.dirname(os.path.abspath(__file__))
    out = subprocess.run([sys.executable, os.path.join(here, 'gop_t2x_model.py'),
                          't20' if soc in ('t10', 't20', 't30') else 't21'],
                         capture_output=True, text=True, check=True).stdout
    sc, cur = [], None
    for line in out.splitlines():
        if line.startswith('G '):
            cur = [tuple(int(x) for x in line.split()[1:]), None]
            sc.append(cur)
        elif line.startswith('I') and cur is not None:
            cur[1] = [int(x) for x in line.split()[1:]]
    return sc[6:12]


def main():
    a = sys.argv[1:]
    sensor = 15
    if '--sensor' in a:
        i = a.index('--sensor')
        sensor = int(a[i + 1])
        del a[i:i + 2]
    soc, log = a[0].lower(), a[1]
    want = model(soc)
    runs, cur = [], None
    for line in open(log, errors='replace'):
        m = re.search(r'encrate: (.*)', line)
        if not m:
            continue
        w = m.group(1).split()
        if w[0] == 'SC':
            cur = {'name': w[1], 'rate': w[2], 'gop': int(w[4]), 'idr': None, 'kbps': None}
            runs.append(cur)
        elif w[0] == 'I' and cur is not None:
            cur['idr'] = [int(x) for x in w[1:]]
        elif w[0] == 'B' and cur is not None:
            cur['kbps'], cur['target'], cur['pics'] = int(w[7]), int(w[9]), int(w[3])
    ok = True
    # guard (2026-11-29, #1001): the T30 black start (#216) codes black pictures until the ISP picture settles and
    # starts the live stream with an IDR at picture 1..8, so every GOP is shifted: a test fault, not a GOP result
    if soc == 't30' and any(r['idr'] and len(r['idr']) > 1 and 1 <= r['idr'][1] <= 8 and r['idr'][1] not in idr
                            for r, (g, idr) in zip([r for r in runs if r['name'].startswith('above')], want)):
        print('encrate_check: TEST-FAULT (T30 black start on: run the case with OPENIMP_T30_BLACK_START=0)')
        return 2
    above = [r for r in runs if r['name'].startswith('above')]
    if len(above) != len(want):
        print('encrate_check: %d above scenarios in the log, %d in the model' % (len(above), len(want)))
        ok = False
    for r, (g, idr) in zip(above, want):
        same = r['idr'] == idr
        ok &= same
        print('%-8s %s gop %d: IDR %s %s' % (r['name'], r['rate'], r['gop'],
              'equal to the vendor rule' if same else 'DIFFER: %s, vendor %s' % (r['idr'], idr),
              '' if r['kbps'] is None else '(%d kbit/s)' % r['kbps']))
    for r in runs:
        if r['name'] != 'cbr' or r['idr'] is None:
            continue
        d = sorted(set(b - a for a, b in zip(r['idr'], r['idr'][1:])))
        good = d == [2 * sensor]
        ok &= good
        print('cbr      IDR spacing %s (vendor %d), %s kbit/s, target %s, %s pictures' %
              (d, 2 * sensor, r['kbps'], r.get('target'), r.get('pics')))
    print('encrate_check: %s' % ('PASS' if ok and runs else 'FAIL'))
    return 0 if ok and runs else 1


sys.exit(main())
