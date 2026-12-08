#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Benchmark PP-OCRv6 pipelines (det + rec + optional cascade fallback) on ONNX Runtime.

Runs one configuration per process so peak-RSS (VmHWM) numbers stay clean.

Usage:
  bench.py --det tiny|small|medium --rec tiny|small|medium
           [--fallback small|medium] [--threshold 0.9]
           [--escalate mean|min|pattern|min+pattern] [--min-threshold 0.6]
           [--long-line 40] [--prefer-fallback]
           [--det-max-side 0] [--threads 1] [--no-arena] [--rec-batch 1]
           [--repeat 3] [--models DIR] [--json-out results.jsonl] images ...

Pre/post-processing follows PaddleOCR: the BGR image is resized so the long
side is at most --det-max-side (0 = native), sides are rounded to a multiple
of 32, then scale 1/255 and the inference.yml mean/std are applied per channel
to the BGR channels in yml order. DB post-process thresholds and the rec
character dictionary are read from the inference.yml next to each model.
Memory comes from VmRSS/VmHWM in /proc/self/status; timings from
time.perf_counter with the first repeat treated as warm-up.
"""

import argparse
import json
import math
import os
import statistics
import sys
import time

import numpy as np
import yaml

import cv2
import onnxruntime as ort
import pyclipper


# ---------------------------------------------------------------- memory ----

def proc_kb(field):
    """Read one kB-valued field (VmRSS/VmHWM) from /proc/self/status."""
    with open("/proc/self/status") as f:
        for line in f:
            if line.startswith(field):
                return int(line.split()[1])
    return -1


def cpu_model():
    """CPU description from /proc/cpuinfo (model name, else Hardware/Processor)."""
    name, hardware, processor = "", "", ""
    try:
        with open("/proc/cpuinfo") as f:
            for line in f:
                key, _, value = line.partition(":")
                key = key.strip().lower()
                if key == "model name":
                    name = value.strip()
                elif key == "hardware":
                    hardware = value.strip()
                elif key == "processor":
                    processor = value.strip()
    except OSError:
        pass
    return name or hardware or processor


# ------------------------------------------------------------- yml config ----

def parse_scale(value):
    """Parse a NormalizeImage scale like '1./255.' or 0.00392."""
    if isinstance(value, (int, float)):
        return float(value)
    text = str(value).strip()
    if "/" in text:
        num, den = text.split("/", 1)
        return float(num) / float(den)
    return float(text)


def det_params(yml_path):
    """DB post-process thresholds and normalisation from a det inference.yml."""
    with open(yml_path) as f:
        cfg = yaml.safe_load(f)
    pp = cfg.get("PostProcess", {}) or {}
    params = {
        "thresh": float(pp.get("thresh", 0.2)),
        "box_thresh": float(pp.get("box_thresh", 0.4)),
        "unclip_ratio": float(pp.get("unclip_ratio", 1.4)),
        "max_candidates": int(pp.get("max_candidates", 3000)),
        "mean": np.array([0.485, 0.456, 0.406], np.float32),
        "std": np.array([0.229, 0.224, 0.225], np.float32),
        "scale": 1.0 / 255.0,
    }
    for op in (cfg.get("PreProcess", {}) or {}).get("transform_ops", []) or []:
        if isinstance(op, dict) and "NormalizeImage" in op:
            ni = op["NormalizeImage"]
            params["mean"] = np.array([float(x) for x in ni["mean"]], np.float32)
            params["std"] = np.array([float(x) for x in ni["std"]], np.float32)
            params["scale"] = parse_scale(ni.get("scale", 1.0 / 255.0))
    return params


def rec_chars(yml_path):
    """CTC character list (index 0 = blank) and rec image height from a yml."""
    with open(yml_path) as f:
        cfg = yaml.safe_load(f)
    pp = cfg.get("PostProcess", {}) or {}
    chars = ["<blank>"] + [str(c) for c in (pp.get("character_dict") or [])]
    img_h = 48
    for op in (cfg.get("PreProcess", {}) or {}).get("transform_ops", []) or []:
        if isinstance(op, dict) and "RecResizeImg" in op:
            img_h = int(op["RecResizeImg"]["image_shape"][1])
    return chars, img_h


def align_classes(chars, num_classes, model_name):
    """Match the dict to the model's class count: +0 = dict only, +1 = append ' '."""
    if num_classes == len(chars):
        return chars
    if num_classes == len(chars) + 1:
        return chars + [" "]
    print("WARNING: %s output has %d classes, dict has %d entries (+1 blank); "
          "truncating or padding the dictionary" % (model_name, num_classes, len(chars)))
    if num_classes < len(chars):
        return chars[:num_classes]
    return chars + [chr(0xE000 + i) for i in range(num_classes - len(chars))]


