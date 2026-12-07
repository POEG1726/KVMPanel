#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Per-frame layers, MACs and parameters of upstream gtcrn.py (502ebfa), counted by hand.

Streaming frame: T = 1, F = 257 bins (n_fft 512, hop 256, 16 kHz, 62.5 frames/s).
MACs count convolution, linear and GRU multiply-accumulates only (no BatchNorm,
activations, LayerNorm or elementwise ops).  Parameters include BatchNorm
gamma/beta, PReLU (one shared slope) and LayerNorm gamma/beta, but not the
ERB filter matrices, which are fixed buffers.
"""
FRAME_RATE = 16000 / 256

rows = []


def add(name, shape_in, shape_out, macs, params):
    rows.append((name, shape_in, shape_out, macs, params))


def gru(i, h, bidir=False):
    d = 2 if bidir else 1
    return d * 3 * h * (i + h), d * (3 * h * (i + h) + 6 * h)


def conv(name, ci, co, k, fo, groups=1, deconv=False, fi=None):
    # Conv2d / ConvTranspose2d, kernel (1,k): MACs per output (conv) or per input (deconv) position
    pos = fi if deconv else fo
    macs = pos * co * (ci // groups) * k
    params = co * (ci // groups) * k + co + 2 * co + 1
    add(name, f"{ci}x{fi if fi else fo}", f"{co}x{fo}", macs, params)


def gt(name, f=33):
    ci = 16
    add(name + " sfe+pw1 24->16", f"8x{f}", f"16x{f}", 24 * 16 * f, 24 * 16 + 16 + 32 + 1)
    add(name + " dw 3x3", f"16x{f}", f"16x{f}", 16 * 9 * f, 16 * 9 + 16 + 32 + 1)
    add(name + " pw2 16->8", f"16x{f}", f"8x{f}", 16 * 8 * f, 16 * 8 + 8 + 16)
    m, p = gru(8, 16)
    add(name + " tra gru 8->16", "8", "16", m, p)
    add(name + " tra fc 16->8", "16", "8", 16 * 8, 16 * 8 + 8)


def dp(name, f=33):
    m, p = gru(8, 4, True)
    add(name + " intra gru 2x(8->4,bi) x33", f"{f}x16", f"{f}x16", 2 * m * f, 2 * p)
    add(name + " intra fc 16->16 x33", f"{f}x16", f"{f}x16", 16 * 16 * f, 16 * 16 + 16)
    add(name + " intra ln", f"{f}x16", f"{f}x16", 0, 2 * f * 16)
    m, p = gru(8, 8)
    add(name + " inter gru 2x(8->8) x33", f"{f}x16", f"{f}x16", 2 * m * f, 2 * p)
    add(name + " inter fc 16->16 x33", f"{f}x16", f"{f}x16", 16 * 16 * f, 16 * 16 + 16)
    add(name + " inter ln", f"{f}x16", f"{f}x16", 0, 2 * f * 16)


add("erb.bm (3 ch, 192->64, dense)", "3x257", "3x129", 3 * 192 * 64, 0)
conv("enc conv1 9->16 k5 s2", 9, 16, 5, 65, fi=129)
conv("enc conv2 16->16 k5 s2 g2", 16, 16, 5, 33, groups=2, fi=65)
for i in range(3):
    gt(f"enc gt{i} d={(1, 2, 5)[i]}")
dp("dpgrnn0")
dp("dpgrnn1")
for i in range(3):
    gt(f"dec gt{i} d={(5, 2, 1)[i]}")
conv("dec conv4 16->16 k5 s2 g2 (deconv)", 16, 16, 5, 65, groups=2, deconv=True, fi=33)
conv("dec conv5 16->2 k5 s2 (deconv)", 16, 2, 5, 129, deconv=True, fi=65)
add("erb.bs (2 ch, 64->192, dense)", "2x129", "2x257", 2 * 64 * 192, 0)

print("| layer | in | out | MAC/frame | params |\n|---|---|---|---:|---:|")
tm = tp = 0
for n, a, b, m, p in rows:
    print(f"| {n} | {a} | {b} | {m} | {p} |")
    tm += m
    tp += p
dense_erb = 3 * 192 * 64 + 2 * 64 * 192
print()
print(f"total MAC/frame incl. dense ERB: {tm}  -> {tm * FRAME_RATE / 1e6:.2f} M/s")
print(f"total MAC/frame without ERB:     {tm - dense_erb}  -> {(tm - dense_erb) * FRAME_RATE / 1e6:.2f} M/s")
print(f"learnable parameters: {tp}  -> {tp * 4 / 1024:.1f} KiB float32")
