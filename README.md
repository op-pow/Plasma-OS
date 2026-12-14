# Plasma-OS

a uefi os that is super lightweight and plasma like.
has: magic 8 ball app, and more defaults.
no bloating.

### also made in C

#### NOTE! some is made with ai

---

Right now this repo contains the shell that everything else will hang off: a
small Linux-flavored shell that runs as a **native x86_64 UEFI application**.
No EDK2, no gnu-efi, no libc — the EFI protocol structs, the string/format
routines, the tokenizer, the path resolver and the shell itself are all written
from scratch in freestanding C.

```
PlasmaOS 0.1 - UEFI shell
x86_64 PE32+ EFI application, built from scratch
  /       virtual root
  /boot   QEMU_VVFAT (firmware volume)
  /mnt    attach other volumes with 'mount fsN'

plasma\# ls
boot/  mnt/
plasma\# lsvol
volume  label           size      mounted at
fs0     QEMU VVFAT      503 MB    /boot
fs1     DATA             62 MB    -
plasma\# mount fs1
fs1 mounted on /mnt/DATA
plasma\# cat /mnt/DATA/notes.txt
hello from the data disk
plasma\#
```

## Build

Needs `clang`, `lld-link`, `make`. Nothing else.

```sh
make          # -> build/BOOTX64.EFI   (PE32+ EFI application, machine 0x8664)
make test     # host unit tests for the pure logic (runs on Linux, no firmware)
make esp      # -> build/esp/ + build/plasma-esp.img (64 MiB FAT32, superfloppy)
make gpt      # -> build/plasma-gpt.img (GPT disk with a real ESP, 128 MiB)
make iso      # -> build/plasma.iso (CD/DVD, read-only by design)
make smoke    # boot it in QEMU/OVMF, type commands, save screenshots
```

The image is a PE32+ EFI application linked with
`/subsystem:efi_application /entry:efi_main`, so firmware loads it directly.

## Run

```sh
./scripts/run-qemu.sh          # windowed QEMU + OVMF, interactive
./scripts/smoke.sh             # headless, scripted, writes build/shot*.png
```

Real hardware: `make gpt` then
`sudo dd if=build/plasma-gpt.img of=/dev/sdX bs=4M conv=fsync` (a partitioned
disk is what most firmware wants), or `make esp` for the plain FAT32 image, or
just copy `build/esp/EFI` onto an existing FAT32 EFI system partition. You can
also drop `BOOTX64.EFI` into `EFI/BOOT/` and pick it from the firmware boot menu.

## Commands

| table | commands |
|---|---|
| files | `ls [-l] [-a] [path]` `cd [path]` `cd -` `pwd` `cat file...` `head [-n N] file` `tail [-n N] file` `wc file...` `grep [-n] pattern file...` `hexdump file` |
| write | `mkdir dir` `rmdir dir` `rm path` `cp src dst` `mv src dst` `touch file` |
| volumes | `df` `mount [fsN] [path]` `umount <path>` `lsvol` |
| games | `8ball [question]` |
| graphics | `gop [list\|WxH\|desktop\|text]` |
| kernel | `boot` (one-way: leaves UEFI and runs our kernel) |
| system | `help [command]` `echo` `uname` `whoami` `date` `uptime` `free` `memmap [low]` `sync` `history` `clear` `reboot` `exit` |

Paths are Unix style: `/` is the root, `\` is accepted as a separator, `~` also
means `/`, `.`/`..` resolve textually, and arguments may be double-quoted. The
line editor supports backspace and up/down history.

Adding a command: write `int cmd_foo(UINTN argc, CHAR16 **argv)` in
`src/cmds/`, declare it in `include/plasma.h`, add one row to `plasma_cmds[]`
in `src/shell.c`. The dispatcher and `help` pick it up automatically.

Deliberately **not** implemented: pipes, redirection, globbing, job control,
scripts. This is a shell, not a POSIX userland.

## Media and formats

`make` produces the application; pick the medium you need.

| target | artifact | filesystem | writable | use it for |
|---|---|---|---|---|
| `make esp` | `build/plasma-esp.img` (64 MiB) | FAT32, superfloppy (no partition table) | yes | QEMU, USB sticks, quick tests |
| `make gpt` | `build/plasma-gpt.img` (128 MiB) | GPT, one ESP (`fat32`, type `esp`) | yes | real hardware — the format firmware expects |
| `make iso` | `build/plasma.iso` | ISO9660 + El Torito | **no** | CD/DVD boot, read-only rescue shell |

Why the default is not an ISO: ISO9660 is read-only by definition, so half the
shell (`touch`, `mkdir`, `cp`, `rm`) would be dead on arrival. Also, UEFI El
Torito points at a **FAT filesystem image**, not at a `.EFI` binary — so an ISO
still contains a FAT image; the ISO only adds a read-only wrapper around it.
Verified on OVMF: an ISO boot shows the embedded 8 MB `efiboot.img` as `/boot`,
does not expose the ISO9660 root at all (firmware has no ISO9660 driver), and
every write fails with `read-only file system`.

The "floppy" `.img` is a misnomer: it is a 64 MiB FAT32 filesystem that starts at
LBA 0, which is the historic *superfloppy* layout, not a 1.44 MB floppy. It boots
in QEMU and on most firmware, but a few vendors only accept a partitioned disk —
that is exactly what `make gpt` is for:

```
$ make gpt
Number  Start   End     Size    File system  Name  Flags
 1      1049kB  68.2MB  67.1MB  fat32        ESP   boot, esp