# ---------------------------------------------------------------- session ----

def load_session(path, threads, arena):
    so = ort.SessionOptions()
    so.intra_op_num_threads = threads
    so.inter_op_num_threads = 1
    so.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_ALL
    so.enable_cpu_mem_arena = arena
    so.log_severity_level = 3
    sess = ort.InferenceSession(path, sess_options=so,
                                providers=["CPUExecutionProvider"])
    return sess, sess.get_inputs()[0].name


class RecModel:
    """One recognition session plus its aligned character table."""

    def __init__(self, path, tier, threads, arena):
        self.sess, self.input_name = load_session(path, threads, arena)
        self.tier = tier
        chars, self.img_h = rec_chars(os.path.join(os.path.dirname(path),
                                                   "inference.yml"))
        num_classes = self.sess.get_outputs()[0].shape[2]
        if isinstance(num_classes, int):
            chars = align_classes(chars, num_classes, tier + "_rec")
        else:
            print("WARNING: %s_rec class count is dynamic; assuming dict+blank, "
                  "checking at first decode" % tier)
        self.chars = chars

    def decode_batch(self, blob):
        out = self.sess.run(None, {self.input_name: blob})[0]
        if out.shape[2] != len(self.chars):
            self.chars = align_classes(self.chars, out.shape[2],
                                       self.tier + "_rec")
        return [ctc_greedy_decode(p, self.chars) for p in out]


# ----------------------------------------------------------- det pipeline ----

def round_to(value, multiple):
    return max(multiple, multiple * int(math.floor(value / multiple + 0.5)))


def det_preprocess(img, max_side, params):
    """Resize to model input, normalise BGR; return (float32[1,3,H,W], (H, W))."""
    src_h, src_w = img.shape[:2]
    h, w = src_h, src_w
    if max_side > 0 and max(h, w) > max_side:
        scale = max_side / float(max(h, w))
        h = max(1, int(round(h * scale)))
        w = max(1, int(round(w * scale)))
    th = round_to(h, 32)
    tw = round_to(w, 32)
    resized = cv2.resize(img, (tw, th)) if (th, tw) != (src_h, src_w) else img
    x = resized.astype(np.float32) * params["scale"]
    x -= params["mean"]
    x /= params["std"]
    return np.transpose(x, (2, 0, 1))[None], (th, tw)


