# SPDX-License-Identifier: GPL-2.0-only
"""Static resource estimate for the PP-OCRv6 ONNX models (det + rec).

For each of the six models this reports: parameter count and fp32 / int8-
estimated size, MACs per inference broken down by op type, activation
tensor sizes (largest tensor and sum of all intermediates), the op-type
histogram, and a rough HiFi4 DSP time estimate. It also prints a "screen"
scenario: one det pass at each input size plus rec for 60 text lines.

MAC rules (elementwise/normalisation/pool ops count as 0 MACs):
  Conv          = out_elems x (Cin/group) x kH x kW   (via weight dims)
  ConvTranspose = in_elems  x (Cout/group) x kH x kW  (via weight dims)
  MatMul/Gemm   = out_elems x K
int8 rule: 1 byte/param for Conv/ConvTranspose/MatMul/Gemm weight tensors
(following MatMul/Gemm weights through Transpose/Reshape-style layout ops),
4 bytes/param for everything else (biases, norm params, constants).
MB below means 1 MB = 2^20 bytes. Shapes are resolved with
onnx.shape_inference (data_prop) and, for graphs where that leaves dims
unknown (small/medium rec attention blocks), with onnxruntime session
output shapes as a fallback. Nodes whose shapes stay unknown are listed
and skipped, never guessed.

Usage:
  python count.py [--models DIR] [--det-sizes 1920x1088,1280x736,960x544]
      [--rec-width 320] [--hifi4-mhz 600] [--hifi4-macs-per-cycle 4]
      [--json out.json]

Run with the ocr-venv python in WSL.
"""

import argparse
import collections
import json
import os
import sys

import onnx
import onnx.helper
import onnx.shape_inference
import onnxruntime as ort
import numpy as np

MB = 1024 * 1024
MODELS = ["tiny_det", "tiny_rec", "small_det", "small_rec", "medium_det", "medium_rec"]
MAC_OPS = ("Conv", "ConvTranspose", "MatMul", "Gemm")


def prod(ds):
    p = 1
    for d in ds:
        p *= d
    return p


def parse_sizes(spec):
    out = []
    for part in spec.split(","):
        w, h = part.strip().lower().split("x")
        out.append((int(w), int(h)))
    return out


def attr(node, name, default):
    for a in node.attribute:
        if a.name == name:
            return onnx.helper.get_attribute_value(a)
    return default


LAYOUT_OPS = ("Transpose", "Reshape", "Identity", "Squeeze", "Unsqueeze", "Flatten", "Cast")


def trace_weight(name, prod_map, inits):
    """Follow a MatMul/Gemm weight input back through layout-only ops to the
    initializer that actually holds the weights; None if it is an activation."""
    seen = 0
    while name not in inits and seen < 8:
        node = prod_map.get(name)
        if node is None or node.op_type not in LAYOUT_OPS:
            return None
        name = node.input[0]
        seen += 1
    return name if name in inits else None


def bind_and_infer(path, shape):
    """Load model, bind input x to a fixed shape, run shape inference."""
    m = onnx.load(path)
    dims = m.graph.input[0].type.tensor_type.shape.dim
    if len(dims) != len(shape):
        sys.exit("ERROR: %s: input rank %d != %d" % (path, len(dims), len(shape)))
    for d, v in zip(dims, shape):
        d.dim_value = v  # assigning dim_value clears the dim_param oneof
    del m.graph.value_info[:]
    try:
        m = onnx.shape_inference.infer_shapes(m, strict_mode=False, data_prop=True)
    except Exception as e:  # keep going; ORT fallback may still resolve shapes
        print("warning: onnx shape inference failed for %s %s: %r" % (path, shape, e),
              file=sys.stderr)
    return m


def onnx_shape_map(m):
    sm = {}
    for t in list(m.graph.input) + list(m.graph.value_info) + list(m.graph.output):
        ds = []
        for d in t.type.tensor_type.shape.dim:
            if d.HasField("dim_value") and d.dim_value > 0:
                ds.append(d.dim_value)
            else:
                ds = None
                break
        if ds:
            sm[t.name] = ds
    return sm


def ort_shape_map(m):
    """Fallback: re-declare every node output as a session output and read
    the shape ORT's own shape inference assigns. No inference is executed."""
    mm = onnx.ModelProto()
    mm.CopyFrom(m)
    inits = {i.name for i in mm.graph.initializer}
    have = {o.name for o in mm.graph.output}
    for node in mm.graph.node:
        for o in node.output:
            if o and o not in inits and o not in have:
                mm.graph.output.append(onnx.helper.make_empty_tensor_value_info(o))
                have.add(o)
    so = ort.SessionOptions()
    so.log_severity_level = 3
    so.enable_mem_pattern = False
    sess = ort.InferenceSession(mm.SerializeToString(), so, providers=["CPUExecutionProvider"])
    sm = {}
    for oi in sess.get_outputs():
        if all(isinstance(x, int) and x > 0 for x in oi.shape):
            sm[oi.name] = list(oi.shape)
    return sm


