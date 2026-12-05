#!/usr/bin/env python3
"""Decode an rstdiag.ko record (#1228): rstdiag_read.py REC.bin [CPSPR-hex]
REC.bin = 16 KB read from the record address after the reset, e.g.
  ssh root@CAM 'dd if=/dev/mem bs=4096 skip=$((PHYS/4096)) count=4' > rec.bin
CPSPR (T32/PRJ007 only, rstdiag cpspr=1): devmem 0x10000034 before rstdiag is loaded again."""
import struct, sys

REASONS = {0: "undef", 1: "PANIC", 2: "OOPS", 3: "EMERG", 4: "RESTART", 5: "HALT", 6: "POWEROFF"}


def cpspr_verdict(v):
    if v == 0xa5000001:
        return "ARMED survived: no kernel restart path ran -> hardware WDT bite (CPU/bus stuck, IRQs off busy-wait)"
    if v == 0x3535:
        return "REBOOT_SIGNATURE: kernel restart path (reboot, sysrq-b or panic=N restart)"
    return "unknown value (rstdiag not loaded in that boot?)"


def main():
    b = open(sys.argv[1], "rb").read()
    if len(sys.argv) > 2:
        v = int(sys.argv[2], 16)
        print("CPSPR 0x%08x: %s" % (v, cpspr_verdict(v)))
    magic, seq, reason, ln, epc, ra, badv, cause = struct.unpack_from("<8I", b, 0)
    if magic != 0x52535444:
        print("no record (magic 0x%08x): no panic/oops/emerg dump in the last boot, or the area was reused" % magic)
        return 1
    comm = b[32:48].split(b"\0")[0].decode("latin-1")
    print("record: dump #%d reason=%s comm=%s" % (seq, REASONS.get(reason, reason), comm))
    if epc:
        print("die(): epc=0x%08x ra=0x%08x badvaddr=0x%08x cause=0x%08x (exccode %d)" % (epc, ra, badv, cause, (cause >> 2) & 31))
    print(b[64:64 + ln].decode("latin-1", "replace"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
