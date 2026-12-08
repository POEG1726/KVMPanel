#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Download the PP-OCRv6 ONNX models (Apache-2.0, huggingface.co/PaddlePaddle)
# and set up the Python environment for the benchmark, both in WSL.
#
#   fetch.sh models   six models into $MODELS, pinned to the revisions below
#   fetch.sh venv     numpy, onnx, onnxruntime, opencv, pyclipper ... into $VENV
set -e
WORK=${KVMPANEL_WORK:-$HOME/work/KVMPanel}
MODELS=${OCR_MODELS:-$WORK/upstream/ppocrv6}
VENV=${OCR_VENV:-$WORK/build/ocr-venv}

# Hugging Face revision of each PaddlePaddle/PP-OCRv6_<name>_onnx repo.
REVS="
tiny_det   2ba1506c0380b8f0b03dd142459aac66d4421f6c
tiny_rec   2612ab37152ae0a677521bae4e1e3d4fb4cf7c30
small_det  28fe5895c24fd108c19eb3e8479f4ab385fbfc62
small_rec  b8f84f0b80c529de40b4fbb3544b84fa7233a513
medium_det 61323801669c338b7891481ec7bac61ce31b576a
medium_rec 50c7eacafc52fa7bcf4194e8cd08e46f8558504b
"

models() {
	echo "$REVS" | while read -r name rev; do
		[ -n "$name" ] || continue
		local dir=$MODELS/$name
		mkdir -p "$dir"
		for f in inference.onnx inference.yml; do
			[ -s "$dir/$f" ] && continue
			curl -fsSL --retry 3 -o "$dir/$f.part" \
				"https://huggingface.co/PaddlePaddle/PP-OCRv6_${name}_onnx/resolve/$rev/$f"
			mv "$dir/$f.part" "$dir/$f"
		done
		echo "$rev" > "$dir/REVISION"
		ls -l "$dir"/inference.onnx
	done
}

venv() {
	# uv works without the distribution's python3-venv package.
	uv venv -q -p 3.12 "$VENV"
	VIRTUAL_ENV=$VENV uv pip install -q numpy onnx onnxruntime opencv-python-headless pyclipper shapely pillow pyyaml psutil
	"$VENV/bin/python" -c "import onnxruntime, onnx, cv2; print('onnxruntime', onnxruntime.__version__, 'onnx', onnx.__version__, 'cv2', cv2.__version__)"
}

case "$1" in
models) models ;;
venv) venv ;;
*) sed -n '3,9p' "$0"; exit 1 ;;
esac
