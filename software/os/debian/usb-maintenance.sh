#!/bin/sh
set -eu
umask 077

run=/run/kvmpanel-usb-maintenance
role_lock=/run/kvmpanel-usb-role.lock
restored=/run/kvmpanel-usb-restored
service=kvmpanel-usb-maintenance.service
root=/sys/kernel/config/usb_gadget
normal=$root/kvmpanel
gadget=$root/kvmpanel-update
config=$gadget/configs/c.1
function=$gadget/functions/ffs.update
ffs=$run/ffs
app_trial=/data/kvmd/apps/pending.json
gadget_script=/usr/sbin/kvmpanel-gadget

fail() { echo "kvmpanel-usb-maintenance: $*" >&2; exit 1; }

# Include the process start time so an unrelated process reusing its PID
# cannot keep an abandoned Ethernet maintenance session alive.
process_start() {
	stat=$(cat "/proc/$1/stat" 2>/dev/null) || return 1
	set -- ${stat##*) }
	[ "$#" -ge 20 ] && [ "$1" != Z ] || return 1
	printf '%s\n' "${20}"
}

start() {
	mode=$1
	exec 8>/run/kvmpanel-usb-maintenance.request.lock
	flock -x 8
	case "$(systemctl show "$service" -p ActiveState --value)" in
		inactive|failed) ;;
		*) fail "USB0 maintenance is already active" ;;
	esac
	if [ -e "$run/active" ]; then
		cleanup
	fi
	mkdir -p "$run"
	if [ "$mode" = bulk ]; then
		IFS= read -r ticket || fail "missing update ticket"
		case "$ticket" in *[!0-9a-f]*) fail "invalid update ticket" ;; esac
		[ "${#ticket}" = 32 ] || fail "invalid update ticket"
		printf '%s\n' "$ticket" > "$run/token"
	else
		stamp=$(process_start "$PPID") || fail "missing Ethernet installer process"
		printf '%s %s\n' "$PPID" "$stamp" > "$run/owner"
	fi
	printf '%s\n' "$mode" > "$run/mode"
	if ! systemctl start "$service"; then
		rm -f "$run/token"
		fail "cannot start USB0 maintenance; see the service journal"
	fi
}

stop() {
	exec 8>/run/kvmpanel-usb-maintenance.request.lock
	flock -x 8
	[ -f "$run/mode" ] || return 0
	[ "$(cat "$run/mode")" = "$1" ] || return 0
	if [ "$1" = offline ]; then
		if [ -e "$app_trial" ]; then
			: > "$run/finish"
			return 0
		fi
	fi
	systemctl stop "$service"
}

snapshot_normal() {
	media=$normal/functions/mass_storage.media
	cdrom= disk= share= disk_ro=1 share_ro=1
	if [ -d "$media" ]; then
		cdrom=$(cat "$media/lun.0/file")
		disk=$(cat "$media/lun.1/file")
		share=$(cat "$media/lun.2/file")
		disk_ro=$(cat "$media/lun.1/ro")
		share_ro=$(cat "$media/lun.2/ro")
		if { [ -n "$disk" ] && [ "$disk_ro" = 0 ]; } ||
			{ [ -n "$share" ] && [ "$share_ro" = 0 ]; }; then
			fail "eject writable USB virtual media before updating"
		fi
	fi
	[ -s /run/kvmpanel-gadget.profile ] || fail "cannot recover the active USB settings"
	cp /run/kvmpanel-gadget.profile "$run/profile"
	printf '%s\n' "$cdrom" > "$run/lun.0"
	printf '%s\n' "$disk" > "$run/lun.1"
	printf '%s\n' "$share" > "$run/lun.2"
	printf '%s\n' "$disk_ro" > "$run/disk-ro"
	printf '%s\n' "$share_ro" > "$run/share-ro"
}

last_media() {
	path=$(cat "$run/$1")
	if [ -n "$path" ] && { [ ! -f "$path" ] || [ ! -r "$path" ]; }; then
		echo "kvmpanel-usb-maintenance: previous media is unavailable: $path" >&2
		path=
	fi
	printf '%s' "$path"
}

restore_normal() {
	[ -f "$run/profile" ] || return 0
	if [ -e "$normal/UDC" ] && [ -n "$(cat "$normal/UDC")" ]; then
		return 0
	fi
	KVMPANEL_USB_SUPERVISOR=1 "$gadget_script" stop
	{
		cat "$run/profile"
		printf '%s\0' "CDROM_IMAGE=$(last_media lun.0)" "DISK_IMAGE=$(last_media lun.1)" \
			"SHARE_IMAGE=$(last_media lun.2)" "DISK_RO=$(cat "$run/disk-ro")" \
			"SHARE_RO=$(cat "$run/share-ro")" "$gadget_script" start
	} | xargs -0 -x env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin KVMPANEL_USB_SUPERVISOR=1
}