def box_score_fast(bitmap, box):
    """Mean probability inside the rotated rectangle (PaddleOCR box_score_fast)."""
    h, w = bitmap.shape[:2]
    box = box.copy()
    xmin = np.clip(np.floor(box[:, 0]).astype(np.int32), 0, w - 1)
    xmax = np.clip(np.ceil(box[:, 0]).astype(np.int32), 0, w - 1)
    ymin = np.clip(np.floor(box[:, 1]).astype(np.int32), 0, h - 1)
    ymax = np.clip(np.ceil(box[:, 1]).astype(np.int32), 0, h - 1)
    min_x, min_y = int(min(xmin)), int(min(ymin))
    max_x, max_y = int(max(xmax)), int(max(ymax))
    mask = np.zeros((max_y - min_y + 1, max_x - min_x + 1), np.uint8)
    box[:, 0] = np.clip(np.round(box[:, 0] - min_x), 0, max_x - min_x)
    box[:, 1] = np.clip(np.round(box[:, 1] - min_y), 0, max_y - min_y)
    pts = box[:, :2].astype(np.int32)
    if len(pts) == 4:
        cv2.fillConvexPoly(mask, pts, 1)
    else:
        cv2.fillPoly(mask, [pts], 1)
    count = int(mask.sum())
    if count == 0:
        return 0.0
    region = bitmap[min_y:max_y + 1, min_x:max_x + 1]
    return float((region * mask).sum()) / count


def order_points(pts):
    """Quad corners as [top-left, top-right, bottom-right, bottom-left]."""
    pts = np.asarray(pts, np.float32).reshape(4, 2)
    s = pts.sum(axis=1)          # TL = min x+y, BR = max x+y
    d = pts[:, 1] - pts[:, 0]    # TR = min y-x, BL = max y-x
    return np.array([pts[np.argmin(s)], pts[np.argmin(d)],
                     pts[np.argmax(s)], pts[np.argmax(d)]], np.float32)


def unclip_box(box, ratio):
    """Expand a quad by area*ratio/perimeter with a rounded pyclipper offset."""
    pts = np.asarray(box, np.float32)
    signed = cv2.contourArea(pts)
    if abs(signed) < 1.0:
        return None
    if signed < 0:  # keep pyclipper outer-path orientation consistent
        pts = pts[::-1]
    distance = abs(signed) * ratio / cv2.arcLength(pts, True)
    try:
        pco = pyclipper.PyclipperOffset()
        pco.AddPath([tuple(np.round(p).astype(np.int64)) for p in pts],
                    pyclipper.JT_ROUND, pyclipper.ET_CLOSEDPOLYGON)
        solutions = pco.Execute(distance)
    except pyclipper.ClipperException:
        return None
    if not solutions:
        return None
    largest = max(solutions,
                  key=lambda s: abs(cv2.contourArea(np.asarray(s, np.float32))))
    return np.array(largest, np.float32)


def db_postprocess(prob, params, src_h, src_w):
    """DB post-process: binarise, contours, box score, unclip, scale to source."""
    det_h, det_w = prob.shape
    binary = (prob > params["thresh"]).astype(np.uint8) * 255
    contours, _ = cv2.findContours(binary, cv2.RETR_LIST,
                                   cv2.CHAIN_APPROX_SIMPLE)
    boxes = []
    for contour in contours[:params["max_candidates"]]:
        if len(contour) < 3:
            continue
        rect = cv2.minAreaRect(contour)
        if min(rect[1]) < 3:
            continue
        box = cv2.boxPoints(rect)
        if box_score_fast(prob, box) < params["box_thresh"]:
            continue
        expanded = unclip_box(box, params["unclip_ratio"])
        if expanded is None or len(expanded) < 3:
            continue
        rect = cv2.minAreaRect(expanded.astype(np.float32))
        if min(rect[1]) < 3:
            continue
        boxes.append(order_points(cv2.boxPoints(rect)))
    scale_x = src_w / det_w
    scale_y = src_h / det_h
    for box in boxes:
        box[:, 0] *= scale_x
        box[:, 1] *= scale_y
    boxes.sort(key=lambda b: (b[:, 1].min(), b[:, 0].min()))
    return boxes


# ----------------------------------------------------------- rec pipeline ----

