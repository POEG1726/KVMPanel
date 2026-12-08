#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# GTCRN export: weights for the C port and PyTorch reference vectors.
# Created on Dec 07, 2026
# Author: @POEG1726
#
# Loads the upstream streaming GTCRN (github.com/Xiaobin-Rong/gtcrn 502ebfa,
# MIT) with the DNS3 checkpoint, folds every BatchNorm into the convolution
# before it, rewrites the transposed 1x1 / depthwise convolutions as plain
# convolutions, and writes the flat float list in the order of
# struct gtcrn_weights (gtcrn.h). It also runs the streaming model frame by
# frame and stores input and output spectra for gtcrn_test.
#
#   python export.py weights OUT.c          write the weight table
#   python export.py vectors DIR [WAV]      write DIR/spec_in.f32, spec_out.f32,
#                                           DIR/layers.f32 (first frames)
# Run with the torch venv: ~/work/KVMPanel/build/gtcrn-venv/bin/python
import os
import sys

import numpy as np
import torch

UP = os.environ.get('GTCRN_UPSTREAM',
                    os.path.expanduser('~/work/KVMPanel/upstream/gtcrn'))
sys.path.insert(0, os.path.join(UP, 'stream'))
from gtcrn import GTCRN  # noqa: E402  (upstream stream/gtcrn.py, offline model)
from gtcrn_stream import StreamGTCRN  # noqa: E402
from modules.convert import convert_to_stream  # noqa: E402

CKPT = os.path.join(UP, 'checkpoints', 'model_trained_on_dns3.tar')
DEBUG_FRAMES = 4


def load():
    model = GTCRN().eval()
    model.load_state_dict(torch.load(CKPT, map_location='cpu')['model'])
    stream = StreamGTCRN().eval()
    convert_to_stream(stream, model)
    return model, stream


def bn_fold(bn):
    """(scale, shift) with bn(x) = scale * x + shift."""
    s = bn.weight / torch.sqrt(bn.running_var + bn.eps)
    return s, bn.bias - bn.running_mean * s


def conv_bn(w, b, bn):
    """Fold bn into a conv whose output channel is dim 0 of w."""
    s, t = bn_fold(bn)
    return w * s.reshape(-1, *([1] * (w.dim() - 1))), b * s + t


def prelu(act):
    assert act.weight.numel() == 1
    return [act.weight]


def gru(g, rev=False):
    sfx = '_reverse' if rev else ''
    return [getattr(g, 'weight_ih_l0' + sfx), getattr(g, 'weight_hh_l0' + sfx),
            getattr(g, 'bias_ih_l0' + sfx), getattr(g, 'bias_hh_l0' + sfx)]


def gtconv(blk, deconv):
    """struct gtcrn_gtconv: pc1 (16x24), a1, dc (16x3x3), a2, pc2 (8x16), tra, fc."""
    if deconv:
        # ConvTranspose 1x1: weight (in, out, 1, 1) -> conv (out, in).
        w1 = blk.point_conv1.weight[:, :, 0, 0].t()
        w2 = blk.point_conv2.weight[:, :, 0, 0].t()
        dc = blk.depth_conv.ConvTranspose2d  # already a flipped Conv2d
    else:
        w1 = blk.point_conv1.weight[:, :, 0, 0]
        w2 = blk.point_conv2.weight[:, :, 0, 0]
        dc = blk.depth_conv.Conv2d
    w1, b1 = conv_bn(w1, blk.point_conv1.bias, blk.point_bn1)
    wd, bd = conv_bn(dc.weight[:, 0], dc.bias, blk.depth_bn)
    w2, b2 = conv_bn(w2, blk.point_conv2.bias, blk.point_bn2)
    return ([w1, b1] + prelu(blk.point_act) + [wd, bd] + prelu(blk.depth_act)
            + [w2, b2] + gru(blk.tra.att_gru) + [blk.tra.att_fc.weight, blk.tra.att_fc.bias])


def dpgrnn(d):
    out = []
    for r in (d.intra_rnn.rnn1, d.intra_rnn.rnn2):  # [group][dir]
        out += gru(r) + gru(r, rev=True)
    out += [d.intra_fc.weight, d.intra_fc.bias, d.intra_ln.weight, d.intra_ln.bias]
    out += gru(d.inter_rnn.rnn1) + gru(d.inter_rnn.rnn2)
    out += [d.inter_fc.weight, d.inter_fc.bias, d.inter_ln.weight, d.inter_ln.bias]
    return out


def tensors(stream):
    """Every weight tensor in struct gtcrn_weights order."""
    enc, dec = stream.encoder.en_convs, stream.decoder.de_convs
    t = []
    for blk in enc[:2]:  # conv (out, in/g, 1, 5)
        w, b = conv_bn(blk.conv.weight[:, :, 0], blk.conv.bias, blk.bn)
        t += [w, b] + prelu(blk.act)
    for blk in enc[2:]:
        t += gtconv(blk, False)
    t += dpgrnn(stream.dpgrnn1) + dpgrnn(stream.dpgrnn2)
    for blk in dec[:3]:
        t += gtconv(blk, True)
    # Transposed convs keep (in, out/g, 5); bn scales the out channel (dim 1).
    blk = dec[3]
    s, sh = bn_fold(blk.bn)
    t += [blk.conv.weight[:, :, 0] * s.reshape(2, 8)[blk_groups(16, 2)].reshape(16, 8, 1),
          blk.conv.bias * s + sh] + prelu(blk.act)
    blk = dec[4]
    s, sh = bn_fold(blk.bn)
    t += [blk.conv.weight[:, :, 0] * s.reshape(1, 2, 1), blk.conv.bias * s + sh]
    return t


