#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# sram-test.sh
# Created on Dec 07, 2026
# Author: @POEG1726
#
# Board-side runner for the HiFi4 local-SRAM probe (hifi4-sramtest.elf).
# Loads the probe through the sunxi HiFi4 remoteproc, waits for the result
# page at 0x4fc02000 (uncached DDR view) and decodes it with decode.py.
#
# The sunxi HiFi4 driver loads and starts the firmware in one step
# ("echo start > state" does request_firmware + releases the runstall), so
# the skip block is written to 0x4fc01f00 BEFORE that echo; the probe reads
# it first thing at boot and the ELF image never touches 0x4fc01f00.
#
# Requires root and /dev/mem (devmem or busybox devmem). The script only
# touches the dsp_data DDR page (no-map reserved memory, not System RAM),
# so it works with CONFIG_DEVMEM=y as long as CONFIG_STRICT_DEVMEM is off or
# the kernel boots with iomem=relaxed; the KVMPanel kernel configs have
# STRICT_DEVMEM off. If every devmem read of 0x4fc02000 fails, check those
# two first. The DSP local RAM (0x00420000-0x0045ffff) is never read from
# Linux: only the DSP sees it at those addresses.

set -u

RESULT=0x4fc02000
SKIP_BASE=0x4fc01f00
MAGIC_SRT1=0x31545253
MAGIC_SRTP=0x54505253
DEFAULT_FIRMWARE="kvmpanel/hifi4-echo.elf"
FW_NAME="kvmpanel/hifi4-sramtest.elf"
FW_DIR=/lib/firmware/kvmpanel

SCRIPT_DIR=$(dirname "$0")
ELF_SRC="$SCRIPT_DIR/hifi4-sramtest.elf"
SKIPS=""
TIMEOUT=10

usage() {
	cat >&2 <<'EOF'
usage: sram-test.sh [--elf PATH] [--skip P1,P2..] [--skip-addr A1,A2..]
                    [--skip-above ADDR] [--timeout SECONDS]
  --skip       probe point numbers to skip (see the layout comment in
               sramtest.c: 0 control, 1-7 DRAM0, 8-14 DRAM1, 15-270 sweep)
  --skip-addr  addresses to skip (0x4fc03080 or any probed DRAM address)
  --skip-above skip every point of ADDR's bank at or above ADDR (use the
               address a hung run reports; may be given once per bank)
  --elf        probe ELF to load (default: next to this script)
Read /dev/mem access is required; run as root.
EOF
	exit 1
}

# addr2points: comma/space separated addresses -> probe point numbers
# (same numbering as sramtest.c).
addr2points() {
	old_ifs=$IFS
	IFS=', '
	for a in $1; do
		p=""
		case "$a" in
		0x4fc03080) p=0 ;;
		0x00420000) p=1 ;; 0x00427ffc) p=2 ;; 0x00428000) p=3 ;;
		0x0042fffc) p=4 ;; 0x00430000) p=5 ;; 0x00437ffc) p=6 ;;
		0x0043fffc) p=7 ;;
		0x00440000) p=8 ;; 0x00447ffc) p=9 ;; 0x00448000) p=10 ;;
		0x0044fffc) p=11 ;; 0x00450000) p=12 ;; 0x00457ffc) p=13 ;;
		0x0045fffc) p=14 ;;
		0x004[2345]*)
			off=$((a - 0x00420000))
			if [ $((off & 0x3ff)) -ne 0 ] ||
			   [ "$off" -ge $((256 * 0x400)) ]; then
				echo "bad skip address: $a" >&2
				return 1
			fi
			p=$((15 + off / 0x400)) ;;
		*)
			echo "bad skip address: $a" >&2
			return 1 ;;
		esac
		printf '%s ' "$p"
	done
	IFS=$old_ifs
}

MAIN_ADDRS="0x00420000 0x00427ffc 0x00428000 0x0042fffc 0x00430000 0x00437ffc
0x0043fffc 0x00440000 0x00447ffc 0x00448000 0x0044fffc 0x00450000 0x00457ffc
0x0045fffc"

# above2points ADDR: every main and sweep point in ADDR's bank at or above
# ADDR. Memory that is missing at ADDR is missing above it too, so one
# rerun skips the rest of the bank instead of one point per rerun.
above2points() {
	a=$(($1))
	if [ "$a" -ge $((0x00420000)) ] && [ "$a" -lt $((0x00440000)) ]; then
		hi=$((0x00440000))
	elif [ "$a" -ge $((0x00440000)) ] && [ "$a" -lt $((0x00460000)) ]; then
		hi=$((0x00460000))
	else
		echo "bad --skip-above address: $1" >&2
		return 1
	fi
	p=1
	for m in $MAIN_ADDRS; do
		[ $((m)) -ge "$a" ] && [ $((m)) -lt "$hi" ] && printf '%s ' "$p"
		p=$((p + 1))
	done
	k=0
	while [ "$k" -lt 256 ]; do
		m=$((0x00420000 + k * 0x400))
		[ "$m" -ge "$a" ] && [ "$m" -lt "$hi" ] && printf '%s ' $((15 + k))
		k=$((k + 1))
	done
}

