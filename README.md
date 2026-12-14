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
make esp      # -> build/esp/ + build/plasma-esp.img (64 MiB FAT32)
make smoke    # boot it in QEMU/OVMF, type commands, save screenshots
```

The image is a PE32+ EFI application linked with
`/subsystem:efi_application /entry:efi_main`, so firmware loads it directly.

## Run

```sh
./scripts/run-qemu.sh          # windowed QEMU + OVMF, interactive
./scripts/smoke.sh             # headless, scripted, writes build/shot*.png
```

Real hardware: write `build/plasma-esp.img` to a USB stick (`dd`), or copy
`build/esp/EFI` onto any FAT32 EFI system partition and boot it (or drop
`BOOTX64.EFI` into `EFI/BOOT/` and select it from the firmware boot menu).

## Commands

| table | commands |
|---|---|
| files | `ls [-l] [-a] [path]` `cd [path]` `cd -` `pwd` `cat file...` `head [-n N] file` `tail [-n N] file` `wc file...` `grep [-n] pattern file...` `hexdump file` |
| write | `mkdir dir` `rmdir dir` `rm path` `cp src dst` `mv src dst` `touch file` |
| volumes | `df` `mount [fsN] [path]` `umount <path>` `lsvol` |
| games | `8ball [question]` |
| system | `help [command]` `echo` `uname` `whoami` `date` `uptime` `free` `memmap [low]` `sync` `history` `clear` `reboot` `exit` |

Paths are Unix style: `/` is the root, `\` is accepted as a separator, `~` also
means `/`, `.`/`..` resolve textually, and arguments may be double-quoted. The
line editor supports backspace and up/down history.

Adding a command: write `int cmd_foo(UINTN argc, CHAR16 **argv)` in
`src/cmds/`, declare it in `include/plasma.h`, add one row to `plasma_cmds[]`
in `src/shell.c`. The dispatcher and `help` pick it up automatically.

Deliberately **not** implemented: pipes, redirection, globbing, job control,
scripts. This is a shell, not a POSIX userland.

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
src/cmds/sys_cmds.c   system commands
src/cmds/eightball_cmd.c  the interactive 8ball game (entropy, prompts, art)
src/eightball.c       answer table + xorshift64 picker (host-tested)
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
checks argument splitting, path normalization (including `..` above the root),
mount-table resolution (longest prefix, segment boundaries, unmount fallback,
the table limit) and the printf implementation — 2137 assertions.

`make smoke` boots the real binary under OVMF in QEMU with **two** disks, waits
for the screen to settle, then types ~40 commands over QMP and captures one
screenshot per group: navigation, `cat`, `df`/`free`, writes, `memmap`, both
`8ball` modes, `lsvol`/`mount fs1`/`cat` from the second disk, `umount`, and the
text tools (`wc`, `head`, `grep -n`, `tail`, `help grep`, `uptime`, `sync`,
`rmdir`).

Status: boots on OVMF, reads and writes FAT volumes, mounts and unmounts a
second volume, all commands above verified on screen. Untested: real-hardware
boot, FAT12/16 volumes, writing to the virtual root (rejected by design), very
large directories (the directory buffer is 4 KiB).
