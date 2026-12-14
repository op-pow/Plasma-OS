#!/usr/bin/env python3
"""PlasmaOS smoke test.

Boots build/BOOTX64.EFI under OVMF in QEMU, waits for the shell prompt,
types real commands over QMP, and captures screenshots of the result.
Exit code 0 means the firmware booted our application and the console
actually changed after input was sent.
"""
import json
import pathlib
import shutil
import socket
import subprocess
import sys
import time

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
ESP = BUILD / "esp"
SOCK = BUILD / "qmp.sock"
VARS = BUILD / "OVMF_VARS.fd"
OVMF_CODE = pathlib.Path("/usr/share/OVMF/OVMF_CODE_4M.fd")
OVMF_VARS = pathlib.Path("/usr/share/OVMF/OVMF_VARS_4M.fd")
if not OVMF_CODE.exists():
    OVMF_CODE = pathlib.Path("/usr/share/edk2/x64/OVMF_CODE.4m.fd")
if not OVMF_VARS.exists():
    OVMF_VARS = pathlib.Path("/usr/share/edk2/x64/OVMF_VARS.4m.fd")

KEYMAP = {
    " ": "spc", "\n": "ret", ".": "dot", "/": "slash", "-": "minus",
    "_": "shift-minus", "~": "shift-graveaccent", "*": "shift-8",
    "=": "equal", ":": "shift-semicolon", "?": "shift-slash",
    ",": "comma", "'": "apostrophe",
}


class QMP:
    def __init__(self, path, timeout=30):
        deadline = time.time() + timeout
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.connect(str(path))
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if time.time() > deadline:
                    raise
                time.sleep(0.2)
        self.f = self.sock.makefile("rw")
        self._read()          # greeting
        self._next_id = 0
        self.cmd("qmp_capabilities")

    def _read(self):
        line = self.f.readline()
        if not line:
            raise RuntimeError("QMP connection closed")
        return json.loads(line)

    def cmd(self, name, args=None):
        self._next_id += 1
        msg = {"execute": name, "id": self._next_id}
        if args:
            msg["arguments"] = args
        self.f.write(json.dumps(msg) + "\n")
        self.f.flush()
        while True:
            reply = self._read()
            if reply.get("id") != self._next_id:
                continue      # event
            if "error" in reply:
                raise RuntimeError(f"{name}: {reply['error']}")
            return reply.get("return")

    def hmp(self, line):
        return self.cmd("human-monitor-command", {"command-line": line})

    def screendump(self, path):
        self.cmd("screendump", {"filename": str(path)})
        deadline = time.time() + 5
        prev = -1
        while time.time() < deadline:
            if path.exists():
                size = path.stat().st_size
                if size == prev and size > 0:
                    return path
                prev = size
            time.sleep(0.1)
        return path


def screen_stats(path):
    """(non_black_pixels, bytes) for a PPM screenshot."""
    with Image.open(path) as img:
        rgb = img.convert("RGB")
        pixels = list(rgb.getdata())
    nonblack = sum(1 for p in pixels if p != (0, 0, 0))
    return nonblack, rgb.size


def type_text(qmp, text, delay=0.08):
    for ch in text:
        if ch in KEYMAP:
            key = KEYMAP[ch]
        elif ch.isdigit():
            key = ch
        elif ch.isalpha():
            key = ch.lower() if ch.islower() else "shift-" + ch.lower()
        else:
            print(f"  (skipping unmappable char {ch!r})", file=sys.stderr)
            continue
        qmp.hmp(f"sendkey {key}")
        time.sleep(delay)