def crop_strip(img, box):
    """Perspective-warp a quad in the source image to a horizontal strip."""
    pts = order_points(box)
    src_h, src_w = img.shape[:2]
    left = int(np.floor(pts[:, 0].min()))
    top = int(np.floor(pts[:, 1].min()))
    right = int(np.ceil(pts[:, 0].max()))
    bottom = int(np.ceil(pts[:, 1].max()))
    # 2 px context margin, clamped to the image so the slice is never empty
    x0 = max(0, left - 2)
    y0 = max(0, top - 2)
    x1 = min(src_w, right + 2)
    y1 = min(src_h, bottom + 2)
    if x1 - x0 < 3 or y1 - y0 < 3:
        return None
    crop = img[y0:y1, x0:x1]
    pts[:, 0] -= x0
    pts[:, 1] -= y0
    w = max(3, int(max(np.linalg.norm(pts[0] - pts[1]),
                       np.linalg.norm(pts[3] - pts[2]))))
    h = max(3, int(max(np.linalg.norm(pts[0] - pts[3]),
                       np.linalg.norm(pts[1] - pts[2]))))
    dst = np.array([[0, 0], [w, 0], [w, h], [0, h]], np.float32)
    matrix = cv2.getPerspectiveTransform(pts.astype(np.float32), dst)
    strip = cv2.warpPerspective(crop, matrix, (w, h),
                                borderMode=cv2.BORDER_REPLICATE,
                                flags=cv2.INTER_CUBIC)
    if strip.shape[0] / float(max(1, strip.shape[1])) >= 1.5:
        strip = np.ascontiguousarray(np.rot90(strip))
    return strip


def strip_to_tensor(strip, img_h, max_w):
    """Resize to height 48 keeping aspect, normalise, pad width to a multiple of 8."""
    h, w = strip.shape[:2]
    rw = min(max(8, int(math.ceil(img_h * w / float(h)))), max_w)
    img = cv2.resize(strip, (rw, img_h))
    x = ((img.astype(np.float32) / 255.0) - 0.5) / 0.5
    x = np.transpose(x, (2, 0, 1))
    pad = (-x.shape[2]) % 8
    if pad:
        x = np.pad(x, ((0, 0), (0, 0), (0, pad)))
    return x


def ctc_greedy_decode(probs, chars):
    """Greedy CTC decode; returns (text, mean_conf, char_probs).

    confidence is the mean max probability of the kept timesteps; char_probs is
    the list of those per-character max probabilities so escalation rules can
    use the line's minimum. An empty line is ("", 0.0, []).
    """
    idx = probs.argmax(axis=1)
    best = probs.max(axis=1)
    texts, confs = [], []
    prev = -1
    for t, c in enumerate(idx):
        if c != 0 and c != prev and c < len(chars):
            texts.append(chars[c])
            confs.append(float(best[t]))
        prev = c
    if not texts:
        return "", 0.0, []
    return "".join(texts), float(np.mean(confs)), confs


def run_rec(model, tensors, batch):
    """Batch-decode rec tensors (sorted by width to cut padding).

    Returns one (text, mean_conf, char_probs) tuple per input tensor.
    """
    results = [("", 0.0, [])] * len(tensors)
    if not tensors:
        return results
    order = sorted(range(len(tensors)), key=lambda i: tensors[i].shape[2])
    for start in range(0, len(order), max(1, batch)):
        chunk = order[start:start + max(1, batch)]
        max_w = tensors[chunk[-1]].shape[2]
        blob = np.zeros((len(chunk), 3, model.img_h, max_w), np.float32)
        for j, i in enumerate(chunk):
            blob[j, :, :, :tensors[i].shape[2]] = tensors[i]
        decoded = model.decode_batch(blob)
        for j, i in enumerate(chunk):
            results[i] = decoded[j]
    return results


# ------------------------------------------------------- escalation rules ----

# Characters that mark a "code-ish" run inside a hard line (see hard_line).
_HARD_CODE_CHARS = set("0123456789.:-/xX")


def _is_ascii_letter(ch):
    return ("a" <= ch <= "z") or ("A" <= ch <= "Z")


def _is_digit(ch):
    return "0" <= ch <= "9"


