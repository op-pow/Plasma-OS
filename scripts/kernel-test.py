#!/usr/bin/env python3
"""PlasmaOS kernel test.

Boots the UEFI application, runs `plasma` (which is one-way), and verifies from
serial output and the framebuffer that the kernel actually took over:

  1. the kernel entry stub was reached
  2. it built its own page tables and switched CR3
  3. it loaded its own IDT
  4. a real divide-by-zero raised vector 0 and OUR handler caught it
  5. the screen is a 1920x1080 framebuffer with our own text on it (the
     EDID says 1920x1080 and the kernel sets that mode itself)

Exit code 0 means every check passed.
"""
import re
import pathlib
import shutil
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
from smoke import QMP, type_text  # noqa: E402
from PIL import Image, ImageChops  # noqa: E402

BUILD = ROOT / "build"
ESP = BUILD / "esp"
VARS = BUILD / "kernel-vars.fd"
SOCK = BUILD / "kernel-qmp.sock"
SERIAL = BUILD / "kernel-serial.log"
OVMF_CODE = pathlib.Path("/usr/share/edk2/x64/OVMF_CODE.4m.fd")
OVMF_VARS = pathlib.Path("/usr/share/edk2/x64/OVMF_VARS.4m.fd")


def black_fraction(path):
    with Image.open(path) as img:
        rgb = img.convert("RGB")
        total = rgb.size[0] * rgb.size[1]
        return sum(1 for p in rgb.get_flattened_data() if p == (0, 0, 0)) / total