while [ $# -gt 0 ]; do
	case "$1" in
	--elf) ELF_SRC=${2:-}; shift 2 ;;
	--skip) SKIPS="$SKIPS $(echo "${2:-}" | tr ',' ' ')"; shift 2 ;;
	--skip-addr)
		pts=$(addr2points "${2:-}") || exit 1
		SKIPS="$SKIPS $pts"
		shift 2 ;;
	--skip-above)
		pts=$(above2points "${2:-}") || exit 1
		SKIPS="$SKIPS $pts"
		shift 2 ;;
	--timeout) TIMEOUT=${2:-}; shift 2 ;;
	-h | --help) usage ;;
	*) echo "unknown option: $1" >&2; usage ;;
	esac
done

# ---------------------------------------------------------------- root + devmem
if [ "$(id -u)" -ne 0 ]; then
	echo "must run as root" >&2
	exit 1
fi

if command -v devmem >/dev/null 2>&1; then
	DM="devmem"
elif busybox devmem "$RESULT" >/dev/null 2>&1; then
	DM="busybox devmem"
else
	echo "no devmem (or busybox devmem) found; cannot access /dev/mem" >&2
	exit 1
fi

# dm_read: normalized lowercase 0x%08x word (devmem flavours differ).
dm_read() {
	v=$($DM "$1" 32 2>/dev/null | tr -d '[:space:]')
	case "$v" in
	'') return 1 ;;
	esac
	printf '0x%08x\n' "$((v))"
}
dm_write() { $DM "$1" 32 "$2" >/dev/null; }

# ------------------------------------------------------------------ remoteproc
RP=""
for d in /sys/class/remoteproc/remoteproc*; do
	[ -e "$d/state" ] || continue
	if grep -q 1700000 "$d/name" 2>/dev/null; then
		RP=$d
		break
	fi
done
if [ -z "$RP" ]; then
	echo "HiFi4 remoteproc (name containing 1700000) not found" >&2
	exit 1
fi
echo "using $RP ($(cat "$RP/name"))"

[ -f "$ELF_SRC" ] || { echo "firmware ELF not found: $ELF_SRC" >&2; exit 1; }

# Stop the old firmware if it is running; it owns the DDR view otherwise.
if [ "$(cat "$RP/state")" != "offline" ]; then
	echo stop > "$RP/state" || true
	sleep 1
fi

mkdir -p "$FW_DIR"
cp "$ELF_SRC" "$FW_DIR/hifi4-sramtest.elf"
echo "$FW_NAME" > "$RP/firmware" || {
	echo "cannot set the firmware attribute" >&2
	exit 1
}

# --------------------------------------------------------------- skip block
# Nine skip-bit words, decimal, bit i of the concatenation = skip point i.
s0=0 s1=0 s2=0 s3=0 s4=0 s5=0 s6=0 s7=0 s8=0
for p in $SKIPS; do
	case "$p" in
	'' | *[!0-9]*) echo "bad skip point: $p" >&2; exit 1 ;;
	esac
	if [ "$p" -gt 270 ]; then
		echo "skip point $p out of range (0..270)" >&2
		exit 1
	fi
	wi=$((p / 32))
	bit=$((1 << (p - wi * 32)))
	case "$wi" in
	0) s0=$((s0 | bit)) ;; 1) s1=$((s1 | bit)) ;; 2) s2=$((s2 | bit)) ;;
	3) s3=$((s3 | bit)) ;; 4) s4=$((s4 | bit)) ;; 5) s5=$((s5 | bit)) ;;
	6) s6=$((s6 | bit)) ;; 7) s7=$((s7 | bit)) ;; 8) s8=$((s8 | bit)) ;;
	esac
done
# Always rewrite the block: DDR keeps the previous run's skip list otherwise.
dm_write $((SKIP_BASE + 4)) 1
dm_write $((SKIP_BASE + 8)) 9
dm_write $((SKIP_BASE + 12)) 0
i=0
for wv in $s0 $s1 $s2 $s3 $s4 $s5 $s6 $s7 $s8; do
	dm_write $((SKIP_BASE + 16 + i * 4)) "$wv"
	i=$((i + 1))
done
if [ -n "$SKIPS" ]; then
	dm_write "$SKIP_BASE" "$MAGIC_SRTP"
	echo "skip points:${SKIPS}"
else
	dm_write "$SKIP_BASE" 0
fi
# Clear the previous run's header so a firmware that never boots cannot be
# mistaken for a finished run.
dm_write "$RESULT" 0
dm_write $((RESULT + 8)) 0

echo "starting $FW_NAME"
echo start > "$RP/state" || {
	echo "remoteproc start failed, see dmesg" >&2
	echo "$DEFAULT_FIRMWARE" > "$RP/firmware" || true
	exit 1
}

