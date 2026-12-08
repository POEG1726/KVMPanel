#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# nnlib-hifi4 int8 kernel timing for the PP-OCRv6 tiny layers on the HiFi4
# simulator (same XCC RI-2020.4 / core aw_axi_cfg0 setup as xcc-gtcrn.sh).
#
#   xcc-ocr.sh gen             layer table + layers_gen.h (ocr-venv python, slow)
#   xcc-ocr.sh build           gen (unless SKIP_GEN=1) + compile bench_int8
#   xcc-ocr.sh run ideal       every kernel once, no --mem_model (all accesses ideal)
#   xcc-ocr.sh run ddr [lat]   same with cached system RAM and `lat` wait states
#   ONLY=N xcc-ocr.sh run ...  only layer N, log run-<mode>-N.log
#
# Output goes to $KVMPANEL_WORK/build/ocr-hifi4 (table on stdout, logs kept).
# Requires the NNLib build from software/firmware/gtcrn/xcc-gtcrn.sh nnlib.
set -e
XT=${XTENSA_TOOLS:-$HOME/opt/xtensa-ri-2020.4/RI-2020.4-linux/XtensaTools}
WORK=${KVMPANEL_WORK:-$HOME/work/KVMPanel}
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$WORK/build/ocr-hifi4
NN=$WORK/build/gtcrn/nnlib
PY=$WORK/build/ocr-venv/bin/python
export PATH=$XT/bin:$PATH XTENSA_SYSTEM=$XT/config XTENSA_CORE=aw_axi_cfg0
CORE=(--xtensa-system="$XT/config" --xtensa-core=aw_axi_cfg0)
mkdir -p "$OUT"

# same linker map as xcc-gtcrn.sh: 256 MB cached system RAM at 0x60000000
# takes .sram.bss so the big tensors fit; code in IRAM, stack/heap in DRAM0.
lsp_ddr() {
	local d=$OUT/lsp-ddr
	rm -rf "$d"
	mkdir -p "$d"
	local m=$XT/../aw_axi_cfg0/xtensa-elf/lib/sim/memmap.xmm
	sed 's/ \.sram\.rodata \.sram\.literal \.sram\.text \.sram\.data \.sram\.bss;/ ;/' "$m" > "$d/memmap.xmm"
	cat >> "$d/memmap.xmm" <<'MAP'

BEGIN ddr
0x60000000: sysram : ddr : 0x10000000 : writable ;
 ddr0 : C : 0x60000000 - 0x6fffffff : .sram.rodata .sram.data .sram.bss ;
END ddr
MAP
	cp "$XT/../aw_axi_cfg0/xtensa-elf/lib/sim/specs" "$d/"
	xt-genldscripts "${CORE[@]}" -b "$d" > /dev/null
}

# lat = wait states before the first beat of a line fill; a 64 B line is 4 beats of
# 128 bit with 1 extra wait state per beat; an eviction blocks the next read for lat/2.
memopts() {
	local lat=${1:-60}
	MEM=(--mem_model "--read_delay=$lat" --read_repeat=1 "--write_delay=$((lat / 2))" --write_repeat=1)
}

gen() {
	[ -x "$PY" ] || { echo "need $PY (software/ocr-bench/fetch.sh venv)"; exit 1; }
	"$PY" "$HERE/../layers.py" --json "$OUT/layers.json" --emit-c "$OUT/layers_gen.h"
}

build() {
	[ -f "$NN/lib/xa_nnlib.a" ] || { echo "run software/firmware/gtcrn/xcc-gtcrn.sh nnlib first"; exit 1; }
	[ -z "$SKIP_GEN" ] && gen
	lsp_ddr
	timeout 600 xt-clang "${CORE[@]}" -O3 -std=gnu11 -mcoproc -mlongcalls -Dhifi4 \
		-I"$NN/include" -I"$NN/include/nnlib" -I"$OUT" -mlsp="$OUT/lsp-ddr" \
		"$HERE/bench_int8.c" "$NN/lib/xa_nnlib.a" -lm -Wl,--gc-sections \
		-o "$OUT/bench_int8"
}

run() {
	local mode=${1:-ideal} lat=${2:-60} log
	local MEM=()
	case "$mode" in
	ddr) memopts "$lat"; log=$OUT/run-ddr$lat${ONLY:+-$ONLY}.log ;;
	ideal) log=$OUT/run-ideal${ONLY:+-$ONLY}.log ;;
	*) echo "usage: xcc-ocr.sh run ideal|ddr [lat]"; exit 1 ;;
	esac
	local ONLY_ARGS=()
	[ -n "${ONLY:-}" ] && ONLY_ARGS=("$ONLY")
	xt-run "${CORE[@]}" "${MEM[@]}" "$OUT/bench_int8" "${ONLY_ARGS[@]}" | tee "$log"
}

case "$1" in
gen) gen ;;
build) build ;;
run) shift; run "$@" ;;
*) sed -n '3,14p' "$0"; exit 1 ;;
esac
