#!/usr/bin/env bash
# Boot PlasmaOS interactively in QEMU + OVMF.
#   ./scripts/run-qemu.sh              -> windowed (gtk)
#   ./scripts/run-qemu.sh -nographic   -> extra args are passed to QEMU
set -euo pipefail
cd "$(dirname "$0")/.."

# make sure the build + boot tools exist; missing ones are installed
PLASMA_DEPS=$(dirname "$0")/deps.sh
if [ ! -f "$PLASMA_DEPS" ]; then PLASMA_DEPS=scripts/deps.sh; fi
# shellcheck source=scripts/deps.sh
. "$PLASMA_DEPS"
plasma_ensure make clang lld qemu ovmf mtools

if [ -f /usr/share/OVMF/OVMF_CODE_4M.fd ]; then
    CODE=/usr/share/OVMF/OVMF_CODE_4M.fd
    VARS_SRC=/usr/share/OVMF/OVMF_VARS_4M.fd
else
    CODE=/usr/share/edk2/x64/OVMF_CODE.4m.fd
    VARS_SRC=/usr/share/edk2/x64/OVMF_VARS.4m.fd
fi
VARS=build/OVMF_VARS.fd

if [ ! -f build/BOOTX64.EFI ]; then
    echo "build/BOOTX64.EFI missing - running make first" >&2
    make
fi

./scripts/mkesp.sh >/dev/null

mkdir -p build
cp -f "$VARS_SRC" "$VARS"

ACCEL=""
if [ -w /dev/kvm ]; then ACCEL="-accel kvm"; fi

DISPLAY_ARGS=(-display gtk)
if [ "$#" -gt 0 ]; then DISPLAY_ARGS=(); fi

exec qemu-system-x86_64 \
    -machine q35 $ACCEL -smp 4 \
    -m 512 \
    -drive if=pflash,format=raw,readonly=on,file="$CODE" \
    -drive if=pflash,format=raw,file="$VARS" \
    -drive format=raw,file="$PWD/build/plasma-esp.img" \
    -drive format=raw,file="$PWD/build/data.img",if=ide,index=1 \
    -device virtio-tablet-pci \
    -netdev user,id=n0 -device e1000,netdev=n0 \
    -vga std \
    "${DISPLAY_ARGS[@]}" "$@"
