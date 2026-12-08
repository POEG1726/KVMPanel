#!/bin/sh
# PID 1 for the USB/IP passthrough smoke. The fake USB/IP server, the VHCI
# importer (kvmpanel-usbproxy), the gadget (dummy_udc) and the host that
# enumerates it (dummy_hcd) all run inside this one guest.
set -eu
export PATH=/sbin:/bin:/usr/sbin:/usr/bin
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t tmpfs tmpfs /run
mount -t configfs configfs /sys/kernel/config 2>/dev/null || :
trap 'poweroff -f' EXIT
ip link set lo up
export UDC=dummy_udc.0
for slot in cdrom disk shared; do
	dd if=/dev/zero of="/tmp/$slot.img" bs=2048 count=512 2>/dev/null
done
export CDROM_IMAGE=/tmp/cdrom.img DISK_IMAGE=/tmp/disk.img SHARE_IMAGE=/tmp/shared.img
# dummy_hcd cannot carry isochronous audio; the companion interface would be
# a second vendor-class interface next to the passthrough one.
export MICROPHONE=0 COMPANION=0
pt=/run/kvmpanel-pt

wait_for() {
	for n in 1 2 3 4 5 6 7 8 9 10; do
		if "$@"; then return 0; fi
		sleep 1
	done
	echo "Timed out: $*" >&2
	return 1
}

# Read proxy lines until one contains $1; fail on EOF or a stop/error event.
expect_event() {
	while IFS= read -r line <&4; do
		echo "proxy: $line"
		case $line in
		*"\"event\":\"$1\""*) last=$line; return 0 ;;
		*'"event":"stopped"'* | *'"event":"error"'*) return 1 ;;
		esac
	done
	echo "proxy exited before $1" >&2
	return 1
}

usbip_fake_fido --listen 127.0.0.1:3240 &
fake=$!
server_up() { kvmpanel-usbproxy list --server 127.0.0.1:3240 > /dev/null 2>&1; }
wait_for server_up

mkdir -p "$pt"
mkfifo /tmp/proxy.in /tmp/proxy.out
kvmpanel-usbproxy run --server 127.0.0.1:3240 --busid 1-1 --dir "$pt" \
	< /tmp/proxy.in > /tmp/proxy.out &
proxy=$!
exec 3> /tmp/proxy.in 4< /tmp/proxy.out
expect_event attached
expect_event device
# serde_json sorts keys: each interface object starts with its backend.
case $last in
*'"backend":"hid"'*'"number":0,'*'"backend":"ffs"'*'"number":1,'*) ;;
*) echo "expected interface 0 on hid and interface 1 on ffs" >&2; exit 1 ;;
esac
echo '{"select":[{"interface":0,"backend":"hid"},{"interface":1,"backend":"ffs"}]}' >&3
expect_event prepared
case $last in *'"hid":1,"in":2,"out":2'*) ;; *) echo "unexpected endpoint cost" >&2; exit 1 ;; esac
# Two more IN endpoints exceed USB0's five, so free one as kvmd's release
# plan would (microphone and ACM are already off): merge the two mice.
MERGE_MICE=1 PASSTHROUGH_DIR=$pt kvmpanel-gadget start
expect_event running
echo "PASS proxy imported, prepared and relaying the FIDO and loopback interfaces"

# The passthrough HID interface shows up on the dummy_hcd host as a hidraw
# node whose report descriptor starts with Usage Page 0xF1D0.
find_fido() {
	for rd in /sys/class/hidraw/hidraw*/device/report_descriptor; do
		[ -e "$rd" ] || continue
		if [ "$(od -An -tx1 -N3 "$rd" | tr -d ' ')" = 06d0f1 ]; then
			rd=${rd%/device/report_descriptor}
			fido=/dev/${rd##*/}
			return 0
		fi
	done
	return 1
}
wait_for find_fido

# CTAPHID INIT on the broadcast CID with an 8-byte nonce. hidraw takes a
# leading report ID 0 because the descriptor declares none.
nonce='\021\042\063\104\125\146\167\210'
{
	printf '\000\377\377\377\377\206\000\010'
	printf "$nonce"
	dd if=/dev/zero bs=49 count=1 2>/dev/null
} > /tmp/init.req
exec 5<> "$fido"
dd if=/tmp/init.req bs=65 count=1 >&5 2>/dev/null
dd bs=64 count=1 of=/tmp/init.rsp <&5 2>/dev/null
exec 5<&-
[ "$(od -An -tx1 -N7 /tmp/init.rsp | tr -d ' ')" = ffffffff860011 ]
printf "$nonce" > /tmp/nonce
dd if=/tmp/init.rsp of=/tmp/echo bs=1 skip=7 count=8 2>/dev/null
cmp /tmp/nonce /tmp/echo
echo "PASS CTAPHID INIT answered through VHCI, proxy and f_hid"

# The vendor bulk loopback (interface 1) is hosted on FunctionFS. Only the
# gadget (default VID:PID) counts; the imported device on vhci_hcd has the
# same interface but belongs to the proxy. 512 B is one full high-speed
# packet without a terminator, 1000 B ends with a short packet, 64 B is a
# whole full-speed packet on the remote side.
for size in 512 1000 64; do
	usb_bulk_echo --device 1d6b:0104 --size "$size"
done
echo "PASS bulk loopback through VHCI, proxy and FunctionFS"

# Losing the remote device stops the proxy, which detaches its VHCI port.
kill "$fake"
stopped=no
while IFS= read -r line <&4; do
	echo "proxy: $line"
	case $line in *'"event":"stopped"'*) stopped=yes; break ;; esac
done
[ "$stopped" = yes ]
if wait "$proxy"; then echo "proxy exited 0 after losing the device" >&2; exit 1; fi
grep -q '^hs  .... 006' /sys/devices/platform/vhci_hcd.0/status && exit 1
echo "PASS proxy stopped and released its VHCI port when the server went away"

# Restore the default combination, as kvmd does after a session.
kvmpanel-gadget stop
kvmpanel-gadget start
configured() { [ "$(cat "/sys/class/udc/$UDC/state")" = configured ]; }
wait_for configured
kvmpanel-gadget stop
echo "PASS KVMPanel passthrough smoke"
