#!/bin/bash
set -euo pipefail

if (( $# != 6 )); then
    echo "Usage: $0 ROOTFS.tar U_BOOT.bin KERNEL_OUT BUILDROOT_TARGET WEB_DIST OUTPUT.img" >&2
    exit 2
fi
base=$1
uboot=$2
kernel=$3
apps=$4
amp=${BUILDROOT_AMP_TARGET:-$apps}
dashboard=${KVMPANEL_DASHBOARD_BINARY:-}
web=$5
output=$6
files=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
gadget_script="$files/../buildroot/board/kvmpanel/rootfs-overlay/usr/sbin/kvmpanel-gadget"

if [[ -e $output ]]; then
    echo "Output already exists: $output" >&2
    exit 1
fi
if (( EUID != 0 )); then
    echo "Run as root to preserve Debian filesystem ownership." >&2
    exit 1
fi

dtb=sun8i-t113i-kvmpanel-drivers.dtb
bootenv=$(dirname "$uboot")/u-boot-initial-env
for input in "$base" "$uboot" "$bootenv" "$kernel/arch/arm/boot/zImage" "$kernel/$dtb" \
    "$apps/usr/sbin/kvmd" "$apps/usr/sbin/kvmpanel-usbproxy" "$apps/usr/sbin/kvmpanel-stc-power" \
    "$gadget_script" "$apps/usr/sbin/mdnsd" \
    "$apps/usr/bin/gpioget" "$apps/usr/bin/gpioset" "$web/index.html"; do
    if [[ ! -s $input ]]; then
        echo "Missing build input: $input" >&2
        exit 1
    fi
done

# Keep the Allwinner SPL at sector 16, clear of MBR partitions.
sector_size=512
root_start=8192
root_sectors=$((1536 * 1024 * 1024 / sector_size))
second_start=$((root_start + root_sectors))
data_start=$((second_start + root_sectors))
image_sectors=$((3584 * 1024 * 1024 / sector_size))
data_sectors=$((image_sectors - data_start))
if [[ $(dd if="$uboot" bs=1 skip=4 count=8 status=none) != eGON.BT0 ]] ||
    (( $(stat -c %s "$uboot") > 0x200000 - 16 * sector_size )) ||
    ! grep -q '^bootcmd=.*kv_try.*kv_root' "$bootenv"; then
    echo "Expected a fitting Allwinner u-boot-sunxi-with-spl.bin." >&2
    exit 1
fi

scratch=$(mktemp -d "$(dirname -- "$output")/.kvmpanel-image.XXXXXX")
scratch=$(realpath "$scratch")
trap 'rm -rf -- "$scratch"' EXIT
root=$scratch/root
data=$scratch/data
image=$scratch/sd.img
mkdir -p "$root" "$data"
tar --numeric-owner -xf "$base" -C "$root"
for tool in usr/bin/vim.basic usr/bin/xxd usr/bin/ssh usr/sbin/dropbear usr/bin/fw_setenv usr/sbin/sfdisk; do
    if [[ ! -x $root/$tool ]]; then
        echo "Debian rootfs is missing $tool. Rebuild it with bootstrap.sh." >&2
        exit 1
    fi
done

disk_id=$(od -An -N4 -tx4 /dev/urandom | tr -d '[:space:]')
cat >"$root/etc/fstab" <<EOF
/dev/root / ext4 defaults,noatime 0 1
LABEL=kvmpanel-data /data ext4 defaults,noatime,nodev,nosuid 0 2
/data/sd /mnt/sd none bind,x-systemd.requires-mounts-for=/data 0 0
EOF
cat >"$root/etc/apt/sources.list" <<'EOF'
deb [signed-by=/usr/share/keyrings/debian-archive-keyring.gpg] https://deb.debian.org/debian trixie main
deb [signed-by=/usr/share/keyrings/debian-archive-keyring.gpg] https://deb.debian.org/debian trixie-updates main
deb [signed-by=/usr/share/keyrings/debian-archive-keyring.gpg] https://deb.debian.org/debian-security trixie-security main
EOF
printf 'kvmpanel\n' >"$root/etc/hostname"
printf '127.0.0.1 localhost\n127.0.1.1 kvmpanel\n::1 localhost ip6-localhost\n' >"$root/etc/hosts"
printf 'uninitialized\n' >"$root/etc/machine-id"
printf 'LANG=C.UTF-8\n' >"$root/etc/locale.conf"
ln -sfn /run/systemd/resolve/stub-resolv.conf "$root/etc/resolv.conf"

install -d "$root/data" "$root/mnt/sd" "$root/mnt/share" "$data/sd"
install -d -m 0700 "$data/kvmd" "$data/kvmd/ssh"
install -Dm0755 "$apps/usr/sbin/kvmd" "$root/usr/sbin/kvmd"
install -Dm0755 "$apps/usr/sbin/kvmpanel-usbproxy" "$root/usr/sbin/kvmpanel-usbproxy"
install -Dm0755 "$gadget_script" "$root/usr/sbin/kvmpanel-gadget"
install -Dm0755 "$files/usb-maintenance.sh" "$root/usr/sbin/kvmpanel-usb-maintenance"
install -Dm0755 "$apps/usr/sbin/kvmpanel-stc-power" "$root/usr/libexec/kvmpanel/stc-power"
install -Dm0755 "$apps/usr/sbin/mdnsd" "$root/usr/sbin/mdnsd"
install -Dm0755 "$apps/usr/bin/gpioget" "$root/usr/libexec/kvmpanel/gpioget"
install -Dm0755 "$apps/usr/bin/gpioset" "$root/usr/libexec/kvmpanel/gpioset"
if [[ -e $amp/usr/bin/kvmpanel-amp-ping ]]; then
    install -Dm0755 "$amp/usr/bin/kvmpanel-amp-ping" "$root/usr/bin/kvmpanel-amp-ping"
    for firmware in c906-echo.elf hifi4-echo.elf; do
        install -Dm0644 "$amp/lib/firmware/kvmpanel/$firmware" "$root/usr/lib/firmware/kvmpanel/$firmware"
    done
fi
install -d "$root/usr/share/kvmd/web"
cp -a --no-preserve=ownership "$web/." "$root/usr/share/kvmd/web/"

install -Dm0755 "$files/../buildroot/package/kvmd/S95kvmd" "$root/usr/libexec/kvmd/run-service"
install -Dm0755 "$files/kvmd-control.sh" "$root/etc/init.d/S95kvmd"
install -Dm0755 "$files/device-service.sh" "$root/usr/libexec/kvmd/dropbear"
install -Dm0755 "$files/device-service.sh" "$root/usr/libexec/kvmd/mdnsd"
install -Dm0755 "$files/stc-control.sh" "$root/usr/sbin/kvmpanel-stc-power"
install -Dm0755 "$files/stc-shutdown.sh" "$root/usr/lib/systemd/system-shutdown/kvmpanel-stc"
if [[ -d $root/etc/dropbear ]]; then
    cp -a "$root/etc/dropbear/." "$data/kvmd/ssh/"
    rm -rf -- "$root/etc/dropbear"
fi
ln -s /data/kvmd/ssh "$root/etc/dropbear"

cat >"$root/etc/default/kvmd" <<'EOF'
KVMD_GPIO_CHIP=2000000.pinctrl
KVMD_GPIO_POWER=131
KVMD_GPIO_RESET=141
KVMD_GPIO_POWER_LED=140
EOF
install -Dm0644 "$files/firstboot.conf" "$root/etc/systemd/system/systemd-firstboot.service.d/kvmpanel.conf"
install -Dm0755 "$apps/usr/sbin/kvmpanel-system-update" "$root/usr/sbin/kvmpanel-system-update"
cat /proc/sys/kernel/random/uuid > "$root/etc/kvmpanel-system-id"
app_version=$(sed -n 's/^version = "\([^"]*\)"/\1/p' "$files/../../app/ipkvm/Cargo.toml" | head -1)
printf '%s\n' "${KVMPANEL_SYSTEM_VERSION:-$app_version}" > "$root/etc/kvmpanel-system-version"
stc_src="$files/../../firmware/stc8"
make -s -C "$stc_src" OUT="$scratch/stc8" "$scratch/stc8/kvmpanel-stc8.version"
install -Dm0644 "$scratch/stc8/kvmpanel-stc8.version" "$root/usr/share/kvmpanel/stc8.version"
case ${KVMPANEL_INCLUDE_STC:-0} in
    0) ;;
    1)
        make -s -C "$stc_src" OUT="$scratch/stc8" all
        install -m0644 "$scratch/stc8/kvmpanel-stc8.bin" "$root/usr/share/kvmpanel/stc8.bin"
        ;;
    *) echo "KVMPANEL_INCLUDE_STC must be 0 or 1" >&2; exit 2 ;;
