#!/bin/sh
# USB/IP passthrough smoke: fake server, kvmpanel-usbproxy, VHCI, gadget and
# dummy_hcd host inside one QEMU guest.
# bindir holds ARMv7 builds of kvmpanel-usbproxy and the usbip_fake_fido
# example; the gadget script is taken from this checkout so an older rootfs
# still gets PASSTHROUGH_DIR support.
set -eu
if [ "$#" -lt 3 ] || [ "$#" -gt 4 ]; then
	echo "usage: $0 zImage rootfs.cpio.gz bindir [serial.log]" >&2
	exit 2
fi
kernel=$1
rootfs=$2
bindir=$3
log=${4:-qemu-passthrough.log}
here=$(cd "$(dirname "$0")" && pwd)
gadget=$here/../buildroot/board/kvmpanel/rootfs-overlay/usr/sbin/kvmpanel-gadget
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/usr/sbin" "$tmp/usr/bin"
install -m 755 "$here/qemu-passthrough-init.sh" "$tmp/init-passthrough-smoke"
install -m 755 "$gadget" "$tmp/usr/sbin/kvmpanel-gadget"
install -m 755 "$bindir/kvmpanel-usbproxy" "$tmp/usr/sbin/kvmpanel-usbproxy"
install -m 755 "$bindir/usbip_fake_fido" "$tmp/usr/bin/usbip_fake_fido"
if [ -e "$bindir/usb_bulk_echo" ]; then
	install -m 755 "$bindir/usb_bulk_echo" "$tmp/usr/bin/usb_bulk_echo"
fi
# Later archive members replace earlier ones of the same name.
(cd "$tmp" && find init-passthrough-smoke usr | cpio --quiet -o -H newc --owner 0:0) > "$tmp/test.cpio"
cat "$rootfs" > "$tmp/initrd"
gzip -c "$tmp/test.cpio" >> "$tmp/initrd"
if ! timeout 180 qemu-system-arm -machine virt,highmem=off -cpu cortex-a7 -smp 2 -m 512M \
	-nodefaults -display none -monitor none -serial stdio -no-reboot \
	-kernel "$kernel" -initrd "$tmp/initrd" -append 'console=ttyAMA0 rdinit=/init-passthrough-smoke panic=1' \
	< /dev/null > "$log" 2>&1; then
	tail -40 "$log" >&2
	exit 1
fi
if ! grep -q '^PASS KVMPanel passthrough smoke' "$log"; then tail -60 "$log" >&2; exit 1; fi
grep '^PASS ' "$log"
