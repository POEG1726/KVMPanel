#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# hifi4-sramtest decode.py
# Created on Dec 07, 2026
# Author: @POEG1726
#
# Host/board decoder for the HiFi4 SRAM probe result area. Input is a plain
# text dump of "Pmem[0xADDR] = 0xVALUE" lines (the ISS command loop
# "info mem" format) or of "<hexaddr> <hexvalue>" pairs; sram-test.sh and the
# simulator harness produce that format with devmem or "info mem". Layout is
# defined authoritatively in sramtest.c.
import re
import sys

MAGIC_SRT1 = 0x31545253
MAGIC_SRTP = 0x54505253
F_FR, F_FW, F_MM, F_AL, F_WK, F_SK = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20
OPNAME = {1: "read", 2: "write", 3: "verify-read", 4: "pattern-write",
          5: "pattern-read", 6: "alias-M1-write", 7: "alias-M2-write",
          8: "alias-base-read", 9: "walk1-write", 10: "walk1-read",
          11: "walk0-write", 12: "walk0-read"}
STATE = {0: "none/booting", 1: "RUNNING", 2: "DONE", 3: "HALTED (KVEX)"}
RE = re.compile(r'(0x[0-9a-fA-F]+)\D+(0x[0-9a-fA-F]+|\d+)')


def load_words(path):
    """Parse the dump into {addr: value}."""
    mem = {}
    with open(path) as f:
        for line in f:
            m = RE.search(line)
            if m:
                mem[int(m.group(1), 16) & ~3] = int(m.group(2), 0) & 0xffffffff
    return mem


def pat_owner(value, seed):
    """Invert the phase-B pattern (addr ^ 0x5a5aa5a5) + seed."""
    return ((value - seed) & 0xffffffff) ^ 0x5a5aa5a5


BANKS = (("DRAM0", 0x00420000), ("DRAM1", 0x00440000))
BANK_SIZE = 0x20000


def bank_conclusions(mem, base):
    """One line per bank from the 1 KiB sweep (phase-B readbacks).

    Every sweep word holds the pattern of the last address written to its
    cell, so the owner of each readback names the cell: the number of
    distinct owners is the number of distinct 1 KiB-grid cells, whether the
    rest of the bank mirrors, faults or reads junk.
    """
    seed = w(mem, base + 40, 0)
    ns = w(mem, base + 16) or 0
    entries = []
    for i in range(ns):
        e = base + 0x400 + 12 * i
        addr, flags, rb = (w(mem, e + 4 * k) for k in range(3))
        if addr is None or flags is None:
            break
        entries.append((addr, flags, rb))
    probed = {a for a, _, _ in entries}
    lines = []
    for name, lo in BANKS:
        rows = [r for r in entries if lo <= r[0] < lo + BANK_SIZE]
        if not rows:
            lines.append("%s: no sweep data" % name)
            continue
        own, owners, mirror, faults, junk, skipped = [], set(), [], [], [], []
        for addr, flags, rb in rows:
            if flags & F_SK:
                skipped.append(addr)
            elif flags & (F_FR | F_FW):
                faults.append(addr)
            elif rb is not None and pat_owner(rb, seed) == addr:
                own.append(addr)
                owners.add(addr)
            elif rb is not None and pat_owner(rb, seed) in probed:
                mirror.append((addr, pat_owner(rb, seed)))
                owners.add(pat_owner(rb, seed))
            else:
                junk.append((addr, rb))
        top = lo
        while top in own:
            top += 0x400
        if len(own) == len(rows):
            lines.append("%s: all %d KiB distinct on the 1 KiB grid, no "
                         "faults, no mirrors" % (name, len(rows)))
            continue
        msg = "%s: %d distinct 1 KiB cells" % (name, len(owners))
        if top > lo:
            msg += ", 0x%08x..0x%08x clean (%d KiB)" % (lo, top - 1,
                                                       (top - lo) >> 10)
        if mirror:
            # The smallest positive owner distance is the mirror period.
            d = min(abs(o - a) for a, o in mirror)
            a, o = next(m for m in mirror if abs(m[1] - m[0]) == d)
            msg += "; %d words mirrored, period 0x%x (0x%08x holds the " \
                   "value written to 0x%08x)" % (len(mirror), d, a, o)
        if faults:
            msg += "; %d fault from 0x%08x" % (len(faults), min(faults))
        if junk:
            a, rb = min(junk)
            msg += "; %d read junk from 0x%08x (0x%08x)" % (len(junk), a,
                                                          rb or 0)
        if skipped:
            msg += "; %d skipped from 0x%08x" % (len(skipped), min(skipped))
        lines.append(msg)
    return lines


def w(mem, addr, default=None):
    return mem.get(addr & ~3, default)


def flagstr(flags):
    names = []
    for bit, name in ((F_FR, "fault-read"), (F_FW, "fault-write"),
                      (F_MM, "mismatch"), (F_AL, "alias"),
                      (F_WK, "walk-fail"), (F_SK, "skipped")):
        if flags & bit:
            names.append(name)
    return ",".join(names) if names else "ok"


def fault_word(mem, base, stride, i):
    """Cause/excvaddr are main-entry words 2/3; sweep entries have none."""
    if stride < 8:
        return None, None
    return w(mem, base + stride * i + 8), w(mem, base + stride * i + 12)