esac
install -Dm0755 "$files/grow-data.sh" "$root/usr/libexec/kvmpanel/grow-data"
install -Dm0644 "$bootenv" "$root/etc/u-boot-initial-env"
echo kv_active=1 >> "$root/etc/u-boot-initial-env"
install -Dm0644 "$files/eth0.network" "$root/etc/systemd/network/20-eth0.network"
install -m 0644 "$files/"*.service "$root/etc/systemd/system/"
systemctl --root="$root" enable kvmd.service systemd-networkd.service systemd-resolved.service
systemctl --root="$root" enable kvmpanel-grow-data.service kvmpanel-confirm-system.service
systemctl --root="$root" enable kvmpanel-stc-heartbeat.service
install -d "$root/etc/systemd/system/kvmd.service.d"
printf '[Unit]\nRequires=kvmpanel-app-slot.service\nAfter=kvmpanel-app-slot.service\n' > "$root/etc/systemd/system/kvmd.service.d/app-slot.conf"
if [[ -n $dashboard ]]; then
    install -Dm0755 "$dashboard" "$root/usr/bin/kvmpanel-dashboard"
    install -Dm0755 "$files/dashboard-launch.sh" "$root/usr/libexec/kvmpanel/dashboard"
    systemctl --root="$root" enable kvmpanel-dashboard.service
