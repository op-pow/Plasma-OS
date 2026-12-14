#!/usr/bin/env bash
# Build a VirtualBox-compatible VMDK containing the PlasmaOS EFI system.
set -euo pipefail
cd "$(dirname "$0")/.."

. scripts/deps.sh
plasma_ensure mtools qemu-img

if [ ! -f build/BOOTX64.EFI ]; then
    echo "build/BOOTX64.EFI missing - running make first" >&2
    make
fi

if ! command -v qemu-img >/dev/null 2>&1; then
    echo "qemu-img is required for VMDK conversion" >&2
    exit 1
fi

./scripts/mkesp.sh >/dev/null

RAW=build/plasma-esp.img
VMDK=build/plasma-os.vmdk
rm -f "$VMDK"
qemu-img convert -f raw -O vmdk -o subformat=monolithicSparse "$RAW" "$VMDK"

echo "VirtualBox disk: $VMDK"
echo "raw FAT disk:   $RAW"

if command -v VBoxManage >/dev/null 2>&1; then
    VM=PlasmaOS
    if VBoxManage showvminfo "$VM" >/dev/null 2>&1; then
        echo "VirtualBox VM '$VM' already exists"
    else
        VBoxManage createvm --name "$VM" --ostype Other_64 --basefolder "$PWD/build" --register >/dev/null
        VBoxManage modifyvm "$VM" --firmware EFI --memory 512 --vram 16 \
            --graphicscontroller VMSVGA --nic1 none --boot1 disk
        VBoxManage storagectl "$VM" --name SATA --add sata --controller IntelAhci >/dev/null
        VBoxManage storageattach "$VM" --storagectl SATA --port 0 --device 0 \
            --type hdd --medium "$PWD/$VMDK"
        echo "created VirtualBox VM '$VM'"
    fi
fi
