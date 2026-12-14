#!/usr/bin/env bash
# Build a real GPT disk image with a standards-compliant ESP.
#
# This is the format real laptops expect: a GUID partition table with one
# partition of type C12A7328-F81F-11D2-BA4B-00A0C93EC93B (set via 'set esp on').
# Firmware that ignores superfloppy volumes will still boot this.
set -euo pipefail
cd "$(dirname "$0")/.."

OUT=${1:-build/plasma-gpt.img}
ESP_MIB=${ESP_MIB:-64}
DISK_MIB=$((ESP_MIB + 64))
SECTORS=$((ESP_MIB * 2048))          # 512-byte sectors in the ESP

[ -f build/BOOTX64.EFI ] || { echo "build/BOOTX64.EFI missing - run make" >&2; exit 1; }
for t in parted mformat mmd mcopy dd; do
    command -v "$t" >/dev/null || { echo "$t is required" >&2; exit 1; }
done

PART=build/esp-part.img
rm -f "$PART" "$OUT"

# 1) the ESP filesystem on its own (FAT32 needs >= 65525 clusters, hence 64 MiB)
mformat -i "$PART" -F -C -T "$SECTORS" -h 64 -s 32 -v PLASMA ::
mmd -i "$PART" ::/EFI ::/EFI/BOOT
mcopy -i "$PART" build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
[ -f README.md ] && mcopy -i "$PART" README.md ::/README.MD

# 2) GPT skeleton, then carve the ESP at 1 MiB (the traditional alignment)
truncate -s "${DISK_MIB}M" "$OUT"
parted -s "$OUT" mklabel gpt
parted -s "$OUT" mkpart ESP fat32 1MiB $((ESP_MIB + 1))MiB
parted -s "$OUT" set 1 esp on

# 3) splice the filesystem into the partition
dd if="$PART" of="$OUT" bs=1M seek=1 conv=notrunc status=none
rm -f "$PART"

parted -s "$OUT" print

# prove the filesystem inside the partition survived the splice
dd if="$OUT" of=build/esp-check.img bs=1M skip=1 count="$ESP_MIB" status=none
mdir -i build/esp-check.img ::/
rm -f build/esp-check.img

echo "gpt image: $OUT ($(stat -c%s "$OUT") bytes)"
echo "flash:     sudo dd if=$OUT of=/dev/sdX bs=4M conv=fsync"
