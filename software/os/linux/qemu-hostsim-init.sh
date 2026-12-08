#!/bin/sh
# PID 1 for the Windows host simulation. kvmd runs in board mode and brings
# up the real USB0 gadget on dummy_udc; the device that dummy_hcd enumerates
# is handed to usbip-host and exported on TCP 3240, where the Windows
# usbip-win2 client attaches it as if a KVMPanel were plugged in.
set -eu
export PATH=/sbin:/bin:/usr/sbin:/usr/bin
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t tmpfs tmpfs /run
mount -t tmpfs tmpfs /tmp
mount -t configfs configfs /sys/kernel/config 2>/dev/null || :
mkdir -p /dev/pts && mount -t devpts devpts /dev/pts
ip link set lo up
ip link set eth0 up
udhcpc -n -q -t 5 -T 1 -i eth0 >/dev/null
export UDC=dummy_udc.0
# From here on keep PID 1 alive on errors, so the console stays usable.
set +e

# kvmd keeps its accounts and settings in /data; give it a RAM disk with
# USB settings that dummy_hcd and USB/IP can carry (no isochronous audio).
mkdir -p /data
mount -t tmpfs tmpfs /data
mkdir -p /data/kvmd /run/kvmd
printf '%s\n' "${HOSTSIM_CONFIG:-{\"usb\":{\"microphone\":false}}}" > /data/kvmd/config.json
kvmd --data-dir /data/kvmd --web-dir /usr/share/kvmd/web > /tmp/kvmd.log 2>&1 &
echo "hostsim: kvmd started (log /tmp/kvmd.log)"

if [ -x /usr/sbin/kvmpanel-dashboard ]; then
	KVMPANEL_PANEL_SOCK=/run/kvmd/panel.sock kvmpanel-dashboard --headless > /tmp/dashboard.log 2>&1 &
fi

find_busid() {
	for product in /sys/bus/usb/devices/*/product; do
		if [ "$(cat "$product")" = KVMPanel ]; then
			d=${product%/product}
			busid=${d##*/}
			return 0
		fi
	done
	return 1
}
for n in $(seq 60); do find_busid && break; sleep 1; done
find_busid || { echo "hostsim: gadget never enumerated"; tail -20 /tmp/kvmd.log; }

# With the busid in match_busid, usbip-host also takes the device again by
# itself after kvmd re-enumerates the gadget. match_busid keeps a trailing
# newline as part of the busid, so write it without one.
stub=/sys/bus/usb/drivers/usbip-host
printf 'add %s' "$busid" > "$stub/match_busid"
if [ -L "/sys/bus/usb/devices/$busid/driver" ]; then
	echo "$busid" > "/sys/bus/usb/devices/$busid/driver/unbind"
fi
[ -L "$stub/$busid" ] || echo "$busid" > "$stub/bind"
usbip_export --listen 0.0.0.0:3240 > /tmp/usbip_export.log 2>&1 &
echo "HOSTSIM READY busid=$busid"

# Serial console for debugging: the launcher feeds commands through a fifo.
exec setsid sh -c 'exec sh </dev/ttyAMA0 >/dev/ttyAMA0 2>&1'