def hard_line(text, args):
    """Return True when tiny's text looks like an error-prone "hard" line.

    A line is hard when it mixes a digit with an ASCII letter, when it holds a
    run of 3 or more characters from 0-9 . : - / x X together with at least one
    ASCII letter, or when it is longer than args.long_line characters. These
    capture the mixed alphanumeric / code-like strings (IP addresses, versions,
    ids) and long lines where tiny makes high-confidence mistakes.
    """
    if len(text) > args.long_line:
        return True
    has_letter = any(_is_ascii_letter(c) for c in text)
    has_digit = any(_is_digit(c) for c in text)
    if has_digit and has_letter:
        return True
    if has_letter:
        run = 0
        for ch in text:
            run = run + 1 if ch in _HARD_CODE_CHARS else 0
            if run >= 3:
                return True
    return False


def should_escalate(line, args):
    """Decide whether a tiny line is re-recognised by the fallback model.

    line is (text, mean_conf, char_probs); the active rule is args.escalate:
    mean -> mean conf < --threshold; min -> the line's lowest per-character
    probability < --min-threshold; pattern -> hard_line(); min+pattern ->
    either of the last two. An empty line has no per-character probabilities and
    is treated as its minimum being 0.0, so min and min+pattern escalate it.
    """
    text, conf, probs = line
    mode = args.escalate
    if mode == "mean":
        return conf < args.threshold
    if mode in ("min", "min+pattern"):
        if (min(probs) if probs else 0.0) < args.min_threshold:
            return True
    if mode in ("pattern", "min+pattern") and hard_line(text, args):
        return True
    return False


# ------------------------------------------------------------- pipeline ----

def process_image(path, args, det_sess, det_input, det_cfg, rec_model,
                  fb_model, timings):
    """Run one image once; append segment seconds to timings, return result dict."""
    result = {"file": os.path.basename(path), "boxes": 0, "lines": 0,
              "escalated": 0, "det_input": [0, 0]}
    t_all = time.perf_counter()

    img = cv2.imread(path)
    if img is None:
        sys.exit("error: cannot read image %s" % path)
    src_h, src_w = img.shape[:2]
    result["width"] = src_w
    result["height"] = src_h

    t0 = time.perf_counter()
    blob, (det_h, det_w) = det_preprocess(img, args.det_max_side, det_cfg)
    timings["det_preprocess"] = time.perf_counter() - t0
    result["det_input"] = [det_h, det_w]

    t0 = time.perf_counter()
    prob = det_sess.run(None, {det_input: blob})[0][0, 0]
    timings["det_inference"] = time.perf_counter() - t0

    t0 = time.perf_counter()
    boxes = db_postprocess(prob, det_cfg, src_h, src_w)
    timings["det_postprocess"] = time.perf_counter() - t0
    result["boxes"] = len(boxes)

    t0 = time.perf_counter()
    crops, tensors = [], []
    for box in boxes:
        strip = crop_strip(img, box)
        if strip is None:
            continue
        crops.append(strip)
        tensors.append(strip_to_tensor(strip, rec_model.img_h, 3200))
    lines = run_rec(rec_model, tensors, args.rec_batch)
    timings["rec"] = time.perf_counter() - t0
    result["lines"] = len(lines)

    if fb_model is not None:
        t0 = time.perf_counter()
        weak = [i for i in range(len(lines)) if should_escalate(lines[i], args)]
        fb_tensors = [strip_to_tensor(crops[i], fb_model.img_h, 3200)
                      for i in weak]
        fb_results = run_rec(fb_model, fb_tensors, args.rec_batch)
        for j, i in enumerate(weak):
            fb = fb_results[j]
            if args.prefer_fallback or fb[1] > lines[i][1]:
                lines[i] = fb
        timings["fallback"] = time.perf_counter() - t0
        result["escalated"] = len(weak)
    else:
        timings["fallback"] = 0.0

    timings["end_to_end"] = time.perf_counter() - t_all
    timings["det_total"] = (timings["det_preprocess"] + timings["det_inference"]
                            + timings["det_postprocess"])
    result["texts"] = lines
    return result


