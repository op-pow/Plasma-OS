#!/usr/bin/env bash
# Build the ESP layout and a FAT32 image containing PlasmaOS.
#   build/esp/            -> directory tree, bootable as a QEMU vvfat drive
#   build/plasma-esp.img  -> raw FAT32 image for real hardware / USB sticks
set -euo pipefail
cd "$(dirname "$0")/.."

IMG=${1:-build/plasma-esp.img}

rm -rf build/esp
mkdir -p build/esp/EFI/BOOT
cp build/BOOTX64.EFI build/esp/EFI/BOOT/BOOTX64.EFI
if [ -f README.md ]; then cp README.md build/esp/README.MD; fi

rm -f "$IMG"
# 64 MiB FAT32: 131072 sectors * 512 bytes, 64 heads / 32 sectors per track
mformat -i "$IMG" -F -C -T 131072 -h 64 -s 32 -v PLASMA ::
mmd -i "$IMG" ::/EFI ::/EFI/BOOT
mcopy -i "$IMG" build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
if [ -f README.md ]; then mcopy -i "$IMG" README.md ::/README.MD; fi

echo "esp dir: build/esp"
echo "image:   $IMG ($(stat -c%s "$IMG") bytes)"
mdir -i "$IMG" ::/
