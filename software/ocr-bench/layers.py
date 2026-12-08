# SPDX-License-Identifier: GPL-2.0-only
"""Enumerate the MAC-bearing layers (Conv / ConvTranspose / MatMul / Gemm) of the
PP-OCRv6 tiny det/rec models with full shape and stride parameters, so the HiFi4
int8 kernel benchmark (hifi4/bench_int8.c) can replay them on the simulator.

Shapes come from the same ONNX shape inference + ONNX Runtime fallback as count.py
(imported here), and the MAC rule is count.py's (see its docstring). The per-model
MAC totals printed here are computed with count.py's node_macs() and must equal
what count.py prints.

kind classification:
  std       Conv, group == 1, kernel > 1x1
  pointwise Conv, group == 1, kernel 1x1
  depthwise Conv, group == Cin == Cout
  grouped   Conv, any other group > 1
  transpose ConvTranspose
  matmul    MatMul (flattened to M x K x N, batch folded into M)
  gemm      Gemm

Benchmark layer selection (written into the JSON as "selected" and emitted with
--emit-c): tiny_rec contributes the largest layer of every kind present; tiny_det
contributes the largest layer of every kind present, then the largest remaining
layers until the selection covers --det-cover of the det MACs or the layer cap
--cap (default 16 total) is reached. "band_rows" marks layers whose estimated
cycle count (macs / --est-mpc) exceeds --cycle-budget: the benchmark runs them
on that many output rows of full width/channels (zero y-padding) and scales.

Usage:
  python layers.py [--models DIR] [--det-size 960x544] [--rec-size 48x320]
      [--json build/ocr-layers.json] [--emit-c OUT/layers_gen.h]
      [--cap 16] [--det-cover 0.8] [--cycle-budget 250e6] [--est-mpc 20]

Run with the ocr-venv python in WSL.
"""

import argparse
import collections
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import count as C  # noqa: E402
import onnx  # noqa: E402


def attrs(node):
    return {a.name: onnx.helper.get_attribute_value(a) for a in node.attribute}


def kind_of(op, group, cin, cout, kh, kw):
    if op == "ConvTranspose":
        return "transpose"
    if op in ("MatMul", "Gemm"):
        return "matmul" if op == "MatMul" else "gemm"
    if group == cin == cout and (kh > 1 or kw > 1):
        return "depthwise"
    if group == 1:
        return "pointwise" if kh == 1 and kw == 1 else "std"
    return "grouped"


def layer_record(node, sm):
    """One MAC node -> dict with every parameter the nnlib call needs."""
    a = attrs(node)
    op = node.op_type
    xs = sm.get(node.input[0])
    ws = sm.get(node.input[1])
    ys = sm.get(node.output[0])
    rec = {"name": node.name or op, "op": op}
    if op == "Conv":
        ks = a.get("kernel_shape", [1, 1])
        st = a.get("strides", [1, 1])
        pd = a.get("pads", [0, 0, 0, 0])
        dl = a.get("dilations", [1, 1])
        g = a.get("group", 1)
        rec.update(kind=kind_of(op, g, ws[1] * g, ws[0], ks[0], ks[1]),
                   cin=ws[1] * g, cout=ws[0], group=g, kh=ks[0], kw=ks[1],
                   sy=st[0], sx=st[1], py=pd[0], px=pd[1], dy=dl[0], dx=dl[1],
                   in_h=xs[2], in_w=xs[3], out_h=ys[2], out_w=ys[3])
    elif op == "ConvTranspose":
        ks = a.get("kernel_shape", [1, 1])
        st = a.get("strides", [1, 1])
        pd = a.get("pads", [0, 0, 0, 0])
        dl = a.get("dilations", [1, 1])
        g = a.get("group", 1)
        if a.get("output_padding", [0, 0]) != [0, 0] or dl != [1, 1]:
            rec["note"] = "output_padding or dilation not supported by bench"
        # ONNX ConvTranspose weight is [Cin, Cout/group, kH, kW]
        rec.update(kind="transpose", cin=ws[0], cout=ws[1] * g, group=g,
                   kh=ks[0], kw=ks[1], sy=st[0], sx=st[1], py=pd[0], px=pd[1],
                   dy=1, dx=1, in_h=xs[2], in_w=xs[3], out_h=ys[2], out_w=ys[3])
    elif op == "MatMul":
        # batch is always 1 in the tiny models; fold leading dims into M
        m = int(np.prod(xs[:-1]))
        rec.update(kind="matmul", cin=ws[-2], cout=ws[-1], group=1, kh=1, kw=1,
                   sy=1, sx=1, py=0, px=0, dy=1, dx=1,
                   in_h=m, in_w=1, out_h=m, out_w=1)
    elif op == "Gemm":
        ta, tb = a.get("transA", 0), a.get("transB", 0)
        m, k = (xs[1], xs[0]) if ta else (xs[0], xs[1])
        n = ws[1] if tb else ws[0]
        rec.update(kind="gemm", cin=k, cout=n, group=1, kh=1, kw=1, sy=1, sx=1,
                   py=0, px=0, dy=1, dx=1, in_h=m, in_w=1, out_h=m, out_w=1)
    else:
        return None
    macs, why = C.node_macs(node, sm)
    if macs is None:
        rec["skipped"] = why
        return rec
    rec["macs"] = macs
    rec["in_shape"] = xs
    rec["w_shape"] = ws
    rec["out_shape"] = ys
    return rec


