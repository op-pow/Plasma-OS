#!/usr/bin/env bash
# Build a UEFI-bootable ISO containing PlasmaOS and its FAT EFI boot image.
set -euo pipefail
cd "$(dirname "$0")/.."

for tool in xorriso mformat mmd mcopy; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "$tool is required to build the ISO" >&2
        exit 1
    fi
done

if [ ! -f build/BOOTX64.EFI ]; then
    echo "build/BOOTX64.EFI missing - running make first" >&2
    make
fi

ISO_ROOT=build/iso-root
EFI_IMAGE=efiboot.img
mkdir -p "$ISO_ROOT/EFI/BOOT"
cp README.md "$ISO_ROOT/README.MD"
cp build/BOOTX64.EFI "$ISO_ROOT/EFI/BOOT/BOOTX64.EFI"
rm -f "$ISO_ROOT/$EFI_IMAGE"

# UEFI firmware accepts FAT12/16/32; a floppy-sized FAT12 El Torito image
# keeps the EFI boot image within El Torito's 16-bit load-sector limit.
mformat -i "$ISO_ROOT/$EFI_IMAGE" -C -f 1440 -v PLASMA ::
mmd -i "$ISO_ROOT/$EFI_IMAGE" ::/EFI ::/EFI/BOOT
mcopy -i "$ISO_ROOT/$EFI_IMAGE" build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$ISO_ROOT/$EFI_IMAGE" README.md ::/README.MD

xorriso -as mkisofs \
    -R -J -V PLASMA_OS \
    -o build/plasma-os.iso \
    -e "$EFI_IMAGE" -no-emul-boot \
    -isohybrid-gpt-basdat \
    "$ISO_ROOT"

echo "ISO: build/plasma-os.iso ($(stat -c%s build/plasma-os.iso) bytes)"
xorriso -indev build/plasma-os.iso -report_el_torito as_mkisofs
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