def resolved_shapes(m):
    """Static shape map: initializers + onnx shape info + ORT fallback for
    anything a MAC-bearing or output tensor still misses."""
    sm = {i.name: (list(i.dims) if i.dims else [1]) for i in m.graph.initializer}
    sm.update(onnx_shape_map(m))
    needed = set()
    for node in m.graph.node:
        if node.op_type in MAC_OPS:
            needed.update(node.input[:2])
            needed.update(node.output[:1])
    for o in m.graph.output:
        needed.add(o.name)
    if any(n not in sm for n in needed):
        sm.update({k: v for k, v in ort_shape_map(m).items() if k not in sm})
    return sm


def node_macs(node, sm):
    """Return (macs, None) or (None, reason) when shapes stay unknown."""
    t = node.op_type
    out = node.output[0]
    if t == "Conv":
        w = sm.get(node.input[1])
        if not w or len(w) < 4:
            return None, "weight shape unknown"
        if out not in sm:
            return None, "output shape unknown"
        return prod(sm[out]) * w[1] * w[-2] * w[-1], None
    if t == "ConvTranspose":
        w = sm.get(node.input[1])
        if not w or len(w) < 4:
            return None, "weight shape unknown"
        if node.input[0] not in sm:
            return None, "input shape unknown"
        return prod(sm[node.input[0]]) * w[1] * w[-2] * w[-1], None
    if t == "MatMul":
        a, b = sm.get(node.input[0]), sm.get(node.input[1])
        if not a or not b:
            return None, "operand shape unknown"
        k = b[-2] if len(b) >= 2 else b[-1]
        if out in sm:
            out_elems = prod(sm[out])
        elif len(b) >= 2:
            out_elems = prod(a[:-1]) * b[-1]
        else:
            out_elems = prod(a[:-1])
        return out_elems * k, None
    if t == "Gemm":
        a, b = sm.get(node.input[0]), sm.get(node.input[1])
        if not a or not b or len(a) != 2 or len(b) != 2:
            return None, "operand shape unknown"
        m_, k_ = (a[0], a[1]) if attr(node, "transA", 0) == 0 else (a[1], a[0])
        n_ = b[1] if attr(node, "transB", 0) else b[0]
        return m_ * n_ * k_, None
    return 0, None  # not counted (elementwise, norm, pool, reshape, ...)


def analyze_shape(path, shape):
    """MACs + activations for one model at one bound input shape."""
    m = bind_and_infer(path, shape)
    sm = resolved_shapes(m)
    mac_by_op = collections.Counter()
    skipped = []
    for node in m.graph.node:
        macs, why = node_macs(node, sm)
        if macs is None:
            skipped.append("%s(%s): %s" % (node.op_type, node.name or "?", why))
        else:
            mac_by_op[node.op_type] += macs
    init_names = {i.name for i in m.graph.initializer}
    largest_name, largest_elems = None, 0
    total_elems = 0
    unresolved = 0
    for t in list(m.graph.value_info) + list(m.graph.output):
        if t.name in init_names:
            continue
        ds = sm.get(t.name)
        if ds is None:
            unresolved += 1
            continue
        e = prod(ds)
        total_elems += e
        if e > largest_elems:
            largest_name, largest_elems = t.name, e
    return {
        "mac_by_op": dict(mac_by_op),
        "macs_total": sum(mac_by_op.values()),
        "skipped_nodes": len(skipped),
        "skipped_detail": skipped,
        "largest_activation_bytes": largest_elems * 4,
        "largest_activation_shape": sm.get(largest_name),
        "activations_total_bytes": total_elems * 4,
        "unresolved_tensors": unresolved,
    }


def analyze_model(path):
    """Shape-independent numbers: parameters, sizes, op histogram."""
    m = onnx.load(path)
    inits = {i.name for i in m.graph.initializer}
    prod_map = {o: n for n in m.graph.node for o in n.output}
    weight_names = set()
    for node in m.graph.node:
        if node.op_type in MAC_OPS and len(node.input) > 1:
            w = node.input[1]
            if w in inits:
                weight_names.add(w)
            else:  # attention weights are often Transpose(initializer)
                w = trace_weight(w, prod_map, inits)
                if w:
                    weight_names.add(w)
    params = fp32_bytes = w_params = other_params = 0
    for init in m.graph.initializer:
        n = prod(init.dims) if init.dims else 1
        item = np.dtype(onnx.helper.tensor_dtype_to_np_dtype(init.data_type)).itemsize
        params += n
        fp32_bytes += n * item
        if init.name in weight_names:
            w_params += n
        else:
            other_params += n
    int8_bytes = w_params * 1 + other_params * 4
    hist = collections.Counter(node.op_type for node in m.graph.node)
    return {
        "params": params,
        "weight_params": w_params,
        "other_params": other_params,
        "fp32_bytes": fp32_bytes,
        "int8_bytes": int8_bytes,
        "op_histogram": dict(hist),
    }


