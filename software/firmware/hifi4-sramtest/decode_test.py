#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# hifi4-sramtest decode_test.py
# Created on Dec 07, 2026
# Author: @POEG1726
#
# The ISS backs every address, so it can never show a mirror or a missing
# bank end. This test replays the firmware's phase A/B order (sramtest.c)
# on memory models and checks the per-bank conclusion of decode.py:
#   python3 decode_test.py
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import decode  # noqa: E402


SEED = 0x1234abcd
MAIN = [0x00420000, 0x00427ffc, 0x00428000, 0x0042fffc, 0x00430000, 0x00437ffc,
        0x0043fffc, 0x00440000, 0x00447ffc, 0x00448000, 0x0044fffc, 0x00450000,
        0x00457ffc, 0x0045fffc]
CTRL = 0x4fc03080
POINTS = [CTRL] + MAIN + [0x00420000 + k * 0x400 for k in range(256)]
M32 = 0xffffffff


def pat(a):
    return ((a ^ 0x5a5aa5a5) + SEED) & M32


class Model:
    def __init__(self, kind):
        self.kind, self.cells = kind, {}

    def cell(self, a):
        """Cell key, 'fault' or 'zero'."""
        if a == CTRL:
            return a
        bank, off = a & ~0x1ffff, a & 0x1ffff
        if self.kind == 'full':
            return a
        if off < 0x8000:
            return a
        if self.kind == 'mirror32':
            return bank | (off & 0x7fff)
        return self.kind  # 'fault' or 'zero'

    def read(self, a):
        c = self.cell(a)
        if c == 'fault':
            return None
        if c == 'zero':
            return 0
        return self.cells.get(c, 0xdeadbeef)

    def write(self, a, v):
        c = self.cell(a)
        if c == 'fault':
            return False
        if c != 'zero':
            self.cells[c] = v
        return True


def run(kind):
    """Return the decoded {addr: word} result area for one memory model."""
    m = Model(kind)
    mem = {}
    H = 0x4fc02000
    mem[H] = 0x31545253
    mem[H + 8] = 2
    mem[H + 12] = 15
    mem[H + 16] = 256
    mem[H + 20] = 0
    mem[H + 40] = SEED

    def entry(i):
        return 0x4fc02400 + (i - 15) * 12 if 15 <= i < 271 else 0x4fc02040 + i * 40

    failed = set()
    w0 = SEED ^ 0xa55a5a5a
    for i, a in enumerate(POINTS):
        e = entry(i)
        sweep = i >= 15
        mem[e], mem[e + 4] = a, 0
        rdi = 8 if sweep else 20
        v = m.read(a)
        if v is None or not m.write(a, w0):
            mem[e + 4] |= 1 if v is None else 2
            failed.add(i)
            continue
        v = m.read(a)
        mem[e + rdi] = v
        if v != w0:
            mem[e + 4] |= 4
    done = []
    for i, a in enumerate(POINTS):
        if i in failed:
            continue
        m.write(a, pat(a))
        done.append(i)
    pats = {POINTS[i] for i in done}
    for i in done:
        a = POINTS[i]
        e = entry(i)
        v = m.read(a)
        mem[e + (8 if i >= 15 else 20)] = v
        if v != pat(a):
            mem[e + 4] |= 4
            inv = ((v - SEED) & M32) ^ 0x5a5aa5a5
            if inv in pats:
                mem[e + 4] |= 8
                if i < 15:
                    mem[e + 32] = inv
    return mem


EXPECT = {
    'full': ("all 128 KiB distinct", "all 128 KiB distinct"),
    'mirror32': ("32 distinct 1 KiB cells; 96 words mirrored, period 0x8000",
                 "32 distinct 1 KiB cells; 96 words mirrored, period 0x8000"),
    'fault': ("0x00420000..0x00427fff clean (32 KiB); 96 fault from 0x00428000",
              "0x00440000..0x00447fff clean (32 KiB); 96 fault from 0x00448000"),
    'zero': ("clean (32 KiB); 96 read junk from 0x00428000",
             "clean (32 KiB); 96 read junk from 0x00448000"),
}


def main():
    bad = 0
    for kind, want in EXPECT.items():
        mem = run(kind)
        # Round-trip through the dump format decode.py reads.
        with tempfile.NamedTemporaryFile('w', delete=False) as f:
            for a in sorted(mem):
                f.write('0x%08x 0x%08x\n' % (a, mem[a]))
        lines = decode.bank_conclusions(decode.load_words(f.name), 0x4fc02000)
        os.unlink(f.name)
        for line, sub in zip(lines, want):
            ok = sub in line
            bad += not ok
            print("%-8s %s  %s" % (kind, "ok  " if ok else "FAIL", line))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