fi

# The first cold-boot profile stays at 3.3 V. Preserve the tested DT build
# with the UHS modes as a second menu entry for bring-up.
install -Dm0644 "$kernel/arch/arm/boot/zImage" "$root/boot/zImage"
install -Dm0644 "$kernel/$dtb" "$root/boot/$dtb"
hs=${dtb%.dtb}-sd-hs.dtb
cp "$root/boot/$dtb" "$root/boot/$hs"
mmc=/soc/mmc@4020000
for mode in sdr12 sdr25 sdr50 sdr104 ddr50; do
    if fdtget -p "$root/boot/$hs" "$mmc" | grep -xq "sd-uhs-$mode"; then
        fdtput -d "$root/boot/$hs" "$mmc" "sd-uhs-$mode"
    fi
done
fdtput "$root/boot/$hs" "$mmc" no-1-8-v
fdtput -t u "$root/boot/$hs" "$mmc" max-frequency 50000000
mkdir -p "$root/boot/extlinux"
cat >"$root/boot/extlinux/extlinux.conf" <<EOF
DEFAULT debian
TIMEOUT 30
MENU TITLE KVMPanel SD boot

LABEL debian
  MENU LABEL Debian 13 (SD High Speed, 3.3V)
  LINUX /boot/zImage
  FDT /boot/$hs
  APPEND root=PARTUUID=\${kv_root} rootwait=20 ro panic=8 console=ttyS0,1500000n8 earlycon=uart8250,mmio32,0x02500000 net.ifnames=0 \${kv_trial_args}

LABEL debian-uhs
  MENU LABEL Debian 13 (UHS, for board testing)
  LINUX /boot/zImage
  FDT /boot/$dtb
  APPEND root=PARTUUID=\${kv_root} rootwait=20 ro panic=8 console=ttyS0,1500000n8 earlycon=uart8250,mmio32,0x02500000 net.ifnames=0 \${kv_trial_args}
EOF

# Use separate regular files for formatting. The host needs no loop devices.
truncate -s "$((image_sectors * sector_size))" "$image"
sfdisk "$image" <<EOF
label: dos
label-id: 0x$disk_id
unit: sectors
start=$root_start, size=$root_sectors, type=83, bootable
start=$second_start, size=$root_sectors, type=83
start=$data_start, size=$data_sectors, type=83
EOF
for name in root data; do
    start=$root_start
    sectors=$root_sectors
    if [[ $name == data ]]; then
        start=$data_start
        sectors=$data_sectors
    fi
    part="$scratch/$name.ext4"
    truncate -s "$((sectors * sector_size))" "$part"
    mkfs.ext4 -q -F -L "kvmpanel-$name" -O ^64bit,^metadata_csum_seed,^orphan_file \
        -d "$scratch/$name" "$part"
    e2fsck -fn "$part"
    dd if="$part" of="$image" bs=1M seek="$((start / 2048))" conv=sparse,notrunc status=none
done
dd if="$scratch/root.ext4" of="$image" bs=1M seek="$((second_start / 2048))" conv=sparse,notrunc status=none
mkenvimage -r -s 65536 -o "$scratch/boot.env" "$root/etc/u-boot-initial-env"
dd if="$scratch/boot.env" of="$image" bs=1K seek=2048 conv=notrunc status=none
dd if="$uboot" of="$image" bs="$sector_size" seek=16 conv=notrunc status=none
sfdisk --verify "$image"
if [[ -n ${KVMPANEL_SYSTEM_BUNDLE:-} ]]; then
    python3 "$files/pack-system.py" "$scratch/root.ext4" "$KVMPANEL_SYSTEM_BUNDLE"
fi
chmod 0644 "$image"
ln -- "$image" "$output"
