#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# HiFi4 builds with Cadence XCC (RI-2020.4, core aw_axi_cfg0) in WSL.
#
#   xcc.sh ndsp                    build NatureDSP 5.10 into $WORK/ndsp
#   xcc.sh bench [ndsp] [blocks]   cycles per 10 ms block, four modes (ndsp 0 or 1)
#   xcc.sh test <name>...          run host tests (test_raw, ...) on the simulator
#   xcc.sh replay [ndsp]           compare the library against PC vectors (make vectors)
#
# The cycle-accurate simulator runs at a few MHz; the tests use --turbo and
# still take minutes (test_raw), 40 min (test_array) or hours (test_postfilter),
# mostly in the double-precision scene generation.
set -e
XT=${XTENSA_TOOLS:-$HOME/opt/xtensa-ri-2020.4/RI-2020.4-linux/XtensaTools}
WORK=${KVMPANEL_WORK:-$HOME/work/KVMPanel}
HERE=$(cd "$(dirname "$0")" && pwd)
LIB=$(cd "$HERE/.." && pwd)
OUT=$(cd "$LIB/../../.." && pwd)/build/xcc
NDSP=$WORK/build/ndsp/v510/NDSP_HiFi4_v510
NDSP_A=$NDSP/build/bin/NatureDSP_Signal-aw_axi_cfg0_llvm-Xtensa-release.a
export PATH=$XT/bin:$PATH XTENSA_SYSTEM=$XT/config XTENSA_CORE=aw_axi_cfg0
CORE="--xtensa-system=$XT/config --xtensa-core=aw_axi_cfg0"
# xt-clang 6.0 has hung at -O3 on small test files: every compile gets a timeout.
CC="timeout 300 xt-clang $CORE"
mkdir -p "$OUT"

ndsp() {
	local zip=$WORK/upstream/ndsplib-hifi4/NDSP_HiFi4/NDSP_HiFi4_v510.zip
	rm -rf "$WORK/build/ndsp/v510"
	mkdir -p "$WORK/build/ndsp/v510"
	(cd "$WORK/build/ndsp/v510" && unzip -q "$zip")
	chmod -R u+w "$NDSP"
	local mk=$NDSP/build/project/xtclang/library/makefile
	# Uninitialised-variable warnings in 5.10 are harmless; missing intrinsics are not.
	sed -i 's/^CFLAGS_DEPENDENT += -Werror$/CFLAGS_DEPENDENT += -Wno-error/' "$mk"
	make -C "$(dirname "$mk")" -j8 \
		CFLAGS_EXT="-include $HERE/ndsp_compat.h -Werror=implicit-function-declaration -Werror=int-conversion"
	ls -la "$NDSP_A"
}

bench() {
	local use=${1:-1} blocks=${2:-100} dir=$OUT/bench-ndsp${1:-1}
	local flags="-std=gnu11 -DMICARRAY_FLOAT=1 -DMICARRAY_NDSP=$use -I$LIB/include -I$LIB/src -I$NDSP/library/include"
	rm -rf "$dir"
	mkdir -p "$dir"
	for s in "$LIB"/src/*.c; do
		$CC -O3 $flags -c "$s" -o "$dir/$(basename "$s" .c).o"
	done
	$CC -O2 $flags -c "$HERE/bench.c" -o "$dir/bench.o"
	$CC -mlsp=sim "$dir"/*.o $([ "$use" = 1 ] && echo "$NDSP_A") -lm -o "$dir/bench"
	for mode in 0 1 2 3; do
		xt-run $CORE "$dir/bench" $mode "$blocks" | grep -v '^state'
	done
}

replay() {
	local use=${1:-1} dir=$OUT/replay-ndsp${1:-1}
	local flags="-std=gnu11 -DMICARRAY_FLOAT=1 -DMICARRAY_NDSP=$use -I$LIB/include -I$LIB/src -I$LIB/test -I$NDSP/library/include"
	lsp_big
	rm -rf "$dir"
	mkdir -p "$dir"
	for s in "$LIB"/src/*.c; do
		$CC -O3 $flags -c "$s" -o "$dir/$(basename "$s" .c).o"
	done
	$CC -O2 $flags -c "$LIB/test/replay.c" -o "$dir/replay.o"
	$CC -mlsp=$OUT/lsp-big "$dir"/*.o $([ "$use" = 1 ] && echo "$NDSP_A") -lm -o "$dir/replay"
	cd "$LIB"
	# The vectors sit next to speech.wav: ../../../build/micarray from here.
	time xt-run $CORE --turbo "$dir/replay" ../../../build/micarray/vectors
}

lsp_big() {
	local lsp=$OUT/lsp-big
	rm -rf "$lsp"
	mkdir -p "$lsp"
	cp "$HERE/sim-big.xmm" "$lsp/memmap.xmm"
	cp "$XT/../aw_axi_cfg0/xtensa-elf/lib/sim/specs" "$lsp/"
	xt-genldscripts $CORE -b "$lsp" > /dev/null
}

tests() {
	lsp_big
	local dir=$OUT/test
	mkdir -p "$dir"
	cd "$LIB"
	for t in "$@"; do
		make -s O="$dir" CC="$CC -mlsp=$OUT/lsp-big" CFLAGS="-O3 -DM_PI=3.14159265358979323846" "$dir/$t"
		# The tests read ../../../build/micarray/speech.wav relative to the library.
		(time xt-run $CORE --turbo "$dir/$t") 2>&1 | tee "$dir/$t.log"
	done
}

case "$1" in
ndsp) ndsp ;;
bench) shift; bench "$@" ;;
test) shift; tests "$@" ;;
replay) shift; replay "$@" ;;
*) sed -n '3,12p' "$0"; exit 1 ;;
esac
