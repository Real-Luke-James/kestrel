#!/bin/sh
# Build a bootable GPT disk image with a FAT32 EFI System Partition. No root needed.
# usage: mkimage.sh BOOTX64.EFI KERNEL.ELF out.img
set -eu
LOADER=$1; KERNEL=$2; OUT=$3
DISK_MB=48
ESP_START_MB=1
ESP_MB=$((DISK_MB - 2))
ESP=$(mktemp)
trap 'rm -f "$ESP"' EXIT

dd if=/dev/zero of="$ESP" bs=1M count=$ESP_MB status=none
mkfs.fat -F 32 -s 1 -n KESTREL "$ESP" >/dev/null
mmd   -i "$ESP" ::/EFI ::/EFI/BOOT
mcopy -i "$ESP" "$LOADER" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$ESP" "$KERNEL" ::/KERNEL.ELF

dd if=/dev/zero of="$OUT" bs=1M count=$DISK_MB status=none
sgdisk -o -n 1:${ESP_START_MB}M:+${ESP_MB}M -t 1:EF00 -c 1:"EFI System" "$OUT" >/dev/null
dd if="$ESP" of="$OUT" bs=1M seek=$ESP_START_MB conv=notrunc status=none
echo "wrote $OUT ($DISK_MB MiB, ESP ${ESP_MB} MiB)"
