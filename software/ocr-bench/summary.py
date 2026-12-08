#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Print an ocr-bench results.jsonl as one table row per configuration.

Usage: summary.py [--markdown] results.jsonl

Rows are keyed by (det, rec, fallback, threshold, det_max_side, threads,
arena), sorted by peak RSS. Times are per-image medians averaged over the
images of a run; model files and memory are in MiB.
"""

import argparse
import json
import sys

MB = 1048576.0
HEADERS = ["det", "rec", "fallback", "rule", "thr", "side", "th", "arena",
           "peakMB", "loadMB", "modelMB", "e2e_ms", "det_ms", "rec_ms",
           "fb_ms", "lines", "esc%"]


def rule_label(cfg):
    """Short label for the cascade escalation rule; '-' when there is no fallback."""
    if not cfg.get("fallback"):
        return "-"
    mode = cfg.get("escalate", "mean")
    if mode == "min":
        label = "min(%.2f)" % cfg.get("min_threshold", 0.6)
    elif mode == "pattern":
        label = "pattern"
    elif mode == "min+pattern":
        label = "min+pattern(%.2f)" % cfg.get("min_threshold", 0.6)
    else:
        label = "mean(%.2f)" % cfg.get("threshold", 0.9)
    if cfg.get("prefer_fallback"):
        label += " +fb"
    return label


def row_from_record(rec):
    cfg = rec["config"]
    images = rec["images"]
    n_img = max(1, len(images))

    def mean_ms(key):
        return sum(im["median_ms"].get(key, 0.0) for im in images) / n_img

    lines = sum(im.get("lines", 0) for im in images)
    escalated = sum(im.get("escalated", 0) for im in images)
    rss_load = max(rec["memory"]["rss_after_load_kb"].values())
    models = sum(rec["model_sizes_bytes"].values())
    return [
        cfg["det"], cfg["rec"], cfg.get("fallback") or "-",
        rule_label(cfg),
        "%.2f" % cfg["threshold"] if cfg.get("fallback") else "-",
        str(cfg["det_max_side"]), str(cfg["threads"]),
        "yes" if cfg["arena"] else "no",
        "%.1f" % (rec["memory"]["vmhwm_kb"] * 1024.0 / MB),
        "%.1f" % (rss_load * 1024.0 / MB),
        "%.1f" % (models / MB),
        "%.0f" % mean_ms("end_to_end"),
        "%.0f" % mean_ms("det_total"),
        "%.0f" % mean_ms("rec"),
        "%.0f" % mean_ms("fallback"),
        "%.1f" % (lines / float(n_img)),
        "%.1f" % (100.0 * escalated / lines if lines else 0.0),
    ]


def config_key(rec):
    cfg = rec["config"]
    thr = cfg["threshold"] if cfg.get("fallback") else 0.0
    return (cfg["det"], cfg["rec"], cfg.get("fallback") or "", thr,
            cfg.get("escalate", "mean"), cfg.get("min_threshold", 0.6),
            bool(cfg.get("prefer_fallback")),
            cfg["det_max_side"], cfg["threads"], cfg["arena"])


def print_table(rows, markdown):
    rows.sort(key=lambda r: float(r[HEADERS.index("peakMB")]))
    widths = [max(len(HEADERS[i]), max(len(r[i]) for r in rows))
              for i in range(len(HEADERS))]
    if markdown:
        print("| " + " | ".join(HEADERS[i].ljust(widths[i])
                                for i in range(len(HEADERS))) + " |")
        print("|" + "|".join("-" * (widths[i] + 2)
                             for i in range(len(HEADERS))) + "|")
        for row in rows:
            print("| " + " | ".join(row[i].ljust(widths[i])
                                    for i in range(len(HEADERS))) + " |")
        return
    print(" ".join(HEADERS[i].ljust(widths[i])
                   for i in range(len(HEADERS))).rstrip())
    for row in rows:
        print(" ".join(row[i].ljust(widths[i])
                       for i in range(len(HEADERS))).rstrip())


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--markdown", action="store_true")
    ap.add_argument("results", nargs="?", default="-")
    args = ap.parse_args()

    if args.results == "-":
        records = [json.loads(line) for line in sys.stdin if line.strip()]
    else:
        with open(args.results) as f:
            records = [json.loads(line) for line in f if line.strip()]
    if not records:
        sys.exit("error: no records in %s" % args.results)

    # Same configuration run twice: keep the record with the lower peak RSS.
    best = {}
    for rec in records:
        key = config_key(rec)
        if key not in best or rec["memory"]["vmhwm_kb"] < best[key]["memory"]["vmhwm_kb"]:
            best[key] = rec

    rows = [row_from_record(rec) for rec in best.values()]
    print_table(rows, args.markdown)

    no_warmup = [rec for rec in best.values()
                 if not rec["config"].get("warmup_excluded", True)]
    if no_warmup:
        print("note: %d row(s) come from single-repeat runs without warm-up"
              % len(no_warmup))


if __name__ == "__main__":
    main()
