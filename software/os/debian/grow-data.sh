#!/bin/sh
set -eu
part=$(findmnt -nro SOURCE /data)
name=${part##*/}
sys=/sys/class/block/$name
[ "$(cat "$sys/partition")" = 3 ]
disk=$(lsblk -ndo PKNAME "$part")
start=$(cat "$sys/start")
size=$(cat "$sys/size")
sectors=$(cat "/sys/class/block/$disk/size")
# The data partition is last. Leave the two fixed system slots and SPL untouched.
if [ "$((sectors - start - size))" -ge 2048 ]; then
    printf ',+\n' | sfdisk --no-reread --no-tell-kernel -N 3 "/dev/$disk"
    partx -u --nr 3 "/dev/$disk"
fi
# Retry the filesystem step on next boot after an interrupted expansion.
resize2fs "$part"