def analyze(path, shape, model):
    m = C.bind_and_infer(path, shape)
    sm = C.resolved_shapes(m)
    recs, skipped = [], []
    for node in m.graph.node:
        if node.op_type not in C.MAC_OPS:
            continue
        rec = layer_record(node, sm)
        if rec is None:
            continue
        if "skipped" in rec:
            skipped.append(rec)
        else:
            rec["model"] = model
            recs.append(rec)
    # count.py total: sum of node_macs over ALL nodes (non-MAC ops add 0),
    # skipped nodes contribute nothing; compare against that.
    cp_total = 0
    cp_skipped = 0
    for node in m.graph.node:
        macs, _ = C.node_macs(node, sm)
        if macs is None:
            cp_skipped += 1
        else:
            cp_total += macs
    return recs, cp_total, cp_skipped, skipped


def select(det, rec, cap, cover, cycle_budget, est_mpc):
    """Largest of every kind, then largest remaining det layers until `cover`
    of the det MACs or the cap. Returns the list in (model, -macs) order."""
    sel = []
    for model, layers in (("tiny_det", det), ("tiny_rec", rec)):
        by_kind = collections.OrderedDict()
        for r in sorted(layers, key=lambda r: -r["macs"]):
            by_kind.setdefault(r["kind"], []).append(r)
        for kind, lst in by_kind.items():
            sel.append((model, kind, lst[0]))
    det_slots = max(cap - len(sel) + len([s for s in sel if s[0] == "tiny_det"]), 0)
    det_sel = [s for s in sel if s[0] == "tiny_det"]
    chosen = {id(s[2]) for s in det_sel}
    det_total = sum(r["macs"] for r in det)
    for r in sorted(det, key=lambda r: -r["macs"]):
        if len(det_sel) >= det_slots:
            break
        if id(r) in chosen:
            continue
        det_sel.append(("tiny_det", r["kind"], r))
        chosen.add(id(r))
        if sum(r["macs"] for (_, _, r) in det_sel) >= cover * det_total:
            break
    sel = [s for s in sel if s[0] == "tiny_rec"] + det_sel
    # band estimate for oversized layers
    for model, kind, r in sel:
        r["band_rows"] = 0
        if r["macs"] / est_mpc > cycle_budget and kind not in ("transpose",):
            rows_per_cycle = r["macs"] / max(r["out_h"], 1) / est_mpc
            band = max(8, int(cycle_budget / rows_per_cycle) + 1)
            if band < r["out_h"]:
                r["band_rows"] = band
    for s in sel:
        s[2]["selected"] = True
    return sel


def emit_c(path, sel):
    kinds = {"std": 0, "pointwise": 1, "depthwise": 2, "grouped": 3,
             "transpose": 4, "matmul": 5, "gemm": 5}
    with open(path, "w") as f:
        f.write("/* generated by software/ocr-bench/layers.py -- do not edit */\n")
        f.write("#ifndef OCR_LAYERS_GEN_H\n#define OCR_LAYERS_GEN_H\n\n")
        f.write("enum { K_STD = 0, K_POINTWISE, K_DEPTHWISE, K_GROUPED, K_TRANSPOSE, K_MATMUL };\n")
        f.write("struct ocr_layer {\n"
                "\tconst char *name; int model; int kind;\n"
                "\tint cin, cout, group, kh, kw, sy, sx, py, px, dy, dx;\n"
                "\tint in_h, in_w, out_h, out_w; int band_rows; long long macs;\n};\n\n")
        f.write("static const struct ocr_layer ocr_layers[] = {\n")
        for model, kind, r in sorted(sel, key=lambda s: (s[0] != "tiny_det", -s[2]["macs"])):
            f.write('\t{ "%s", %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d,'
                    " %d, %d, %d, %d, %d, %dLL },\n"
                    % (r["name"], 0 if model == "tiny_det" else 1, kinds[kind],
                       r["cin"], r["cout"], r["group"], r["kh"], r["kw"],
                       r["sy"], r["sx"], r["py"], r["px"], r["dy"], r["dx"],
                       r["in_h"], r["in_w"], r["out_h"], r["out_w"],
                       r.get("band_rows", 0), r["macs"]))
        f.write("};\n#define OCR_NLAYERS ((int)(sizeof(ocr_layers) / sizeof(ocr_layers[0])))\n\n")
        f.write("#endif\n")
    print("wrote %s (%d layers)" % (path, len(sel)))


