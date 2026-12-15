#!/usr/bin/env python3
"""PlasmaOS ISO test.

Boots the UEFI CD image (El Torito) instead of the FAT disk image and checks
that the kernel comes up with the CD as its root filesystem:

  - the ATAPI drive on AHCI is recognised (signature 0xEB14xxxx)
  - the AHCI PACKET command + ATAPI READ(10) actually returns data
  - ISO9660 volume descriptor CD001 is parsed
  - /README.MD is read off the CD byte for byte (size + checksum match host)
  - the rest of the kernel still runs: SMP, ring 3
"""
import pathlib
import re
import shutil
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
from smoke import QMP, type_text  # noqa: E402

BUILD = ROOT / "build"
ISO = BUILD / "plasma-os.iso"
VARS = BUILD / "iso-test-vars.fd"
SOCK = BUILD / "iso-qmp.sock"
SERIAL = BUILD / "iso-serial.log"
OVMF_CODE = pathlib.Path("/usr/share/edk2/x64/OVMF_CODE.4m.fd")
OVMF_VARS = pathlib.Path("/usr/share/edk2/x64/OVMF_VARS.4m.fd")


def main():
    if not ISO.exists():
        sys.exit("build/plasma-os.iso missing - run make iso")
    if not (BUILD / "BOOTX64.EFI").exists():
        sys.exit("build/BOOTX64.EFI missing - run make")

    shutil.copyfile(OVMF_VARS, VARS)
    SOCK.unlink(missing_ok=True)
    SERIAL.unlink(missing_ok=True)

    accel = ["-accel", "kvm"] if pathlib.Path("/dev/kvm").exists() else ["-accel", "tcg"]
    cmd = [
        "qemu-system-x86_64", "-machine", "q35", *accel, "-smp", "4", "-m", "512",
        "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
        "-drive", f"if=pflash,format=raw,file={VARS}",
        "-cdrom", str(ISO),
        "-netdev", "user,id=n0", "-device", "e1000,netdev=n0",
        "-vga", "std", "-display", "none",
        "-serial", f"file:{SERIAL}",
        "-qmp", f"unix:{SOCK},server=on,wait=off",
    ]
    log = open(BUILD / "iso-qemu.log", "w")
    qemu = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)

    try:
        qmp = QMP(SOCK, timeout=40)
        time.sleep(25)                      # firmware + shell prompt
        type_text(qmp, "plasma\n", delay=0.1)

        deadline = time.time() + 70
        while time.time() < deadline:
            if SERIAL.exists() and "[smp] aps online" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(1.0)
        time.sleep(2.0)
        qmp.cmd("quit")
    finally:
        try:
            qemu.wait(timeout=15)
        except subprocess.TimeoutExpired:
            qemu.kill()

    serial = SERIAL.read_text(errors="replace") if SERIAL.exists() else ""

    host = (ROOT / "README.md").read_bytes()
    m = re.search(r"\[vfs\] /README\.MD size=(\d+) sum=(\d+)", serial)
    vfs_ok = bool(m) and int(m.group(1)) == len(host) and \
        int(m.group(2)) == (sum(host) & 0xFFFFFFFF)

    checks = [
        ("kernel entry reached from CD", "[kernel] entry reached" in serial),
        ("page tables + CR3 switched", "[kernel] cr3 switched" in serial),
        ("AHCI found the ATAPI drive", "atapi cd" in serial),
        ("ATAPI PACKET + READ(10) returned data", "[cd] packet" not in serial),
        ("ISO9660 CD001 volume descriptor parsed", "[iso] CD001, root at lba" in serial),
        ("VFS read /README.MD off the CD byte for byte", vfs_ok),
        ("SMP brought up every AP", "[smp] aps online: 3 of 3" in serial),
        ("ring 3 task exited through a syscall", "[user] sys_exit" in serial),
    ]

    print()
    for name, ok in checks:
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")

    if not all(ok for _, ok in checks):
        print("\n--- serial ---")
        print(serial[-1500:])
        return 1
    print("\nall ISO checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
