#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# GTCRN / NNLib measurements on the HiFi4 simulator (XCC RI-2020.4, core aw_axi_cfg0).
#
#   xcc-gtcrn.sh nnlib                    build NNLib (float32 kernels) into $WORK/build/gtcrn/nnlib
#   xcc-gtcrn.sh gtcrn ideal|ddr [lat]    one GTCRN frame per layer, ideal memory or cached
#                                         system RAM with `lat` wait states (default 60)
#   xcc-gtcrn.sh micarray-build           micarray bench.c, state in DRAM1 (dram), in system RAM (ddr)
#                                         and with MICARRAY_GTCRN=1 in system RAM (nn)
#   xcc-gtcrn.sh micarray dram|ideal|ddr|dram-mem|nn|nn-ddr [lat] [blocks] [modes]
#                                         dram = as xcc.sh bench; ideal = state in system RAM, no memory model;
#                                         ddr = cached system RAM with `lat`; dram-mem = dram with memory model
#                                         nn = GTCRN build, ideal memory; nn-ddr = with `lat`
#   xcc-gtcrn.sh memtest ideal|ddr [lat]  what a cache miss costs in the simulator (bench_mem.c)
#   xcc-gtcrn.sh vectors                  export.py: PyTorch reference vectors (torch venv)
#   xcc-gtcrn.sh host                     C port vs PyTorch on the PC (gcc)
#   xcc-gtcrn.sh port ideal|ddr [lat] [frames]
#                                         C port on the simulator: same check plus cycles per stage
#
# Memory model: xt-run --mem_model simulates the 32 KB 4-way data cache (64 B lines),
# the local RAMs and a simple-delay PIF memory (--read_delay, --read_repeat,
# --write_delay).  Without it every access takes one cycle.
set -e
XT=${XTENSA_TOOLS:-$HOME/opt/xtensa-ri-2020.4/RI-2020.4-linux/XtensaTools}
WORK=${KVMPANEL_WORK:-$HOME/work/KVMPanel}
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$WORK/build/gtcrn
NNSRC=$WORK/upstream/nnlib-hifi4/xa_nnlib
NN=$OUT/nnlib
export PATH=$XT/bin:$PATH XTENSA_SYSTEM=$XT/config XTENSA_CORE=aw_axi_cfg0
CORE="--xtensa-system=$XT/config --xtensa-core=aw_axi_cfg0"
mkdir -p "$OUT"

nnlib() {
	rm -rf "$NN"
	mkdir -p "$NN"
	cp -r "$NNSRC"/. "$NN"/
	chmod -R u+w "$NN"
	# The makefile does not order the objs/ directory before the compiles under -j.
	mkdir -p "$NN/build/objs/nnlib"
	# Warnings (not errors); the build otherwise stops on harmless ones in xt-clang 6.0.
	make -C "$NN/build" -f makefile_nn_lib_hifi4 -j8 WARNING_AS_ERROR=0 XTCORE="$CORE" \
		DETECTED_CORE= hifi4=1 install 2>&1 | tail -30
	ls -la "$NN/lib"
}

# Linker map: the stock sim map with a 256 MB cached system RAM at 0x60000000 that
# takes the .sram.* sections; code stays in IRAM, stack and heap in DRAM0.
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
	xt-genldscripts $CORE -b "$d" > /dev/null
}

# lat = wait states before the first beat of a line fill; a 64 B line is 4 beats of
# 128 bit with 1 extra wait state per beat; an eviction blocks the next read for lat/2.
memopts() {
	local lat=${1:-60}
	echo "--mem_model --read_delay=$lat --read_repeat=1 --write_delay=$((lat / 2)) --write_repeat=1"
}

gtcrn() {
	local mode=${1:-ideal} lat=${2:-60} dir=$OUT/bench-gtcrn mem=
	if [ -z "$SKIP_BUILD" ]; then
		lsp_ddr
		mkdir -p "$dir"
		timeout 600 xt-clang $CORE -O3 -std=gnu11 -mcoproc -mlongcalls -Dhifi4 -DMODEL_INT16 -I"$NN/include" -I"$NN/include/nnlib" 			-mlsp="$OUT/lsp-ddr" "$HERE/bench_gtcrn.c" "$NN/lib/xa_nnlib.a" -lm -Wl,--gc-sections -o "$dir/bench_gtcrn"
	fi
	[ "$mode" = ddr ] && mem=$(memopts "$lat")
	xt-run $CORE $mem "$dir/bench_gtcrn" ${FRAMES:-24}
}