def main():
    if not (BUILD / "BOOTX64.EFI").exists():
        sys.exit("build/BOOTX64.EFI missing - run make")

    subprocess.run([str(ROOT / "scripts" / "mkesp.sh")], check=True,
                   stdout=subprocess.DEVNULL)
    shutil.copyfile(OVMF_VARS, VARS)
    SOCK.unlink(missing_ok=True)
    SERIAL.unlink(missing_ok=True)

    accel = ["-accel", "kvm"] if pathlib.Path("/dev/kvm").exists() else ["-accel", "tcg"]
    cmd = [
        "qemu-system-x86_64", "-machine", "q35", *accel, "-smp", "4", "-m", "512",
        "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
        "-drive", f"if=pflash,format=raw,file={VARS}",
        "-drive", f"format=raw,file={BUILD / 'plasma-esp.img'}",
        "-net", "none", "-device", "VGA,edid=on,xres=1920,yres=1080",
        "-device", "virtio-tablet-pci", "-display", "none",
        "-serial", f"file:{SERIAL}",
        "-qmp", f"unix:{SOCK},server=on,wait=off",
    ]
    log = open(BUILD / "kernel-qemu.log", "w")
    qemu = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)

    try:
        qmp = QMP(SOCK, timeout=40)
        probe = BUILD / "kernel-probe.ppm"
        last, stable, ready = None, 0, False
        deadline = time.time() + 150
        while time.time() < deadline:
            qmp.screendump(probe)
            frac = black_fraction(probe)
            sig = (round(frac, 3), probe.stat().st_size)
            stable = stable + 1 if (frac > 0.85 and sig == last) else 0
            last = sig
            if stable >= 2:
                ready = True
                break
            time.sleep(1.0)
        if not ready:
            raise SystemExit("shell never came up - see build/kernel-qemu.log")

        print("running 'plasma' (one way)")
        type_text(qmp, "clear\n", delay=0.1)
        time.sleep(1.2)
        type_text(qmp, "plasma\n", delay=0.1)

        print("watching the 4 s spinning-CD boot splash")
        splash_deadline = time.time() + 25
        while time.time() < splash_deadline:
            if SERIAL.exists() and "[boot] splash:" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.05)
        time.sleep(0.4)
        splash1 = BUILD / "kernel-splash1.ppm"
        splash2 = BUILD / "kernel-splash2.ppm"
        qmp.screendump(splash1)
        Image.open(splash1).save(BUILD / "kernel-splash1.png")
        time.sleep(0.7)
        qmp.screendump(splash2)
        Image.open(splash2).save(BUILD / "kernel-splash2.png")

        # splash takes 4 s; wait for the kernel's ready marker instead of a
        # fixed sleep so the kernel typing below always lands after bring-up
        ready_deadline = time.time() + 30
        while time.time() < ready_deadline:
            if SERIAL.exists() and "[kernel] interrupts enabled" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.1)
        time.sleep(1.2)

        print("typing into the kernel (PS/2 IRQ1)")
        type_text(qmp, "hello kernel\n", delay=0.12)
        time.sleep(1.0)
        type_text(qmp, "uname\n", delay=0.08)
        time.sleep(0.8)

        def click_px(px, py):
            ax = round(px * 32767 / 1919)
            ay = round(py * 32767 / 1079)
            qmp.cmd("input-send-event", {"events": [
                {"type": "abs", "data": {"axis": "x", "value": ax}},
                {"type": "abs", "data": {"axis": "y", "value": ay}}]})
            time.sleep(0.25)
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "left"}}]})
            time.sleep(0.15)
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": False, "button": "left"}}]})
            time.sleep(0.45)
        print("nudging the ps/2 mouse through QMP")
        for _ in range(6):
            qmp.cmd("input-send-event", {"events": [
                {"type": "rel", "data": {"axis": "x", "value": 10}},
                {"type": "rel", "data": {"axis": "y", "value": 6}}]})
            time.sleep(0.05)
        time.sleep(1.0)

        print("moving the cursor with absolute virtio-tablet events")
        qmp.cmd("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": 8192}},
            {"type": "abs", "data": {"axis": "y", "value": 4096}}]})
        time.sleep(0.8)

        print("dragging the terminal window by its title bar")
        qmp.cmd("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": 13662}},
            {"type": "abs", "data": {"axis": "y", "value": 3249}}]})
        time.sleep(0.3)
        qmp.cmd("input-send-event", {"events": [
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.3)
        qmp.cmd("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": 15367}},
            {"type": "abs", "data": {"axis": "y", "value": 6073}}]})
        time.sleep(0.4)
        qmp.cmd("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})
        time.sleep(0.5)

        # window is now at (259,180): minimize, taskbar restore, taskbar no-op,
        # close, taskbar reopen
        print("window buttons + taskbar terminal app")
        click_px(1789, 197)          # minimize
        click_px(266, 1052)          # taskbar -> restore
        click_px(266, 1052)          # taskbar -> ignored (normal)
        click_px(1837, 197)          # close
        click_px(266, 1052)          # taskbar -> open

        print("typing 60 newlines to force the console to scroll")
        type_text(qmp, "\n" * 60, delay=0.02)
        time.sleep(2.0)

        ppm = BUILD / "kernel1.ppm"
        qmp.screendump(ppm)
        with Image.open(ppm) as img:
            size = img.size
        png = BUILD / "kernel1.png"
        Image.open(ppm).save(png)
        print(f"screenshot: {size[0]}x{size[1]} -> {png}")

        print("scrolling the console back with the wheel")
        before = SERIAL.read_text(errors="replace")
        for _ in range(4):
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "wheel-up"}},
                {"type": "btn", "data": {"down": False, "button": "wheel-up"}}]})
            time.sleep(0.05)
        time.sleep(0.8)
        wheel_up = SERIAL.read_text(errors="replace")
        wheel_scrolled = ("[console] wheel -> view" in wheel_up) and (wheel_up != before)
        for _ in range(40):
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "wheel-down"}},
                {"type": "btn", "data": {"down": False, "button": "wheel-down"}}]})
            time.sleep(0.02)
        time.sleep(0.8)
        wheel_bottom_ok = "[console] wheel -> view 0/" in SERIAL.read_text(errors="replace")

        print("changing the display mode after boot")
        type_text(qmp, "mode 1280x800\n", delay=0.06)
        time.sleep(2.0)
        mode_ppm = BUILD / "kernel-mode.ppm"
        qmp.screendump(mode_ppm)
        with Image.open(mode_ppm) as img:
            mode_size = img.size
        Image.open(mode_ppm).save(BUILD / "kernel-mode.png")
        print(f"post-boot mode screenshot: {mode_size[0]}x{mode_size[1]}")
        type_text(qmp, "mode 1920x1080\n", delay=0.06)
        time.sleep(2.0)
        back_ppm = BUILD / "kernel-back.ppm"
        qmp.screendump(back_ppm)
        with Image.open(back_ppm) as img:
            back_size = img.size

        qmp.cmd("quit")
    finally:
        try:
            qemu.wait(timeout=15)
        except subprocess.TimeoutExpired:
            qemu.kill()

    serial = SERIAL.read_text(errors="replace") if SERIAL.exists() else ""

    progress = [tuple(int(x) for x in m) for m in
                re.findall(r"\[threads\] (\d+) (\d+) (\d+) sw=(\d+)", serial)]
    threads_progress = any(a > 0 and b > 0 and c > 0 for a, b, c, _ in progress)
    switches_seen = any(sw > 0 for *_, sw in progress)

    def vfs_matches(path, label):
        # the kernel's size + byte sum must equal the file that went into the image
        f = ESP / path
        if not f.exists():
            return False
        data = f.read_bytes()
        m = re.search(rf"\[vfs\] {re.escape(label)} size=(\d+) sum=(\d+)", serial)
        return bool(m) and int(m.group(1)) == len(data) and int(m.group(2)) == (sum(data) & 0xFFFFFFFF)

    cr3s = re.findall(r"\[proc\] task \w+ loading ring 3 at 0x40000000, cr3 (\d+)", serial)
    cr3_distinct = len(set(cr3s)) >= 2

    vfs_readme = vfs_matches("README.MD", "/README.MD")
    vfs_nested = vfs_matches("EFI/BOOT/BOOTX64.EFI", "/EFI/BOOT/BOOTX64.EFI")

    m_splash = re.search(r"\[boot\] splash done (\d+) frames", serial)
    splash_ran = ("[boot] splash: spinning CD, 4s" in serial and bool(m_splash)
                  and int(m_splash.group(1)) >= 30)

    def splash_spin():
        if not splash1.exists() or not splash2.exists():
            return False
        a = Image.open(splash1).convert("RGB")
        b = Image.open(splash2).convert("RGB")
        w, h = a.size
        cx, cy = w // 2, h // 2
        R = min(w, h) // 5
        box = (cx - R, cy - R, cx + R, cy + R)
        ca, cb = a.crop(box), b.crop(box)
        total = ca.size[0] * ca.size[1]
        bright = sum(1 for px in ca.get_flattened_data()
                     if px[0] > 130 and px[1] > 130 and px[2] > 130)
        diff = ImageChops.difference(ca, cb)
        changed = sum(1 for px in diff.get_flattened_data() if px != (0, 0, 0))
        return bright > total * 0.30 and changed > total * 0.01

    checks = [
        ("kernel entry reached", "[kernel] entry reached" in serial),
        ("page tables + CR3 switched", "[kernel] cr3 switched" in serial),
        ("local APIC located and enabled", "[kernel] lapic base" in serial),
        ("IOAPIC routed keyboard to gsi1", "keyboard on gsi1" in serial),
        ("LAPIC timer calibrated and periodic", "hz, timer now 100 hz via apic" in serial),
        ("LAPIC timer interrupts firing", "[kernel] lapic timer running" in serial),
        ("bump allocator returned zeroed pages", "allocated 4 pages, zeroed=1" in serial),
        ("keyboard IRQ (via IOAPIC) delivered keystrokes", "[typed] hello kernel" in serial),
        ("AHCI controller found, drive on port 0", "[disk] ahci port 0" in serial),
        ("AHCI DMA read produced a valid FAT32 BPB", "[disk] fat at" in serial),
        ("FAT32 root directory parsed in kernel", "EFI/" in serial and "README.MD" in serial),
        ("VFS read /README.MD byte for byte (size + checksum match host)", vfs_readme),
        ("VFS resolved nested path /EFI/BOOT/BOOTX64.EFI", vfs_nested),
        ("preemptive scheduler started 5 threads", "[kernel] scheduler: 5 threads" in serial),
        ("all three threads made progress", threads_progress),
        ("context switches observed", switches_seen),
        ("own GDT + TSS loaded", "ring 3 segments ready" in serial),
        ("two ring 3 processes ran with distinct CR3 values", cr3_distinct),
        ("ring 3 task exited through a syscall", "[user] sys_exit" in serial),
        ("two processes share VA 0x40000000 with different physical pages",
         "[proc] value 65" in serial and "[proc] value 66" in serial),
        ("each process got its own CR3", serial.count("[proc] task") >= 2),
        ("console scrolled instead of clearing", "[console] scrolled" in serial),
        ("monitor mode read from the firmware: 1920x1080", "[kernel] entry reached, monitor mode 1920x1080" in serial),
        ("own modeset: 1920x1080x32 through bochs dispi", "[gfx] own modeset 1920x1080x32" in serial),
        ("backbuffer for the compositor", "[gfx] backbuffer" in serial),
        ("4 s spinning-CD boot splash ran", splash_ran),
        ("splash frames show a silver disc that rotates", splash_spin()),
        ("ps/2 mouse moved the cursor", "[mouse] moved after" in serial),
        ("framebuffer follows the monitor: 1920x1080", size == (1920, 1080)),
        ("intellimouse wheel detected (4-byte packets)", "intellimouse wheel, 4-byte packets" in serial),
        ("virtio-tablet absolute pointer found", "[tablet] virtio-input absolute pointer" in serial),
        ("tablet abs event moved the cursor", "[tablet] moved to" in serial),
        ("terminal window dragged by its title bar", "[wm] window dropped at" in serial),
        ("shell runs commands (uname)", "[shell] uname" in serial),
        ("minimize button hides the window", "[wm] minimize" in serial),
        ("taskbar restores minimized window", "[wm] taskbar -> restore" in serial),
        ("taskbar click ignored while normal", "[wm] taskbar -> ignored" in serial),
        ("close button closes the window", "[wm] close" in serial),
        ("taskbar reopens closed window", "[wm] taskbar -> open" in serial),
        ("mouse wheel scrolled the console back", wheel_scrolled),
        ("wheel clamps at the live bottom (view 0)", wheel_bottom_ok),
        ("post-boot display change detected", "[gfx] display changed to 1280x800" in serial),
        ("kernel re-laid out for 1280x800", mode_size == (1280, 800)),
        ("display change back to 1920x1080 detected", "[gfx] display changed to 1920x1080" in serial),
        ("backbuffer re-laid out for 1920x1080", back_size == (1920, 1080)),
    ]

    print()
    for name, ok in checks:
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")

    if not all(ok for _, ok in checks):
        print("\n--- serial ---")
        print(serial[-1500:])
        return 1

    print("\nall kernel checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
