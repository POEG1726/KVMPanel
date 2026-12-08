#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Run the full PP-OCRv6 bench.py matrix over a directory of PNG screenshots,
# then print the summary table.
#
# Usage: run_all.sh [image-dir] [results.jsonl]
# Env:   PY (venv python), OCR_MODELS (ppocrv6 model dir)
set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PY="${PY:-$HOME/work/KVMPanel/build/ocr-venv/bin/python}"
OCR_MODELS="${OCR_MODELS:-$HOME/work/KVMPanel/upstream/ppocrv6}"
IMG_DIR="${1:-/mnt/d/MyProj/KVMPanel/build/ocr-screens}"
OUT="${2:-/mnt/d/MyProj/KVMPanel/build/ocr-results.jsonl}"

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

# Single tier, mixed tier and cascade, at native and 1280 detection side.
for side in 0 1280; do
    run --det tiny   --rec tiny   --det-max-side "$side" --threads 1
    run --det small  --rec small  --det-max-side "$side" --threads 1
    run --det medium --rec medium --det-max-side "$side" --threads 1
    run --det tiny   --rec small  --det-max-side "$side" --threads 1
    run --det tiny   --rec medium --det-max-side "$side" --threads 1
    run --det tiny --rec tiny --fallback small  --threshold 0.9 \
        --det-max-side "$side" --threads 1
    run --det tiny --rec tiny --fallback medium --threshold 0.9 \
        --det-max-side "$side" --threads 1
    run --det tiny --rec tiny --fallback small  --threshold 0.8 \
        --det-max-side "$side" --threads 1
done

# Threading and arena variants for the two candidate production configs.
run --det tiny --rec tiny --threads 2
run --det tiny --rec tiny --fallback small --threshold 0.9 --threads 2
run --det tiny --rec tiny --no-arena
run --det tiny --rec tiny --fallback small --threshold 0.9 --no-arena

# Closest to the board: no arena, detection long side 960 and 1280.
for side in 960 1280; do
    run --det tiny   --rec tiny   --det-max-side "$side" --threads 1 --no-arena
    run --det tiny   --rec tiny   --fallback small  --threshold 0.9 --det-max-side "$side" --threads 1 --no-arena
    run --det tiny   --rec tiny   --fallback medium --threshold 0.9 --det-max-side "$side" --threads 1 --no-arena
    run --det small  --rec small  --det-max-side "$side" --threads 1 --no-arena
    run --det medium --rec medium --det-max-side "$side" --threads 1 --no-arena
done

echo "matrix wall time: $((SECONDS - start))s for $(wc -l < "$OUT" 2>/dev/null || echo 0) runs"

"$PY" "$HERE/summary.py" "$OUT"
