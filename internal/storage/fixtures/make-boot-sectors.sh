#!/bin/sh
# Makes the boot-sector fixtures the storage tests read: the first 512 bytes
# of volumes made by the tools xylem's image has (exfatprogs' mkfs.exfat as
# its storage script runs it, and BusyBox mkdosfs), and in boot-sectors.txt
# the UUID util-linux's blkid (udev's library) gives each. Those are the names
# a /dev/disk/by-uuid link would have, which the boot-sector reading must match.
#
# Linux only; the tools work on image files, so no loop devices. From the
# repo root, in a container with exfatprogs, mkdosfs and util-linux's blkid:
#   docker run --rm -v "$PWD":/w -w /w xylem-storage-test \
#       sh internal/storage/fixtures/make-boot-sectors.sh
set -eu

dir=$(dirname "$0")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# name, size in MiB, then the command that formats $img
volume() {
	name=$1
	size=$2
	shift 2
	img=$tmp/$name.img
	dd if=/dev/zero of="$img" bs=1M count="$size" 2> /dev/null
	"$@" > /dev/null
	dd if="$img" of="$dir/$name.bootsector" bs=512 count=1 2> /dev/null
	uuid=$(blkid -p -o value -s UUID "$img")
	type=$(blkid -p -o value -s TYPE "$img")
	printf '%s %s %s\n' "$name" "$type" "$uuid" >> "$tmp/list"
}

# xylem's games partition, as its storage script formats it: 32 KiB clusters,
# label LEAF; the serial set so the test knows it
volume exfat-leaf 64 sh -c 'mkfs.exfat -c 32K -L LEAF "$1" && tune.exfat -I 0x1a2b3c4d "$1"' - "$tmp/exfat-leaf.img"
# A second card: a serial whose high half is zero, for the padding
volume exfat-second 32 sh -c 'mkfs.exfat "$1" && tune.exfat -I 0x0000beef "$1"' - "$tmp/exfat-second.img"
# A games partition a computer reformatted FAT32. BusyBox mkdosfs makes only
# FAT32 and picks the serial itself, so it is written over afterwards (offset
# 67, little-endian) to keep the fixture the same from run to run.
volume fat32 64 sh -c 'mkdosfs -n LEAF "$1" &&
	printf "\336\300\000\237" | dd of="$1" bs=1 seek=67 conv=notrunc 2> /dev/null' - "$tmp/fat32.img"

{
	echo "# name, blkid TYPE, blkid UUID (made by make-boot-sectors.sh; don't edit)"
	cat "$tmp/list"
} > "$dir/boot-sectors.txt"
cat "$dir/boot-sectors.txt"
