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
type 'help' for the command list, 'exit' to return to firmware

plasma\# ls
EFI/  README.MD
plasma\# uname
PlasmaOS 0.1 x86_64 uefi
firmware: EDK II rev 0x00010000
plasma\# df
* fs0: QEMU VVFAT  503 MB free of 503 MB
plasma\#
```

## Build

Needs `clang`, `lld-link`, `make`. `make iso` additionally needs `xorriso`.

```sh
make          # -> build/BOOTX64.EFI   (PE32+ EFI application, machine 0x8664)
make test     # host unit tests for the pure logic (runs on Linux, no firmware)
make esp      # -> build/esp/ + build/plasma-esp.img (64 MiB FAT32)
make vbox     # -> build/plasma-os.vmdk for VirtualBox
make iso      # -> build/plasma-os.iso (UEFI-bootable CD/DVD image)
make smoke    # boot it in QEMU/OVMF, type commands, save screenshots
```

The image is a PE32+ EFI application linked with
`/subsystem:efi_application /entry:efi_main`, so firmware loads it directly.

## Run

```sh
./scripts/run-qemu.sh          # windowed QEMU + OVMF, interactive
./scripts/smoke.sh             # headless, scripted, writes build/shot*.png
```

### VirtualBox

```sh
make vbox
```

This creates `build/plasma-os.vmdk` and, if `VBoxManage` is available, creates
a registered VM named `PlasmaOS` with EFI firmware. Start it from VirtualBox
Manager or run `VBoxManage startvm PlasmaOS --type headless`.

To configure it manually, create a 64-bit VM with EFI enabled, 512 MB RAM, no
network adapter, and attach `build/plasma-os.vmdk` as a SATA disk. The disk
starts at the EFI fallback loader `EFI/BOOT/BOOTX64.EFI`, so no operating-system
installer or boot menu entry is required.

### ISO

Run `make iso` and attach `build/plasma-os.iso` to a VirtualBox optical drive.
Enable EFI in the VM settings; the ISO contains an El Torito EFI boot image and
starts the same `BOOTX64.EFI` shell as the disk image.

Real hardware: write `build/plasma-esp.img` to a USB stick (`dd`), or copy
`build/esp/EFI` onto any FAT32 EFI system partition and boot it (or drop
`BOOTX64.EFI` into `EFI/BOOT/` and select it from the firmware boot menu).

## Commands

| group | commands |
|---|---|
| files | `ls [-l] [-a] [path]` `cd [path]` `pwd` `cat file...` `mkdir dir` `rm path` `cp src dst` `mv src dst` `touch file` `tree [path] [depth]` `stat path` |
| volumes | `df` `mount` |
| system | `help` `echo` `uname` `whoami` `date` `free` `memmap [low]` `history` `8ball [question]` `clear` `reboot` `exit` |

Paths accept `/` or `\`, `~` means the volume root, `.`/`..` are resolved
textually, arguments may be double-quoted. The line editor supports backspace
and up/down history.

Deliberately **not** implemented: pipes, redirection, globbing, job control,
scripts. This is a shell, not a POSIX userland.

## Layout

```
include/efi_types.h   base types, EFI_STATUS, EFI_TIME, GUIDs, attrs, colors
include/efi.h         protocol structs in UEFI 2.10 field order
include/plasma.h      shell-wide API + plasma_t state
src/lib.c             memcpy/memset/memcmp, str*/wstr*, widen
src/format.c          vsnprintf (%s %c %d %u %x %p, width, 0-pad)
src/tokenize.c        whitespace split with double-quote grouping
src/path.c            "a/../b" -> absolute EFI path, clamping at root
src/console.c         buffered ConOut writer, colors, kprintf
src/fs.c              boot volume root, absolute open helper
src/shell.c           prompt, line editor, history, builtin dispatch
src/cmds/fs_cmds.c    file system commands
src/cmds/sys_cmds.c   system commands
src/main.c            efi_main
tests/host_test.c     host unit tests (format / tokenize / path / string)
scripts/              mkesp.sh, run-qemu.sh, smoke.py (+ smoke.sh)
docs/superpowers/     design doc and implementation plan
```

Adding a command: write `int cmd_foo(UINTN argc, CHAR16 **argv)` in
`src/cmds/`, declare it in `include/plasma.h`, add one row to `plasma_cmds[]`
in `src/shell.c`. The dispatcher and `help` pick it up automatically.

## Verification

`make test` compiles the firmware-independent modules with the host compiler and
checks argument splitting, path normalization (including `..` above the root)
and the printf implementation — 34 assertions.

`make smoke` boots the real binary under OVMF in QEMU, waits for the screen to
settle, types `pwd`, `ls`, `ls -l`, `uname`, `cat readme.md`, `df`, `free`,
`mkdir tmp`, `cp readme.md tmp/copy.md`, `ls -l tmp`, `tree`, `history`,
`memmap` over QMP, and captures screenshots of the result.

Status: boots on OVMF, reads and writes the FAT volume, all commands above
verified on screen. Untested: real-hardware boot, FAT12/16 volumes, very large
directories (the directory buffer is 4 KiB).