# ------------------------------------------------------------- start + poll
state_addr=$((RESULT + 8))
hb_addr=$((RESULT + 36))
step_addr=$((RESULT + 28))
step_op=$((RESULT + 32))

state="0x00000000"
hb=""
last_hb=""
stall=0
echo "waiting up to ${TIMEOUT}s for the result page..."
i=0
while [ "$i" -lt $((TIMEOUT * 10)) ]; do
	i=$((i + 1))
	magic=$(dm_read "$RESULT") || { sleep 0.1; continue; }
	[ "$magic" = "$MAGIC_SRT1" ] || { sleep 0.1; continue; }
	state=$(dm_read "$state_addr")
	hb=$(dm_read "$hb_addr")
	[ "$state" = "0x00000001" ] || break	# DONE, HALTED or unknown
	if [ "$hb" = "$last_hb" ] && [ -n "$hb" ]; then
		stall=$((stall + 1))
		[ "$stall" -ge 20 ] && break	# heartbeat idle 2 s
	else
		stall=0
		last_hb=$hb
	fi
	sleep 0.1
done

RESULT_RC=0
case "$state" in
0x00000002 | 0x00000003)
	[ "$state" = "0x00000003" ] &&
		echo "firmware reported HALTED (KVEX), see the record below" ;;
*)
	RESULT_RC=2
	magic=$(dm_read "$RESULT")
	if [ "$magic" != "$MAGIC_SRT1" ]; then
		echo "TIMEOUT: no result magic - firmware did not boot" >&2
		echo "check dmesg, the firmware path and $RP/state" >&2
	else
		hung=$(dm_read $step_addr)
		echo "TIMEOUT: probe hung at address $hung op $(dm_read $step_op) (heartbeat $hb)" >&2
		echo "rerun, skipping the rest of that bank:" >&2
		echo "  $0 --skip-above $hung" >&2
	fi
	echo "stopping the DSP (runstall + core reset via remoteproc)" >&2
	echo stop > "$RP/state" || {
		echo "remoteproc stop failed. Stop the core by hand:" >&2
		echo "  runstall: set bit 0 of DSP_CTRL0 0x01700004" >&2
		echo "    (sunxi_hifi4_rproc.c SUNXI_DSP_CTRL0/SUNXI_DSP_RUNSTALL)" >&2
		echo "  RST_DSP: clear bit 16 of CCU 0x02001c7c, active low" >&2
		echo "    (drivers/clk/sunxi-ng/ccu-sun20i-d1.c:1306)" >&2
		echo "  v=\$(devmem 0x01700004 32); devmem 0x01700004 32 \$((v | 1))" >&2
		echo "  v=\$(devmem 0x02001c7c 32); devmem 0x02001c7c 32 \$((v & ~(1<<16)))" >&2
		echo "If even that does not respond, power-cycle the board." >&2
	}
	;;
esac

# --------------------------------------------------------------------- dump
dump_words() {	# dump_words BASE COUNT
	base=$1
	count=$2
	i=0
	while [ "$i" -lt "$count" ]; do
		printf '0x%08x %s\n' "$((base + i * 4))" \
			"$(dm_read $((base + i * 4)) || echo 0xdeadbeef)"
		i=$((i + 1))
	done
}

n_main=$(dm_read $((RESULT + 12)) || echo 0x0)
n_sweep=$(dm_read $((RESULT + 16)) || echo 0x0)
n_alias=$(dm_read $((RESULT + 20)) || echo 0x0)
n_main=$((n_main > 20 ? 20 : n_main))
n_sweep=$((n_sweep > 256 ? 256 : n_sweep))
n_alias=$((n_alias > 6 ? 6 : n_alias))

DUMP=$(mktemp)
{
	dump_words "$RESULT" 16
	dump_words $((RESULT + 64)) $((n_main * 10))
	dump_words 0x4fc02400 $((n_sweep * 3))
	dump_words 0x4fc03000 $((n_alias * 4))
	dump_words 0x4fc00f00 6
	dump_words 0x4fc00f40 4
	dump_words 0x4fc00f80 1
} >>"$DUMP"

if command -v python3 >/dev/null 2>&1 && [ -f "$SCRIPT_DIR/decode.py" ]; then
	python3 "$SCRIPT_DIR/decode.py" "$DUMP"
else
	echo "== raw result words (need python3 + decode.py for a table) =="
	cat "$DUMP"
fi
rm -f "$DUMP"

# ----------------------------------------------------------------- restore
# The probe spins after DONE/HALTED; stop it (the result page stays in DDR).
if [ "$(cat "$RP/state")" != "offline" ]; then
	echo stop > "$RP/state" || echo "remoteproc stop failed" >&2
fi
echo "$DEFAULT_FIRMWARE" > "$RP/firmware" || true
echo "firmware attribute restored to $DEFAULT_FIRMWARE; DSP left offline"

exit "$RESULT_RC"