# micarray bench.c (read-only use of ../micarray) with NatureDSP, built as xcc.sh bench does.
# dram: unchanged bench.c, state in DRAM1.  ddr: same code, state moved to .sram.bss
# (cached system RAM); library tables (.rodata) stay in DRAM0 in both.
micarray_build() {
	local lib=$HERE/../micarray ndsp=$WORK/build/ndsp/v510/NDSP_HiFi4_v510 d=$OUT/micarray
	local flags="-std=gnu11 -DMICARRAY_FLOAT=1 -DMICARRAY_NDSP=1 -I$lib/include -I$lib/src -I$ndsp/library/include"
	local a=$ndsp/build/bin/NatureDSP_Signal-aw_axi_cfg0_llvm-Xtensa-release.a
	lsp_ddr
	rm -rf "$d"
	mkdir -p "$d"
	for f in "$lib"/src/*.c; do
		timeout 300 xt-clang $CORE -O3 $flags -c "$f" -o "$d/$(basename "$f" .c).o"
	done
	timeout 300 xt-clang $CORE -O2 $flags -c "$lib/hifi4/bench.c" -o "$d/bench_dram.o"
	sed 's/\.dram1\.bss/.sram.bss/' "$lib/hifi4/bench.c" > "$d/bench_ddr.c"
	timeout 300 xt-clang $CORE -O2 $flags -c "$d/bench_ddr.c" -o "$d/bench_ddr.o"
	mkdir -p "$d/lib"
	mv "$d"/bench_*.o "$d/lib/"
	timeout 300 xt-clang $CORE -mlsp=sim "$d"/*.o "$d/lib/bench_dram.o" "$a" -lm -o "$d/bench_dram"
	timeout 300 xt-clang $CORE -mlsp="$OUT/lsp-ddr" "$d"/*.o "$d/lib/bench_ddr.o" "$a" -lm -o "$d/bench_ddr"
	# nn: MICARRAY_GTCRN=1, state and GTCRN weights in system RAM.
	local n=$d/nn
	mkdir -p "$n"
	flags="$flags -DMICARRAY_GTCRN=1 -I$HERE -DBENCH_STATE_KB=400"
	for f in "$lib"/src/*.c "$HERE/gtcrn.c" "$HERE/gtcrn_dns3.c"; do
		timeout 300 xt-clang $CORE -O3 $flags '-DGTCRN_RODATA=__attribute__((section(".sram.rodata")))' \
			-c "$f" -o "$n/$(basename "$f" .c).o"
	done
	timeout 300 xt-clang $CORE -O2 $flags -c "$d/bench_ddr.c" -o "$d/lib/bench_nn.o"
	timeout 300 xt-clang $CORE -mlsp="$OUT/lsp-ddr" "$n"/*.o "$d/lib/bench_nn.o" "$a" -lm -o "$d/bench_nn"
}

# micarray run dram|ddr|ideal [lat] [blocks] [mode ...]; modes in parallel (0 raw, 1 dir s0, 2 dir s40, 3 auto+ref)
micarray() {
	local where=${1:-dram} lat=${2:-60} blocks=${3:-60} d=$OUT/micarray mem= bin
	shift 3 || true
	local modes=${*:-0 1 2 3}
	bin=$d/bench_$where
	case "$where" in
	ddr) mem=$(memopts "$lat") ;;
	dram-mem) mem=$(memopts "$lat"); bin=$d/bench_dram ;;
	ideal) bin=$d/bench_ddr ;;
	nn) bin=$d/bench_nn ;;
	nn-ddr) mem=$(memopts "$lat"); bin=$d/bench_nn ;;
	esac
	for m in $modes; do
		xt-run $CORE $mem "$bin" "$m" "$blocks" | grep -v '^state' &
	done
	wait
}

# memtest ideal|ddr [lat]: miss cost seen by the simulator (bench_mem.c)
memtest() {
	local mode=${1:-ideal} lat=${2:-60} dir=$OUT/memtest mem=
	lsp_ddr
	mkdir -p "$dir"
	timeout 300 xt-clang $CORE -O2 -mlsp="$OUT/lsp-ddr" "$HERE/bench_mem.c" -o "$dir/bench_mem"
	[ "$mode" = ddr ] && mem=$(memopts "$lat")
	xt-run $CORE $mem "$dir/bench_mem"
}

PY=${GTCRN_PY:-$WORK/build/gtcrn-venv/bin/python}
VEC=$WORK/build/gtcrn-port/vec
PORT_SRC="$HERE/gtcrn.c $HERE/gtcrn_dns3.c $HERE/gtcrn_test.c"

# vectors: spec_in/spec_out/layers.f32 from the upstream streaming model.
vectors() {
	"$PY" "$HERE/export.py" vectors "$VEC"
}

host() {
	mkdir -p "$OUT/port"
	gcc -O2 -std=gnu11 -Wall -Wextra -Werror $PORT_SRC -lm -o "$OUT/port/gtcrn_test_host"
	"$OUT/port/gtcrn_test_host" "$VEC"
}

# port ideal|ddr [lat] [frames]: weights, state and test buffers in cached
# system RAM (.sram.*), code in IRAM, stack in DRAM0.
port() {
	local mode=${1:-ideal} lat=${2:-60} frames=${3:-100} mem=
	if [ -z "$SKIP_BUILD" ]; then
		lsp_ddr
		mkdir -p "$OUT/port"
		timeout 600 xt-clang $CORE -O3 -std=gnu11 -mcoproc -mlongcalls -Wall -Wextra -Werror \
			-DGTCRN_PROF \
			'-DGTCRN_RODATA=__attribute__((section(".sram.rodata")))' \
			'-DGTCRN_BSS=__attribute__((section(".sram.bss")))' \
			-mlsp="$OUT/lsp-ddr" $PORT_SRC -lm -o "$OUT/port/gtcrn_test"
	fi
	[ "$mode" = ddr ] && mem=$(memopts "$lat")
	timeout 3600 xt-run $CORE $mem "$OUT/port/gtcrn_test" "$VEC" "$frames"
}

case "$1" in
memtest) shift; memtest "$@" ;;
nnlib) nnlib ;;
micarray-build) micarray_build ;;
micarray) shift; micarray "$@" ;;
gtcrn) shift; gtcrn "$@" ;;
vectors) vectors ;;
host) host ;;
port) shift; port "$@" ;;
*) sed -n '3,22p' "$0"; exit 1 ;;
esac
