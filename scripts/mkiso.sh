#!/usr/bin/env bash
# Build a bootable CD/DVD image (El Torito, UEFI only).
#
# ISO9660 is read-only by definition, so the shell boots but cannot write: the
# volume is mounted with EFI_WRITE_PROTECTED and touch/mkdir/rm/cp fail with
# "read-only file system". Use the FAT or GPT image for anything writable.
#
# UEFI El Torito points at a FAT filesystem image (like a distro's efiboot.img),
# NOT at a bare .EFI binary - pointing it at the binary makes firmware skip it.
set -euo pipefail
cd "$(dirname "$0")/.."

OUT=${1:-build/plasma.iso}
TREE=build/iso-tree

[ -f build/BOOTX64.EFI ] || { echo "build/BOOTX64.EFI missing - run make" >&2; exit 1; }
command -v xorriso >/dev/null || { echo "xorriso is required" >&2; exit 1; }

rm -rf "$TREE"
mkdir -p "$TREE"
mformat -i "$TREE/efiboot.img" -C -T 16384 -h 32 -s 32 -v EFIBOOT ::
mmd -i "$TREE/efiboot.img" ::/EFI ::/EFI/BOOT
mcopy -i "$TREE/efiboot.img" build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
[ -f README.md ] && cp README.md "$TREE/README.MD"

rm -f "$OUT"
xorriso -as mkisofs -o "$OUT" -V PLASMAISO \
    -e efiboot.img -no-emul-boot \
    -isohybrid-gpt-basdat \
    "$TREE"

ls -l "$OUT"
mdir -i "$TREE/efiboot.img" ::/
echo "iso: $OUT"
echo "note: read-only medium - writes inside the shell say 'read-only file system'"