def blk_groups(cin, groups):
    """Row index into an (groups, cout/g) table for each input channel."""
    return torch.arange(cin) // (cin // groups)


def erb_table(stream):
    """Sparse ERB: per band first bin (relative to bin 65) and coefficients."""
    m = stream.erb.erb_fc.weight.detach().numpy()  # (64, 192)
    start, length, coef = [], [], []
    for row in m:
        nz = np.nonzero(row)[0]
        start.append(int(nz[0]))
        length.append(int(nz[-1] - nz[0] + 1))
        coef += [float(v) for v in row[nz[0]:nz[-1] + 1]]
    return start, length, coef


def fmt(vals, per=6):
    s = ['%.9g' % v for v in vals]
    return ',\n'.join('\t' + ', '.join(s[i:i + per]) for i in range(0, len(s), per))


def write_weights(out):
    _, stream = load()
    with torch.no_grad():
        flat = torch.cat([x.detach().reshape(-1).float() for x in tensors(stream)])
    start, length, coef = erb_table(stream)
    with open(out, 'w') as f:
        f.write('// SPDX-License-Identifier: GPL-2.0-only AND MIT\n')
        f.write('/*\n * Generated by software/firmware/gtcrn/export.py - do not edit.\n')
        f.write(' * GTCRN DNS3 weights, github.com/Xiaobin-Rong/gtcrn 502ebfa\n')
        f.write(' * checkpoints/model_trained_on_dns3.tar, MIT License,\n')
        f.write(' * Copyright (c) 2024 Rong Xiaobin. BatchNorm folded.\n */\n')
        f.write('#include "gtcrn.h"\n\n')
        f.write('#define N_FLOATS %d\n' % flat.numel())
        f.write('_Static_assert(sizeof(struct gtcrn_weights) == N_FLOATS * sizeof(float),\n'
                '\t       "export.py order does not match struct gtcrn_weights");\n\n')
        f.write('static const union {\n\tfloat f[N_FLOATS];\n\tstruct gtcrn_weights w;\n}'
                ' table GTCRN_RODATA = { {\n%s\n} };\n\n' % fmt(flat.tolist()))
        f.write('const struct gtcrn_weights *const gtcrn_dns3 = &table.w;\n\n')
        f.write('const unsigned char gtcrn_erb_start[GTCRN_ERB_BANDS] = {\n%s\n};\n'
                % fmt(start, 16))
        f.write('const unsigned char gtcrn_erb_len[GTCRN_ERB_BANDS] = {\n%s\n};\n'
                % fmt(length, 16))
        f.write('const float gtcrn_erb_coef[%d] GTCRN_RODATA = {\n%s\n};\n'
                % (len(coef), fmt(coef)))
    print('%s: %d weights, %d ERB coefficients' % (out, flat.numel(), len(coef)))


def write_vectors(d, wav):
    import soundfile as sf
    model, stream = load()
    x = torch.from_numpy(sf.read(wav, dtype='float32')[0])
    spec = torch.stft(x, 512, 256, 512, torch.hann_window(512).pow(0.5),
                      return_complex=False)[None]  # (1, 257, T, 2)
    nt = spec.shape[2]
    conv = torch.zeros(2, 1, 16, 16, 33)
    tra = torch.zeros(2, 3, 1, 1, 16)
    inter = torch.zeros(2, 1, 33, 16)
    layers = []
    hooks = []

    def grab(m, inp, out):
        if len(layers) < DEBUG_FRAMES * 100:
            o = out[0] if isinstance(out, tuple) else out
            layers.append(o.detach().reshape(-1).clone())

    mods = list(stream.encoder.en_convs) + [stream.dpgrnn1, stream.dpgrnn2] \
        + list(stream.decoder.de_convs)
    outs = []
    with torch.no_grad():
        for t in range(nt):
            if t < DEBUG_FRAMES:
                hooks = [m.register_forward_hook(grab) for m in mods]
            y, conv, tra, inter = stream(spec[:, :, t:t + 1], conv, tra, inter)
            for h in hooks:
                h.remove()
            hooks = []
            outs.append(y)
        y = torch.cat(outs, dim=2)
        y_off = model(spec)
    os.makedirs(d, exist_ok=True)
    # Frame-major: (T, 257, 2).
    spec[0].permute(1, 0, 2).numpy().astype('<f4').tofile(os.path.join(d, 'spec_in.f32'))
    y[0].permute(1, 0, 2).numpy().astype('<f4').tofile(os.path.join(d, 'spec_out.f32'))
    torch.cat(layers).numpy().astype('<f4').tofile(os.path.join(d, 'layers.f32'))
    print('%s: %d frames, %d layer outputs (%d floats each frame), '
          'stream vs offline max %.3g, peak |out| %.3g'
          % (d, nt, len(layers), sum(l.numel() for l in layers) // DEBUG_FRAMES,
             (y - y_off).abs().max().item(), y.abs().max().item()))


if __name__ == '__main__':
    if len(sys.argv) >= 3 and sys.argv[1] == 'weights':
        write_weights(sys.argv[2])
    elif len(sys.argv) >= 3 and sys.argv[1] == 'vectors':
        write_vectors(sys.argv[2], sys.argv[3] if len(sys.argv) > 3
                      else os.path.join(UP, 'test_wavs', 'mix.wav'))
    else:
        print(__doc__ if __doc__ else 'usage: export.py weights OUT.c | vectors DIR [WAV]')
        sys.exit(2)
