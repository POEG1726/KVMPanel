#!/usr/bin/env python3
"""Score bench.py runs against gen_screens.py's truth.tsv.

Order-free character n-gram F1: for each image, whitespace is removed from
every truth and recognised line, character n-grams are taken inside each line
and the two multisets are intersected.  A line the detector splits in two or
merges with its neighbour only loses the n-grams across the cut, so the score
mostly measures recognition, not line segmentation.

usage: score.py truth.tsv results.jsonl [results.jsonl ...]
"""
import collections
import json
import sys

CATEGORIES = ("bios", "dialog", "dense", "terminal")


def norm(s):
    return "".join(s.split())


def grams(lines, n):
    c = collections.Counter()
    for s in lines:
        for k in range(len(s) - n + 1):
            c[s[k:k + n]] += 1
    return c


def load_truth(path):
    truth = collections.defaultdict(list)
    with open(path, encoding="utf-8") as f:
        next(f)
        for line in f:
            cols = line.rstrip("\n").split("\t")
            truth[cols[0]].append(norm(cols[5]))
    return truth


def f1(truth, run, n, category=None):
    hit = nt = nr = 0
    for im in run["images"]:
        if category and not im["file"].startswith(category):
            continue
        t = grams(truth[im["file"]], n)
        r = grams([norm(text) for text, _ in im["all_texts"]], n)
        hit += sum((t & r).values())
        nt += sum(t.values())
        nr += sum(r.values())
    p, r = hit / nr, hit / nt
    return 100 * 2 * p * r / (p + r), 100 * r, 100 * p


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__.strip().splitlines()[-1])
    truth = load_truth(sys.argv[1])
    for path in sys.argv[2:]:
        with open(path, encoding="utf-8") as f:
            for line in f:
                run = json.loads(line)
                c = run["config"]
                name = "%s/%s" % (c["det"], c["rec"])
                if c["fallback"]:
                    name += " -> %s@%g" % (c["fallback"], c["threshold"])
                g1 = f1(truth, run, 1)
                g3 = f1(truth, run, 3)
                cats = " ".join("%s %.1f" % (k, f1(truth, run, 3, k)[0]) for k in CATEGORIES)
                print("%-24s side=%-4s arena=%d  1-gram F1 %.1f  3-gram F1 %.1f (R %.1f P %.1f) | %s" % (
                    name, c["det_max_side"] or "orig", c["arena"], g1[0], g3[0], g3[1], g3[2], cats))


if __name__ == "__main__":
    main()
