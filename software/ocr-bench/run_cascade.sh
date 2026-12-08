#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Compare tiny -> small cascade escalation rules (bench.py --escalate ...) over
# a directory of PNG screenshots, then print the summary and score tables.
#
# Usage: run_cascade.sh [image-dir] [results.jsonl]
# Env:   PY (venv python), OCR_MODELS (ppocrv6 model dir)
set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PY="${PY:-$HOME/work/KVMPanel/build/ocr-venv/bin/python}"
OCR_MODELS="${OCR_MODELS:-$HOME/work/KVMPanel/upstream/ppocrv6}"
IMG_DIR="${1:-/mnt/d/MyProj/KVMPanel/build/ocr-screens}"
OUT="${2:-$ROOT/build/ocr-cascade.jsonl}"

rm -f "$OUT"

shopt -s nullglob
mapfile -t IMAGES < <(printf '%s\n' "$IMG_DIR"/*.png)
if [ "${#IMAGES[@]}" -eq 0 ]; then
    echo "error: no PNG images in $IMG_DIR" >&2
    exit 1
fi
echo "images: ${#IMAGES[@]} from $IMG_DIR -> $OUT"

run() {
    echo "==== bench $* ===="
    "$PY" "$HERE/bench.py" --models "$OCR_MODELS" --json-out "$OUT" \
        "$@" "${IMAGES[@]}" || echo "FAILED: $*" >&2
}

start=$SECONDS

# tiny detection + tiny recognition, escalating suspect lines to small, all at
# the board-like settings: detection long side 960, one thread, no arena.
# mean(0.9) is today's cascade baseline; the others try better triggers. Each
# rule runs once, then again with --prefer-fallback (always take small's answer).
COMMON="--det tiny --rec tiny --fallback small --det-max-side 960 --threads 1 --no-arena"
for prefb in "" "--prefer-fallback"; do
    run $COMMON --escalate mean        --threshold 0.9    $prefb
    run $COMMON --escalate min         --min-threshold 0.5 $prefb
    run $COMMON --escalate min         --min-threshold 0.6 $prefb
    run $COMMON --escalate min         --min-threshold 0.7 $prefb
    run $COMMON --escalate min         --min-threshold 0.8 $prefb
    run $COMMON --escalate pattern                         $prefb
    run $COMMON --escalate min+pattern --min-threshold 0.6 $prefb
done

# Reference for the accuracy ceiling: tiny detection + small recognition on
# every line (the current choice, about 3x the cascade time).
run --det tiny --rec small --det-max-side 960 --threads 1 --no-arena

echo "matrix wall time: $((SECONDS - start))s for $(wc -l < "$OUT" 2>/dev/null || echo 0) runs"

echo "==== summary ===="
"$PY" "$HERE/summary.py" "$OUT"

echo "==== score ===="
"$PY" "$HERE/score.py" "$IMG_DIR/truth.tsv" "$OUT"
