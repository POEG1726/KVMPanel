# SPDX-License-Identifier: GPL-2.0-only
"""Turn the nnlib int8 kernel measurements (hifi4/bench_int8.c RES lines) into
per-model HiFi4 time estimates for the PP-OCRv6 tiny det/rec graphs.

For every layer in the layers.py JSON: measured layers use their own measured
cycles; unmeasured layers use macs / (MAC-weighted mean MACs/cycle of their
kind, measured within the same model; if a kind has no measurement in that
model the other model's kind mean is used and said so). Only MAC-bearing ops
are counted: activations, resize, softmax etc. are excluded everywhere.

Usage:
  python estimate.py --layers build/layers.json [--mhz 600] [--lines 60]
      [--old-mpc 4] IDEAL_LOG [DDR_LOG ...]

IDEAL_LOG/DDR_LOG are the run logs of xcc-ocr.sh run ideal / run ddr.
Run with the ocr-venv python in WSL.
"""

import argparse
import collections
import json
import re


def load_log(path, tag):
    out = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if not line.startswith("RES "):
                continue
            r = json.loads(line[4:])
            if r["rc"] != 0:
                print("warning: %s %s rc=%d, not used" % (tag, r["name"], r["rc"]))
                continue
            model = "tiny_det" if r["model"] == 0 else "tiny_rec"
            out[(model, r["name"])] = r
    return out


def estimate(tag, logs, layers, mhz, lines, old_mpc):
    meas = logs[tag]
    print("\n== %s ==" % tag)
    kinds = collections.defaultdict(lambda: [0, 0])  # (model,kind) -> macs, cycles
    for key, r in sorted(meas.items()):
        print("  %-15s %-8s %-9s %8.2f MACs/cyc  %11.0f cyc"
              % (r["name"], key[0][5:], r["kind"], r["mpc"], r["full_cycles"]))
        k = (key[0], r["kind"])
        kinds[k][0] += r["macs"]
        kinds[k][1] += r["full_cycles"]
    kind_mpc = {k: m / c for k, (m, c) in kinds.items() if c}
    print("  per kind (MAC-weighted): " +
          ", ".join("%s/%s %.2f" % (m[5:], k, v) for (m, k), v in sorted(kind_mpc.items())))

    total = {}
    for model in ("tiny_det", "tiny_rec"):
        cyc, foreign, unmeasured = 0.0, [], set()
        for rec in layers["models"][model]:
            m = meas.get((model, rec["name"]))
            if m:
                cyc += m["full_cycles"]
            elif (model, rec["kind"]) in kind_mpc:
                cyc += rec["macs"] / kind_mpc[(model, rec["kind"])]
            else:  # kind unmeasured in this model: borrow the other model
                other = "tiny_rec" if model == "tiny_det" else "tiny_det"
                if (other, rec["kind"]) in kind_mpc:
                    cyc += rec["macs"] / kind_mpc[(other, rec["kind"])]
                    foreign.add("%s via %s" % (rec["kind"], other))
                else:
                    unmeasured.add(rec["kind"])
        total[model] = cyc
        s = cyc / (mhz * 1e6)
        old = sum(r["macs"] for r in layers["models"][model]) / old_mpc / (mhz * 1e6)
        print("  %s: %.1f Mcycles = %.1f ms @ %.0f MHz  (old %.0f MACs/cyc: %.0f ms)%s%s"
              % (model, cyc / 1e6, s * 1e3, mhz, old_mpc, old * 1e3,
                 "; borrowed " + ", ".join(sorted(foreign)) if foreign else "",
                 "; UNMEASURED KINDS " + ",".join(sorted(unmeasured)) if unmeasured else ""))
    scr = total["tiny_det"] + lines * total["tiny_rec"]
    old_scr = (sum(r["macs"] for r in layers["models"]["tiny_det"])
               + lines * sum(r["macs"] for r in layers["models"]["tiny_rec"])) / old_mpc
    print("  screen (det %s + %d rec lines %s): %.2f s  (old %.0f MACs/cyc: %.2f s)"
          % (layers["det_size"], lines, layers["rec_size"],
             scr / (mhz * 1e6), old_mpc, old_scr / (mhz * 1e6)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--layers", default="build/layers.json")
    ap.add_argument("--mhz", type=float, default=600.0)
    ap.add_argument("--lines", type=int, default=60)
    ap.add_argument("--old-mpc", type=float, default=4.0)
    ap.add_argument("logs", nargs="+")
    args = ap.parse_args()

    with open(args.layers, encoding="utf-8") as f:
        layers = json.load(f)
    logs = {}
    for p in args.logs:
        tag = "DDR" if "ddr" in p.lower() else "ideal"
        if "ddr" in p.lower():
            m = re.search(r"ddr(\d+)", p)
            tag = "DDR-%sWS" % (m.group(1) if m else "60")
        logs[tag] = load_log(p, tag)
    for tag in logs:
        estimate(tag, logs, layers, args.mhz, args.lines, args.old_mpc)


if __name__ == "__main__":
    main()