def median_over_runs(runs, key, warmup):
    """Median of one timing key over the measured repeats (all if warmup == 0)."""
    values = [r.get(key, 0.0) for r in (runs[warmup:] if warmup else runs)]
    return statistics.median(values) if values else 0.0


# ------------------------------------------------------------------ main ----

def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--det", required=True, choices=["tiny", "small", "medium"])
    ap.add_argument("--rec", required=True, choices=["tiny", "small", "medium"])
    ap.add_argument("--fallback", choices=["small", "medium"],
                    help="rec model to re-run low-confidence lines through")
    ap.add_argument("--threshold", type=float, default=0.9,
                    help="confidence below which lines are escalated (default 0.9)")
    ap.add_argument("--escalate", default="mean",
                    choices=["mean", "min", "pattern", "min+pattern"],
                    help="escalation rule: mean (mean conf < --threshold, the "
                         "default), min (lowest per-char prob < --min-threshold), "
                         "pattern (hard_line text match), min+pattern (either)")
    ap.add_argument("--min-threshold", type=float, default=0.6,
                    help="min / min+pattern: escalate when the line's lowest "
                         "per-char probability is below this (default 0.6)")
    ap.add_argument("--long-line", type=int, default=40,
                    help="pattern rule: a line longer than this is hard "
                         "(default 40)")
    ap.add_argument("--prefer-fallback", action="store_true",
                    help="always take the fallback result for escalated lines "
                         "instead of the higher-confidence one")
    ap.add_argument("--det-max-side", type=int, default=0,
                    help="cap the long side of the detection input (0 = native)")
    ap.add_argument("--threads", type=int, default=1,
                    help="ONNX Runtime intra_op threads (default 1)")
    ap.add_argument("--no-arena", action="store_true",
                    help="disable the ORT CPU memory arena")
    ap.add_argument("--rec-batch", type=int, default=1)
    ap.add_argument("--repeat", type=int, default=3,
                    help="runs per image; the first is warm-up (default 3)")
    ap.add_argument("--models", default=os.path.expanduser(
        "~/work/KVMPanel/upstream/ppocrv6"))
    ap.add_argument("--json-out", help="append one JSON object per run here")
    ap.add_argument("images", nargs="+")
    args = ap.parse_args()

    if args.repeat < 1:
        sys.exit("error: --repeat must be >= 1")
    cv2.setNumThreads(args.threads)
    arena = not args.no_arena
    warmup = 1 if args.repeat > 1 else 0

    print("config: det=%s rec=%s fallback=%s escalate=%s threshold=%g "
          "min_threshold=%g prefer_fallback=%s det_max_side=%d "
          "threads=%d arena=%s rec_batch=%d repeat=%d" % (
              args.det, args.rec, args.fallback or "-", args.escalate,
              args.threshold, args.min_threshold, args.prefer_fallback,
              args.det_max_side, args.threads, arena, args.rec_batch,
              args.repeat))

    memory = {"rss_after_imports_kb": proc_kb("VmRSS")}
    model_sizes = {}

    def model_path(tier, kind):
        path = os.path.join(args.models, "%s_%s" % (tier, kind),
                            "inference.onnx")
        if not os.path.isfile(path):
            sys.exit("error: model not found: %s" % path)
        model_sizes["%s_%s" % (tier, kind)] = os.path.getsize(path)
        return path

    t0 = time.perf_counter()
    det_path = model_path(args.det, "det")
    det_sess, det_input = load_session(det_path, args.threads, arena)
    det_cfg = det_params(os.path.join(os.path.dirname(det_path),
                                      "inference.yml"))
    rss_after_load = {"det": proc_kb("VmRSS")}

    rec_path = model_path(args.rec, "rec")
    rec_model = RecModel(rec_path, args.rec, args.threads, arena)
    rss_after_load["rec"] = proc_kb("VmRSS")

    fb_model = None
    if args.fallback:
        fb_model = RecModel(model_path(args.fallback, "rec"), args.fallback,
                            args.threads, arena)
        rss_after_load["fallback"] = proc_kb("VmRSS")
    print("sessions loaded in %.1f s" % (time.perf_counter() - t0))

    all_runs = {p: [] for p in args.images}
    last = {}
    for _ in range(args.repeat):
        for path in args.images:
            timings = {}
            last[path] = process_image(path, args, det_sess, det_input,
                                       det_cfg, rec_model, fb_model, timings)
            all_runs[path].append(timings)

    hwm_kb = proc_kb("VmHWM")

    images_out = []
    for path in args.images:
        runs = all_runs[path]
        res = last[path]
        medians = {key: median_over_runs(runs, key, warmup) * 1000.0
                   for key in ("det_preprocess", "det_inference",
                               "det_postprocess", "det_total", "rec",
                               "fallback", "end_to_end")}
        print("  %s %dx%d det %dx%d: %d boxes, %d lines, escalated %d" % (
            res["file"], res["width"], res["height"],
            res["det_input"][0], res["det_input"][1],
            res["boxes"], res["lines"], res["escalated"]))
        print("    median ms%s: det %.1f (pre %.1f inf %.1f post %.1f) "
              "rec %.1f fallback %.1f e2e %.1f" % (
                  "" if warmup else " (single run, no warm-up)",
                  medians["det_total"], medians["det_preprocess"],
                  medians["det_inference"], medians["det_postprocess"],
                  medians["rec"], medians["fallback"],
                  medians["end_to_end"]))
        for text, conf, _probs in res["texts"][:10]:
            print("      %.3f  %r" % (conf, text))
        out = dict(res)
        out.pop("texts")
        out["median_ms"] = {k: round(v, 2) for k, v in medians.items()}
        out["first_lines"] = [{"text": t, "confidence": round(c, 4)}
                              for t, c, _p in res["texts"][:10]]
        out["all_texts"] = [(t, c) for t, c, _p in res["texts"]]
        images_out.append(out)

    print("  memory: rss after imports %.1f MiB, after load det/rec/fallback "
          "%.1f/%.1f/%.1f MiB, peak HWM %.1f MiB" % (
              memory["rss_after_imports_kb"] / 1024.0,
              rss_after_load["det"] / 1024.0,
              rss_after_load["rec"] / 1024.0,
              rss_after_load.get("fallback", 0) / 1024.0,
              hwm_kb / 1024.0))
    print("  models: " + " ".join("%s %.1f MiB" % (k, v / 1048576.0)
                                  for k, v in sorted(model_sizes.items())))

    record = {
        "config": {
            "det": args.det, "rec": args.rec, "fallback": args.fallback,
            "threshold": args.threshold, "escalate": args.escalate,
            "min_threshold": args.min_threshold,
            "prefer_fallback": args.prefer_fallback,
            "long_line": args.long_line,
            "det_max_side": args.det_max_side,
            "threads": args.threads, "arena": arena,
            "rec_batch": args.rec_batch, "repeat": args.repeat,
            "warmup_excluded": bool(warmup),
        },
        "onnxruntime_version": ort.__version__,
        "opencv_version": cv2.__version__,
        "cpu_model": cpu_model(),
        "memory": {
            "rss_after_imports_kb": memory["rss_after_imports_kb"],
            "rss_after_load_kb": rss_after_load,
            "vmhwm_kb": hwm_kb,
        },
        "model_sizes_bytes": model_sizes,
        "images": images_out,
    }
    if args.json_out:
        with open(args.json_out, "a") as f:
            f.write(json.dumps(record, ensure_ascii=False) + "\n")
        print("appended run record to %s" % args.json_out)


if __name__ == "__main__":
    main()
