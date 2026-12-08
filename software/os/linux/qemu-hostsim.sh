#!/bin/sh
# Boot the KVMPanel board software in ARM QEMU and export its USB0 gadget over
# USB/IP, so the Windows host app can talk to it through usbip-win2.
#
# usage: qemu-hostsim.sh zImage rootfs.cpio.gz bindir [workdir]
#   bindir:  kvmd, usbip_export (and optionally kvmpanel-usbproxy,
#            kvmpanel-dashboard) built for ARM; copied over the rootfs ones.
#   workdir: serial log (serial.log) and command fifo (console); default
#            ./hostsim. Send guest shell commands with
#            echo 'cat /tmp/kvmd.log' > workdir/console
# Ports on the WSL/Windows side: 3240 USB/IP, 18080 kvmd HTTP, 18443 HTTPS.
# The kernel needs the kvmpanel, qemu-virt, kvmpanel-gadget and qemu-gadget
# fragments (qemu-gadget enables dummy_hcd and USBIP_HOST).
set -eu
if [ "$#" -lt 3 ] || [ "$#" -gt 4 ]; then
	echo "usage: $0 zImage rootfs.cpio.gz bindir [workdir]" >&2
	exit 2
fi
kernel=$1
rootfs=$2
bindir=$3
work=${4:-hostsim}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$work"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"; kill $keep 2>/dev/null || :' EXIT
mkdir -p "$tmp/usr/sbin"
cp "$here/qemu-hostsim-init.sh" "$tmp/init-hostsim"
cp "$here/../buildroot/board/kvmpanel/rootfs-overlay/usr/sbin/kvmpanel-gadget" "$tmp/usr/sbin/"
for f in kvmd usbip_export kvmpanel-usbproxy kvmpanel-dashboard; do
	if [ -f "$bindir/$f" ]; then cp "$bindir/$f" "$tmp/usr/sbin/"; fi
done
chmod 755 "$tmp/init-hostsim" "$tmp"/usr/sbin/*
(cd "$tmp" && find init-hostsim usr | cpio --quiet -o -H newc --owner 0:0) > "$tmp/extra.cpio"
cat "$rootfs" > "$tmp/initrd"
gzip -c "$tmp/extra.cpio" >> "$tmp/initrd"
rm -f "$work/console"
mkfifo "$work/console"
# Hold the fifo open so QEMU never sees EOF on the serial input.
sleep 2147483647 > "$work/console" &
keep=$!
echo "serial log: $work/serial.log; commands: echo '...' > $work/console"
qemu-system-arm -machine virt,highmem=off -cpu cortex-a7 -smp 2 -m 512M \
	-nodefaults -display none -monitor none -serial stdio -no-reboot \
	-netdev "user,id=lan,hostfwd=tcp::3240-:3240,hostfwd=tcp::18080-:80,hostfwd=tcp::18443-:443" \
	-device virtio-net-device,netdev=lan \
	-kernel "$kernel" -initrd "$tmp/initrd" \
	-append 'console=ttyAMA0 rdinit=/init-hostsim panic=1' \
	< "$work/console" > "$work/serial.log" 2>&1