```

Verified: boots from a USB-attached disk, `touch /boot/GPTPERSIST.TXT` persists
into the ESP inside the image and is still there across a reboot.

## File system

There is a real mount table, not a single hardcoded volume:

```
/           virtual root        (holds mount points, read-only)
/boot       firmware volume     (the volume the shell was loaded from, auto)
/mnt        mount directory     (all other volumes go here)
/mnt/DATA   attached volume     (`mount fs1`)
```

- `lsvol` lists every volume the firmware exposes, with its label, size and
  where it is mounted.
- `mount fsN` attaches volume N at `/mnt/<label>` (sanitized: `QEMU VVFAT` ->
  `QEMU_VVFAT`). `mount fsN /mnt/name` picks the mount point yourself.
- `umount <mountpoint>` detaches it again and closes the volume handle.
  `/` is the system root and cannot be unmounted; `/boot` holds the running
  shell, so it is refused too.
- `df` reports free/total for every mounted volume; `mount` with no arguments
  prints the table.

Path resolution is longest-prefix on whole segments, so `/bootleg` never
resolves to `/boot`, and `..` clamps at `/`. Writes to a virtual directory fail
with "read-only virtual directory" rather than a firmware status code.

## Graphics

`gop` talks to the Graphics Output Protocol directly: no Wayland, no X11, no
compositor protocol, no GPU driver. Firmware hands over a linear 32-bit
framebuffer and we write pixels into it with plain integer arithmetic.

```
plasma\# gop list
mode  resolution   format    scanline
0   * 1280x800     BGRA8888  1280 px
...
22    1920x1080    BGRA8888  1920 px
      ^ 1080p available
29    2560x1600    BGRA8888  2560 px

plasma\# gop desktop      # draw the whole desktop at 1920x1080
plasma\# gop 2560x1600    # or just switch mode
plasma\# gop text         # back to the firmware text console
```

Verified under OVMF: 30 modes are offered, 1920x1080 is one of them, and a QMP
screendump of the framebuffer comes back as a genuine 1920x1080 image.

What exists now: mode enumeration and switching, pixel / rect / frame / rounded
rect, vertical gradient, additive radial glow (fake bloom), and text stamped
through the firmware console font.

What a real desktop environment still needs, in order:

- **our own bitmap font** — the console font is one fixed cell size for the whole
  screen, which is why text looks tiny at 1080p and cannot be scaled per window
- **a back buffer plus damage rectangles** — 1920x1080x4 is 8.3 MB per frame, so
  full-screen redraws do not fit an interactive budget
- **an event loop** — Simple Text Input for the keyboard, Simple Pointer for the
  mouse where firmware exposes it, and a 60 Hz timer from BootServices->SetTimer
- **window list, focus, hit testing, menu bar, dock**, then apps (the shell,
  8ball, a file manager on top of the mount table)

Honest constraints: there is no GPU acceleration (every pixel is a CPU store, and
the framebuffer is typically write-combining, so expect a few hundred MB/s), no
vsync (tearing is possible until double buffering lands), and the framebuffer
lives in firmware-owned memory you must not remap carelessly.

## Kernel

`boot` is the one-way door. The application stops being an application and
becomes a bootloader: it reserves pages, copies a position-independent kernel
there, fills a `BOOT_INFO` (framebuffer, memory map, RSDP, stack), calls
`ExitBootServices`, and jumps. After that call no firmware service exists — the
firmware's console, FAT driver and USB stack are gone.

```
plasma\# boot

taking the machine over:
  kernel      8176 bytes (290816 with .bss)
  loaded at   0x1dc82000
  stack       64 KiB at 0x1e4d2000
  framebuffer 1920x1080 at 0x80000000
  rsdp        0x1fe6b014