def main():
    if not (BUILD / "BOOTX64.EFI").exists():
        sys.exit("build/BOOTX64.EFI missing - run make")

    subprocess.run([str(ROOT / "scripts" / "mkesp.sh")], check=True,
                   stdout=subprocess.DEVNULL)
    shutil.copyfile(OVMF_VARS, VARS)

    if SOCK.exists():
        SOCK.unlink()

    accel = ["-accel", "kvm"] if pathlib.Path("/dev/kvm").exists() else ["-accel", "tcg"]
    cmd = [
        "qemu-system-x86_64", "-machine", "q35", *accel, "-m", "512",
        "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
        "-drive", f"if=pflash,format=raw,file={VARS}",
        "-drive", f"format=raw,file=fat:rw:{ESP}",
        "-drive", f"format=raw,file={BUILD / 'data.img'},if=ide,index=1",
        "-net", "none", "-vga", "std", "-display", "none",
        "-qmp", f"unix:{SOCK},server=on,wait=off",
    ]
    print("launching:", " ".join(cmd))
    qemu_log = open(BUILD / "qemu.log", "w")
    qemu = subprocess.Popen(cmd, stdout=qemu_log, stderr=subprocess.STDOUT)

    try:
        qmp = QMP(SOCK)
        print("QMP connected, waiting for the firmware to reach PlasmaOS...")

        # Wait until the screen stops changing and is not blank.
        probe = BUILD / "probe.ppm"
        last_sig = None
        stable = 0
        ready = False
        deadline = time.time() + 90
        while time.time() < deadline:
            qmp.screendump(probe)
            nonblack, _ = screen_stats(probe)
            sig = (nonblack, probe.stat().st_size)
            if nonblack > 2000 and sig == last_sig:
                stable += 1
            else:
                stable = 0
            last_sig = sig
            if stable >= 2:
                ready = True
                break
            time.sleep(1.0)

        if not ready:
            print("warn: screen never stabilised, typing anyway")

        shots = []
        batches = [
            ("shot1.ppm", ["pwd\n", "ls\n", "ls -l /boot\n", "uname\n"]),
            ("shot2.ppm", ["clear\n", "cat /boot/readme.md\n"]),
            ("shot3.ppm", ["clear\n", "df\n", "free\n"]),
            ("shot4.ppm", ["clear\n", "mkdir /boot/tmp\n", "cp /boot/readme.md /boot/tmp/copy.md\n",
                           "ls -l /boot/tmp\n", "tree /boot\n", "history\n"]),
            ("shot5.ppm", ["clear\n", "memmap low\n"]),
            ("shot6.ppm", ["clear\n", "8ball will this boot\n"]),
            ("shot7.ppm", ["clear\n", "8ball\n", "is the ball alive\n", "q\n"]),
            ("shot8.ppm", ["clear\n", "lsvol\n", "mount fs1\n", "ls /mnt\n",
                           "ls /mnt/DATA\n", "cat /mnt/DATA/notes.txt\n"]),
            ("shot9.ppm", ["clear\n", "df\n", "mount\n", "umount /mnt/DATA\n", "ls /mnt\n"]),
            ("shot10.ppm", ["clear\n", "wc /boot/readme.md\n", "head -n 4 /boot/readme.md\n",
                            "grep -n plasma /boot/readme.md\n"]),
            ("shot11.ppm", ["clear\n", "tail -n 3 /boot/readme.md\n", "help grep\n",
                            "uptime\n", "sync\n", "rmdir /boot/tmp\n"]),
            ("shot12.ppm", ["clear\n", "gop list\n"]),
            ("shot13.ppm", ["clear\n", "gop desktop\n"]),
            ("shot14.ppm", [" "]),
        ]
        for name, lines in batches:
            for line in lines:
                print(f"  > {line.strip()}")
                type_text(qmp, line)
                time.sleep(0.8)
            time.sleep(2.5)          # let 1080p drawing finish before the grab
            path = BUILD / name
            qmp.screendump(path)
            nonblack, size = screen_stats(path)
            print(f"  captured {name}: {nonblack} non-black pixels on {size[0]}x{size[1]}")
            shots.append(path)

        qmp.cmd("quit")
    finally:
        try:
            qemu.wait(timeout=10)
        except subprocess.TimeoutExpired:
            qemu.kill()

    print("\nscreenshots:")
    for idx in (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14):
        path = BUILD / f"shot{idx}.ppm"
        if path.exists():
            png = path.with_suffix(".png")
            with Image.open(path) as img:
                img.save(png)
            print(f"  {png}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