def fmt_mac(x):
    if x >= 1e9:
        return "%.3fG" % (x / 1e9)
    if x >= 1e6:
        return "%.2fM" % (x / 1e6)
    if x >= 1e3:
        return "%.1fk" % (x / 1e3)
    return "%d" % x


def table(title, headers, rows, note=None):
    print()
    print(title)
    if note:
        for line in note.strip().splitlines():
            print("  " + line)
    cells = [[str(c) for c in r] for r in [headers] + rows]
    widths = [max(len(r[i]) for r in cells) for i in range(len(headers))]
    # numeric-looking columns right-align, text columns left-align
    aligns = []
    for i in range(len(headers)):
        body = [r[i] for r in cells[1:]]
        nums = [c for c in body if c and c[0] in "0123456789.-"]
        aligns.append(">" if body and len(nums) * 4 >= len(body) * 3 else "<")
    fmts = ["{:%s%d}" % (a, w) for a, w in zip(aligns, widths)]
    print("  ".join(f.format(h) for f, h in zip(fmts, headers)))
    print("  ".join("-" * w for w in widths))
    for r in cells[1:]:
        print("  ".join(f.format(c) for f, c in zip(fmts, r)))


def hifi(macs, mpc, mhz):
    cycles = macs / mpc
    mcycles = cycles / 1e6
    ms = mcycles * 1000.0 / mhz
    return mcycles, ms