```

What the kernel does on its own:

```
PLASMA KERNEL
RING 0 - NO FIRMWARE SERVICES
PAGING   own tables, 4 GiB identity mapped, CR3 = 0x1dc86000
IDT      256 vectors loaded, CPL = 0, CS = 0x0038
FRAMEBUFFER 1920X1080 AT 0x80000000
MEMORY MAP 4992 BYTES, 48 PER DESCRIPTOR
RSDP 0x1fe6b014
EXECUTING DIV BY ZERO
EXCEPTION CAUGHT IN RING 0, VECTOR 0
THE IDT IS OURS - HALTING
```

- its own stack, taken from the boot info
- its own page tables: 2 MiB pages, identity mapping, CR3 switched at runtime
- its own IDT: 256 gates, and a real `div` by zero is caught by vector 0
- its own 5x7 bitmap font drawn straight into the framebuffer (no console)
- serial (COM1) as the only debug channel, since `printf` needs firmware

`make kernel-test` verifies all of it from the outside: it boots, runs `boot`,
then asserts on the serial log and the framebuffer size — 5 passes or it exits
non-zero.

Two things that bit this build, both now enforced:

- the kernel is **position independent** (`-fpie`, base 0). `mkkernel.sh` fails
  the build if the ELF still has `R_X86_64_*` relocations, because an absolute
  image loaded at the wrong address faults on its first string.
- `1 / zero` written in C is folded away at `-O2`, so the IDT test issues `div`
  in inline assembly instead. Otherwise the "prove the IDT works" line is a lie.

What is still missing before this can be called an OS: no interrupt
controllers (APIC/PIC) and no timer, so no preemption; no keyboard driver, so
the machine is dead after the fault and the power button is the only exit; no
allocator built from the memory map; no SMP; no disk driver. The next slice is
APIC + timer + keyboard, then a heap, then the window manager from the graphics
work above runs in ring 0.

## Magic 8 ball

```
plasma\# 8ball will this boot

  q: will this boot

  shaking...

      .-------.
     /         \
    |     8     |
     \         /
      '-------'
      no     "My reply is no"
  1 asked: 0 yes 0 maybe 1 no
```

`8ball <question>` answers once. `8ball` with no arguments opens a session: ask
as many questions as you like, `q` or a blank line leaves, and the tally of
yes/maybe/no persists for the whole session. The 20 classic answers are split
10 affirmative / 5 non-committal / 5 negative and colored to match.

There is no RNG in firmware, so the seed comes from `RuntimeServices->GetTime`
plus `GetNextMonotonicCount`, fed into xorshift64. The answering logic
(`src/eightball.c`) is firmware-free and host-tested.

## Layout

```
include/efi_types.h   base types, EFI_STATUS, EFI_TIME, GUIDs, attrs, colors
include/efi.h         protocol structs in UEFI 2.10 field order
include/plasma.h      shell-wide API + plasma_t state
src/lib.c             memcpy/memset/memcmp, str*/wstr*, widen
src/format.c          vsnprintf (%s %c %d %u %x %p, width, 0-pad)
src/tokenize.c        whitespace split with double-quote grouping
src/path.c            "a/../b" -> "/a/b", Unix style, clamps at root
src/vfs.c             mount table: add/remove/resolve, longest-prefix matching
src/console.c         buffered ConOut writer, colors, kprintf
src/fs.c              volume open + vfs_open through the mount table
src/shell.c           prompt, line editor, history, builtin dispatch
src/cmds/fs_cmds.c    file system + mount/umount/lsvol commands
src/cmds/text_cmds.c  head, tail, wc, grep, hexdump
src/gfx.c             GOP framebuffer: modes, primitives, the desktop
src/cmds/gfx_cmds.c   the `gop` command
src/loader.c          the one-way door: BOOT_INFO + ExitBootServices
kernel/kernel.c       ring 0: own stack, page tables, IDT, font, serial
kernel/link.ld        position-independent layout at base 0
scripts/mkkernel.sh   builds the kernel blob embedded in the EFI binary
scripts/kernel-test.py verifies the takeover from outside
src/cmds/sys_cmds.c   system commands
src/cmds/eightball_cmd.c  the interactive 8ball game (entropy, prompts, art)
src/eightball.c       answer table + xorshift64 picker (host-tested)
src/main.c            efi_main
tests/host_test.c     host unit tests (format / tokenize / path / string)
scripts/              mkesp.sh, mkgpt.sh, mkiso.sh, run-qemu.sh, smoke.py (+ smoke.sh)
docs/superpowers/     design doc and implementation plan
```

Adding a command: write `int cmd_foo(UINTN argc, CHAR16 **argv)` in
`src/cmds/`, declare it in `include/plasma.h`, add one row to `plasma_cmds[]`
in `src/shell.c`. The dispatcher and `help` pick it up automatically.

## Verification

`make test` compiles the firmware-independent modules with the host compiler and
checks argument splitting, path normalization (including `..` above the root),
mount-table resolution (longest prefix, segment boundaries, unmount fallback,
the table limit) and the printf implementation — 2137 assertions.

`make smoke` boots the real binary under OVMF in QEMU with **two** disks, waits
for the screen to settle, then types ~45 commands over QMP and captures one
screenshot per group: navigation, `cat`, `df`/`free`, writes, `memmap`, both
`8ball` modes, `lsvol`/`mount fs1`/`cat` from the second disk, `umount`, the
text tools (`wc`, `head`, `grep -n`, `tail`, `help grep`, `uptime`, `sync`,
`rmdir`), and finally `gop list` plus `gop desktop` — the desktop grab comes back
as a 1920x1080 image, which is how the mode switch is verified.

Status: boots on OVMF, reads and writes FAT volumes, mounts and unmounts a
second volume, all commands above verified on screen. Real media verified too:
a superfloppy FAT32 USB stick and a GPT/ESP disk both boot from USB and keep
files across a reboot, and an El Torito ISO boots read-only (`touch` fails with
`read-only file system`). Untested: real-hardware boot (no metal run yet),
FAT12/16 volumes, writing to the virtual root (rejected by design), very large
directories (the directory buffer is 4 KiB).