def result_text(mem, base, stride, i, addr):
    flags = w(mem, base + stride * i + 4, 0)
    if flags is None:
        return "??"
    if flags & F_SK:
        return "skipped"
    if (flags & (F_FR | F_FW)) == (F_FR | F_FW):
        return "no memory: fault on read and write"
    if flags & F_FR:
        return "no memory / faulted on read"
    if flags & F_FW:
        return "no memory / faulted on write"
    if flags & F_AL:
        return "alias/mirror of another address"
    if flags & F_MM:
        return "mismatch (readback != written)"
    if flags & F_WK:
        wo = w(mem, base + stride * i + 24, 0)
        wz = w(mem, base + stride * i + 28, 0)
        return "bit errors: ones mask 0x%08x, zeros mask 0x%08x" % (wo, wz)
    return "ok"


def main():
    if len(sys.argv) < 2:
        print("usage: decode.py <dumpfile> [result_base_hex]", file=sys.stderr)
        return 2
    mem = load_words(sys.argv[1])
    base = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0x4fc02000

    magic = w(mem, base)
    print("== header @0x%08x ==" % base)
    if magic != MAGIC_SRT1:
        print("  magic 0x%08x (not SRT1): firmware did not initialize the "
              "result area (booting or crashed)" % (magic or 0,))
    print("  version   %s" % w(mem, base + 4))
    print("  state     %s" % STATE.get(w(mem, base + 8, 0), "?"))
    print("  n_main/sweep/alias %s / %s / %s" % (w(mem, base + 12),
                                                 w(mem, base + 16),
                                                 w(mem, base + 20)))
    op = w(mem, base + 32, 0)
    print("  step      #%s addr 0x%08x op %s(%s)" % (
        w(mem, base + 24), w(mem, base + 28, 0) or 0, op,
        OPNAME.get(op, "?")))
    print("  heartbeat %s  seed 0x%08x  skip_lo 0x%08x" % (
        w(mem, base + 36), w(mem, base + 40, 0) or 0,
        w(mem, base + 44, 0) or 0))

    print("== main entries ==")
    print("  %-10s %-22s %-9s %-10s %s" % ("addr", "result", "exccause",
                                           "written", "readback"))
    for i in range(w(mem, base + 12) or 0):
        e = base + 0x40 + 40 * i
        addr = w(mem, e, 0)
        if addr is None:
            break
        cause, _ = fault_word(mem, base + 0x40, 40, i)
        alias = w(mem, e + 32, 0)
        line = "  0x%08x %-22s %-9s 0x%08x  0x%08x" % (
            addr, result_text(mem, base + 0x40, 40, i, addr),
            "-" if cause in (None, 0xffffffff) else "0x%x" % cause,
            w(mem, e + 16, 0) or 0, w(mem, e + 20, 0) or 0)
        if alias:
            line += "  alias_of 0x%08x" % alias
        print(line)

    print("== sweep (1 KiB grid, ok = read back its own pattern) ==")
    ns = w(mem, base + 16) or 0
    run, start = 0, None
    for i in range(ns):
        e = base + 0x400 + 12 * i
        addr = w(mem, e, 0)
        res = result_text(mem, base + 0x400, 12, i, addr)
        if addr is None:
            break
        if res == "ok":
            if run == 0:
                start = addr
            run += 1
        else:
            if run:
                print("  0x%08x..0x%08x ok (%d KiB)" % (
                    start, start + (run - 1) * 0x400, run))
            run = 0
            print("  0x%08x %s" % (addr, res))
    if run:
        print("  0x%08x..0x%08x ok (%d KiB)" % (
            start, start + (run - 1) * 0x400, run))

    print("== alias pairs ==")
    for i in range(w(mem, base + 20) or 0):
        e = base + 0x1000 + 16 * i
        target, delta, flags, rb = (w(mem, e + j * 4, 0) for j in range(4))
        if target is None:
            break
        if not delta:
            print("  target 0x%08x: phase not run" % target)
            continue
        tag = "BASE MIRRORED (alias at this offset)" if flags & F_AL else \
            ("faults %s" % flagstr(flags) if flags else "distinct")
        print("  target 0x%08x (+0x%x): base readback 0x%08x -> %s" % (
            target, delta, rb or 0, tag))

    print("== conclusion ==")
    for line in bank_conclusions(mem, base):
        print("  " + line)

    print("== exception records ==")
    kvex = w(mem, 0x4fc00f00)
    if kvex == 0x5845564b:
        print("  KVEX: vector 0x%x EXCCAUSE %d EPC1 0x%08x EXCVADDR 0x%08x "
              "DEPC 0x%08x" % tuple(w(mem, 0x4fc00f00 + 4 * k, 0)
                                    for k in range(1, 6)))
    else:
        print("  no KVEX record (0x%08x)" % (kvex or 0,))
    kind = w(mem, 0x4fc00f40)
    if kind:
        print("  last probe fault: kind %d EXCCAUSE %d EXCVADDR 0x%08x "
              "EPC1 0x%08x" % tuple(w(mem, 0x4fc00f40 + 4 * k, 0)
                                    for k in range(4)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