def main():
    ap = argparse.ArgumentParser(description="Static resource estimate for PP-OCRv6 ONNX models")
    ap.add_argument("--models", default="~/work/KVMPanel/upstream/ppocrv6",
                    help="dir containing <model>/inference.onnx")
    ap.add_argument("--det-sizes", default="1920x1088,1280x736,960x544")
    ap.add_argument("--rec-width", type=int, default=320)
    ap.add_argument("--hifi4-mhz", type=float, default=600.0)
    ap.add_argument("--hifi4-macs-per-cycle", type=int, default=4)
    ap.add_argument("--json", dest="json_out")
    args = ap.parse_args()

    models_dir = os.path.expanduser(args.models)
    det_sizes = parse_sizes(args.det_sizes)
    results = {}

    for name in MODELS:
        path = os.path.join(models_dir, name, "inference.onnx")
        if not os.path.isfile(path):
            sys.exit("ERROR: model not found: %s (use --models DIR)" % path)
        info = analyze_model(path)
        kind = "det" if name.endswith("_det") else "rec"
        if kind == "det":
            shapes = [((1, 3, h, w), "%dx%d" % (w, h)) for w, h in det_sizes]
        else:
            shapes = [((1, 3, 48, args.rec_width), "48x%d" % args.rec_width)]
        info["shapes"] = {}
        for shape, key in shapes:
            info["shapes"][key] = analyze_shape(path, shape)
        info["kind"] = kind
        results[name] = info
        print("analyzed %s ... done" % name, file=sys.stderr)

    # ---- table 1: parameters and footprint
    table("== Parameters and footprint ==",
          ["model", "params", "fp32 MB", "int8 est MB", "conv/matmul weights", "other params"],
          [[n, "{:,}".format(r["params"]), "%.2f" % (r["fp32_bytes"] / MB),
            "%.2f" % (r["int8_bytes"] / MB), "{:,}".format(r["weight_params"]),
            "{:,}".format(r["other_params"])] for n, r in results.items()],
          note="int8 estimate rule: 1 byte per parameter for Conv/ConvTranspose/MatMul/Gemm "
               "weight tensors (input[1],\ntraced through Transpose/Reshape-style layout ops), "
               "4 bytes per parameter for all other tensors\n(biases, norm params, constants). "
               "MB = 2^20 bytes.")

    # ---- table 2: MACs per inference by op type
    mac_cols = ["Conv", "ConvTranspose", "MatMul", "Gemm"]
    rows = []
    for n, r in results.items():
        for shp, s in r["shapes"].items():
            rows.append([n, shp] + [fmt_mac(s["mac_by_op"].get(c, 0)) for c in mac_cols]
                        + [fmt_mac(s["macs_total"]), s["skipped_nodes"]])
    table("== MACs per inference, by op type (M = 1e6 MACs) ==",
          ["model", "input"] + [c + " MACs" for c in mac_cols] + ["total MACs", "skipped"],
          rows,
          note="Conv = out_elems x (Cin/group) x kH x kW; ConvTranspose = in_elems x "
               "(Cout/group) x kH x kW;\nMatMul/Gemm = out_elems x K; all other op types count "
               "as 0 MACs.\nskipped = nodes with unresolved shapes that were not counted.")

    # ---- table 3: activations
    rows = []
    for n, r in results.items():
        for shp, s in r["shapes"].items():
            rows.append([n, shp,
                         "%.1f" % (s["largest_activation_bytes"] / MB),
                         "x".join(str(d) for d in (s["largest_activation_shape"] or [])),
                         "%.1f" % (s["activations_total_bytes"] / MB),
                         s["unresolved_tensors"]])
    table("== Activation tensors (fp32) ==",
          ["model", "input", "largest MB", "largest shape", "all intermediates MB", "unresolved"],
          rows,
          note="largest = single biggest intermediate tensor; all intermediates = sum over every "
               "intermediate\ntensor (an upper bound on the arena, no liveness analysis). MB = "
               "2^20 bytes.")

    # ---- table 4: op histogram
    ops = sorted({op for r in results.values() for op in r["op_histogram"]})
    rows = [[op] + [results[n]["op_histogram"].get(op, "") for n in MODELS] for op in ops]
    rows.append(["TOTAL"] + [sum(results[n]["op_histogram"].values()) for n in MODELS])
    table("== Op-type histogram (node counts) ==", ["op type"] + MODELS, rows)

    # ---- table 5: HiFi4 estimate
    rows = []
    for n, r in results.items():
        for shp, s in r["shapes"].items():
            mc, ms = hifi(s["macs_total"], args.hifi4_macs_per_cycle, args.hifi4_mhz)
            rows.append([n, shp, "%.1f" % mc, "%.1f" % ms])
    table("== HiFi4 DSP rough estimate ==",
          ["model", "input", "Mcycles/inf", "ms/inf @ %.0f MHz" % args.hifi4_mhz], rows,
          note="ROUGH estimate: %.0f MACs/cycle, %.0f MHz, no memory stalls, no non-MAC op cost,"
               "\nno SIMD inefficiency, single core. Real times will be higher."
               % (args.hifi4_macs_per_cycle, args.hifi4_mhz))

    # ---- table 6: screen scenario
    rows = []
    screen_json = []
    for tier in ("tiny", "small", "medium"):
        det = results[tier + "_det"]
        rec = results[tier + "_rec"]
        rec_key = "%dx%d" % (48, args.rec_width)
        rec_mac60 = rec["shapes"][rec_key]["macs_total"] * 60
        for shp, s in det["shapes"].items():
            total = s["macs_total"] + rec_mac60
            sec = hifi(total, args.hifi4_macs_per_cycle, args.hifi4_mhz)[1] / 1000.0
            rows.append([tier, shp, fmt_mac(s["macs_total"]), fmt_mac(rec_mac60),
                         fmt_mac(total), "%.2f" % sec])
            screen_json.append({"tier": tier, "det_size": shp, "det_macs": s["macs_total"],
                                "rec_macs_x60": rec_mac60, "total_macs": total,
                                "hifi4_seconds": sec})
    table("== Screen scenario: det 1 frame + rec for 60 text lines of width %d ==" % args.rec_width,
          ["tier", "det input", "det MACs", "rec x60 MACs", "total MACs", "HiFi4 s"], rows,
          note="Same rough DSP assumptions as above; rec runs 60 times at 1x3x48x%d."
               % args.rec_width)

    if args.json_out:
        payload = {
            "config": {
                "models_dir": models_dir,
                "det_sizes": ["%dx%d" % s for s in det_sizes],
                "rec_width": args.rec_width,
                "hifi4_mhz": args.hifi4_mhz,
                "hifi4_macs_per_cycle": args.hifi4_macs_per_cycle,
            },
            "rules": {
                "macs": "Conv = out_elems*(Cin/group)*kH*kW; ConvTranspose = in_elems*"
                        "(Cout/group)*kH*kW; MatMul/Gemm = out_elems*K; other ops 0 MACs",
                "int8": "1 byte/param for Conv/ConvTranspose/MatMul/Gemm weight tensors "
                        "(input[1]); 4 bytes/param for all other tensors",
                "bytes_per_mb": MB,
                "hifi4": "Mcycles = MACs/macs_per_cycle/1e6; ms = 1000*Mcycles/MHz (rough)",
            },
            "models": results,
            "screen_scenario": screen_json,
        }
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(payload, f, indent=1)
        print("\nwrote %s" % args.json_out)


if __name__ == "__main__":
    main()