def main():
    ap = argparse.ArgumentParser(description="HiFi4 bench layer enumeration")
    ap.add_argument("--models", default="~/work/KVMPanel/upstream/ppocrv6")
    ap.add_argument("--det-size", default="960x544", help="width x height, as in count.py")
    ap.add_argument("--rec-size", default="48x320", help="height x width")
    ap.add_argument("--json", dest="json_out", default="build/ocr-layers.json")
    ap.add_argument("--emit-c", dest="emit_c")
    ap.add_argument("--cap", type=int, default=16, help="max benchmark layers")
    ap.add_argument("--det-cover", type=float, default=0.8)
    ap.add_argument("--cycle-budget", type=float, default=250e6,
                    help="max estimated sim cycles per layer before band scaling")
    ap.add_argument("--est-mpc", type=float, default=20,
                    help="MACs/cycle estimate used only for the band decision")
    args = ap.parse_args()

    md = os.path.expanduser(args.models)
    dw, dh = (int(v) for v in args.det_size.lower().split("x"))
    rh, rw = (int(v) for v in args.rec_size.lower().split("x"))

    det, det_cp, det_skip, det_bad = analyze(os.path.join(md, "tiny_det", "inference.onnx"),
                                             (1, 3, dh, dw), "tiny_det")
    rec, rec_cp, rec_skip, rec_bad = analyze(os.path.join(md, "tiny_rec", "inference.onnx"),
                                             (1, 3, rh, rw), "tiny_rec")
    sel = select(det, rec, args.cap, args.det_cover, args.cycle_budget, args.est_mpc)

    print("layers: det %d MAC nodes (%.3fG MACs, count.py %.3fG, skipped %d) | "
          "rec %d MAC nodes (%.3fG, count.py %.3fG, skipped %d)"
          % (len(det), sum(r["macs"] for r in det) / 1e9, det_cp / 1e9, det_skip,
             len(rec), sum(r["macs"] for r in rec) / 1e9, rec_cp / 1e9, rec_skip))
    for name, layers, cp in (("tiny_det", det, det_cp), ("tiny_rec", rec, rec_cp)):
        by_kind = collections.OrderedDict()
        for r in sorted(layers, key=lambda r: -r["macs"]):
            by_kind.setdefault(r["kind"], [0, 0])[0] += 1
            by_kind.setdefault(r["kind"], [0, 0])[1] += r["macs"]
        print("%s total %.3fG MACs (count.py %.3fG) per kind:"
              % (name, sum(r["macs"] for r in layers) / 1e9, cp / 1e9))
        for k, (n, m) in by_kind.items():
            print("  %-10s %3d layers %10.1fM MACs (%5.1f%%)"
                  % (k, n, m / 1e6, 100.0 * m / sum(r["macs"] for r in layers)))
    print("\nselected for the HiFi4 bench:")
    print("  %-14s %-9s %-5s %-6s %-8s %9s %9s %5s %3s %3s %9s %7s %5s"
          % ("name", "kind", "cin", "cout", "k/s/p", "inHW", "outHW", "grp",
             "dy", "dx", "MACs", "est cyc", "band"))
    for model, kind, r in sorted(sel, key=lambda s: (s[0] != "tiny_det", -s[2]["macs"])):
        print("  %-14s %-9s %-5d %-6d %-8s %4dx%-4d %4dx%-4d %5d %3d %3d %8.1fM %6.0fM %5s"
              % (r["name"], kind, r["cin"], r["cout"],
                 "%d%d/%d%d/%d%d" % (r["kh"], r["kw"], r["sy"], r["sx"], r["py"], r["px"]),
                 r["in_h"], r["in_w"], r["out_h"], r["out_w"], r["group"], r["dy"], r["dx"],
                 r["macs"] / 1e6, r["macs"] / args.est_mpc / 1e6,
                 r.get("band_rows", 0) or "-"))
    for model, layers in (("tiny_det", det), ("tiny_rec", rec)):
        ms = sum(r["macs"] for r in layers if r.get("selected"))
        print("%s: %d layers selected, %.3fG / %.3fG MACs (%.1f%% coverage)"
              % (model, sum(1 for r in layers if r.get("selected")), ms / 1e9,
                 sum(r["macs"] for r in layers) / 1e9, 100.0 * ms / sum(r["macs"] for r in layers)))

    os.makedirs(os.path.dirname(args.json_out) or ".", exist_ok=True)
    with open(args.json_out, "w") as f:
        json.dump({"det_size": args.det_size, "rec_size": args.rec_size,
                   "models": {"tiny_det": det, "tiny_rec": rec},
                   "count_py_totals": {"tiny_det": det_cp, "tiny_rec": rec_cp}}, f, indent=1)
    print("wrote %s" % args.json_out)
    if args.emit_c:
        emit_c(args.emit_c, sel)


if __name__ == "__main__":
    main()