until_bulk_ready() {
	count=0
	while [ ! -f "$run/ready" ]; do
		kill -0 "$1" 2>/dev/null || fail "bulk receiver stopped before enumeration"
		count=$((count + 1))
		[ "$count" -lt 100 ] || fail "bulk receiver did not prepare descriptors"
		sleep 0.1
	done
	[ -e "$ffs/ep1" ] && [ -e "$ffs/ep2" ] || fail "bulk endpoints are missing"
}

run_bulk() {
	mkdir "$gadget"
	echo 0x1d6b > "$gadget/idVendor"
	echo 0x0105 > "$gadget/idProduct"
	echo 0x0100 > "$gadget/bcdDevice"
	echo 0x0200 > "$gadget/bcdUSB"
	echo high-speed > "$gadget/max_speed"
	mkdir "$gadget/strings/0x409" "$config" "$config/strings/0x409" "$function"
	echo KVMPanel > "$gadget/strings/0x409/manufacturer"
	echo 'KVMPanel USB Update' > "$gadget/strings/0x409/product"
	echo kvmpanel-update > "$gadget/strings/0x409/serialnumber"
	echo 'USB Maintenance' > "$config/strings/0x409/configuration"
	echo 1 > "$gadget/os_desc/use"
	echo 0xcd > "$gadget/os_desc/b_vendor_code"
	echo MSFT100 > "$gadget/os_desc/qw_sign"
	ln -s "$config" "$gadget/os_desc/"
	ln -s "$function" "$config/"
	mkdir "$ffs"
	mount -t functionfs -o nodev,nosuid,noexec update "$ffs"
	KVMPANEL_USB_FFS="$ffs" /usr/sbin/kvmd --usb-maintenance 7>&- &
	receiver=$!
	until_bulk_ready "$receiver"
	printf '%s\n' "$controller" > "$gadget/UDC"
	systemd-notify --ready
	wait "$receiver"
}

run_offline() {
	IFS=' ' read -r owner stamp < "$run/owner"
	systemd-notify --ready
	orphaned=
	while :; do
		if [ ! -e "$run/finish" ] &&
			[ "$(process_start "$owner" || :)" = "$stamp" ]; then
			orphaned=
		elif [ ! -e "$app_trial" ]; then
			return 0
		else
			IFS=. read -r now _ < /proc/uptime
			orphaned=${orphaned:-$now}
			[ "$((now - orphaned))" -lt 120 ] || fail "application trial did not finish"
		fi
		sleep 1
	done
}

run_mode() {
	exec 7>"$role_lock"
	flock -x -n 7 || fail "USB0 is in use"
	mode=$(cat "$run/mode")
	controller=
	if [ -e "$normal/UDC" ]; then
		controller=$(cat "$normal/UDC")
	fi
	if [ -n "$controller" ]; then
		snapshot_normal
	elif [ "$mode" = bulk ]; then
		fail "normal USB0 is not active"
	fi
	: > "$run/active"
	KVMPANEL_USB_SUPERVISOR=1 "$gadget_script" stop
	case "$mode" in
		bulk) run_bulk ;;
		offline) run_offline ;;
		*) fail "invalid USB0 maintenance mode" ;;
	esac
}

remove_bulk() {
	[ -d "$gadget" ] || return 0
	if [ -n "$(cat "$gadget/UDC")" ]; then
		printf '\n' > "$gadget/UDC"
	fi
	[ ! -L "$gadget/os_desc/c.1" ] || rm "$gadget/os_desc/c.1"
	[ ! -L "$config/ffs.update" ] || rm "$config/ffs.update"
	if mountpoint -q "$ffs"; then
		umount "$ffs"
	fi
	for dir in "$ffs" "$function" "$config/strings/0x409" "$config" "$gadget/strings/0x409" "$gadget"; do
		[ ! -d "$dir" ] || rmdir "$dir"
	done
}

cleanup() {
	had_role=0
	if [ -e "$run/active" ]; then
		exec 7>"$role_lock"
		flock -x 7
		remove_bulk
		restore_normal
		rm -f "$run/active"
		had_role=1
	fi
	rm -f "$run/token" "$run/ready" "$run/finish" "$run/mode" "$run/owner" \
		"$run/profile" "$run/lun.0" "$run/lun.1" "$run/lun.2" "$run/disk-ro" "$run/share-ro"
	if [ "$had_role" = 1 ]; then
		flock -u 7
		: > "$restored"
		# Older app bundles reopen HID and audio only at startup. A current
		# daemon consumes this marker after reopening the restored devices.
		for delay in 1 2 3 4; do
			[ -e "$restored" ] || return 0
			systemctl is-active --quiet kvmd.service || return 0
			sleep 1
		done
		[ ! -e "$restored" ] || systemctl --no-block try-restart kvmd.service
	fi
}

case "$*" in
	start) start bulk ;;
	stop) stop bulk ;;
	'offline start') start offline ;;
	'offline stop') stop offline ;;
	run) run_mode ;;
	cleanup) cleanup ;;
	*) fail "usage: kvmpanel-usb-maintenance start|stop|offline start|offline stop" ;;
esac
