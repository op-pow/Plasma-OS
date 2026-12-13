# PlasmaOS UEFI shell — design

Date: 2026-12-13
Status: approved by user ("approve (make it 64-bit, not 32 or 16-bit)")

## Intent

Give the empty `Plasma-OS` repo a real, bootable artifact: a small interactive
shell that runs as a native x86_64 UEFI application and feels like a
Linux/Unix shell (prompt, coreutils-flavored commands, history, colored
`ls`, `df`, `free`). Built from scratch: no EDK2, no gnu-efi, no libc.

## Goals

- 64-bit only: x86_64 PE32+ EFI application (`Machine = 0x8664`, EFI
  application subsystem).
- Hand-written EFI headers (types, Boot Services, Runtime Services, Simple
  Text I/O, Simple File System, Loaded Image) — no external UEFI SDK.
- Own freestanding libc subset (`memcpy`, `memset`, `snprintf`, tokenizer,
  path normalizer).
- Interactive shell over the console with line editing (backspace, history),
  a command table, and ~20 builtins.
- Real verification: host unit tests for the pure logic + a QEMU/OVMF boot
  smoke test that types commands over QMP and reads the screen back.

## Non-goals

- No pipes, redirection, job control, subshells, or scripting language.
- No custom block/network drivers; only what firmware exposes (SimpleFS).
- Not a bootloader for a kernel; this is a UEFI *application*.

## Anti-goals

- Vendoring EDK2/gnu-efi headers to "just get it building".
- Faking command output (e.g. invented disk sizes) to look complete.
- Shipping without ever booting the binary in firmware.

## Constraints

- Build machine has clang, ld.lld, lld-link, qemu-system-x86_64 11.1.4,
  mtools, OVMF at `/usr/share/edk2/x64/`.
- No mingw gcc and no gnu-efi headers installed → link PE/COFF directly
  with `clang --target=x86_64-pc-win32-coff` + `lld-link`.
- Microsoft x64 calling convention; `efi_main` entry point.

## Approaches considered

1. **EDK2 build (BaseTools/`edk2` tree)** — canonical but drags in a
   submodule tree, python build system, and thousands of files into an
   otherwise empty repo. Rejected: not "from scratch", huge.
2. **gnu-efi + gcc** — smaller, but gnu-efi headers/libs aren't installed
   and it hides the ABI we want to own. Rejected: adds a dependency and
   the headers are the interesting part.
3. **Own headers + clang COFF + lld-link** — ~200 lines of struct
   declarations, zero dependencies, single `make`. Chosen.

## Design

Layout:

    include/efi_types.h   base types, EFI_STATUS, EFI_TIME, GUID, attrs, colors
    include/efi.h         protocols: SimpleTextIn/Out, BootServices, RuntimeServices,
                          SystemTable, File, FileInfo, FileSystemInfo, LoadedImage
    include/plasma.h      shell-wide API and `plasma_t` state
    src/guids.c           protocol GUID constants
    src/lib.c             memcpy/memset/memcmp/str*/wstr*, widen()
    src/format.c          plasma_vsnprintf / plasma_snprintf (%s %c %d %u %x %llu %% + width/zero-pad)
    src/tokenize.c        plasma_split(): space/tab split with double-quote grouping
    src/path.c            plasma_normalize(): '/'-'\\' convert, collapse, resolve . .. ~
    src/console.c         buffered console writer, colors, kprintf, clear
    src/fs.c              boot-volume root discovery, absolute open helper
    src/shell.c           prompt, line editor (backspace + history), builtin table, dispatch
    src/cmds/fs_cmds.c    ls cd pwd cat mkdir rm mv cp touch tree stat df mount
    src/cmds/sys_cmds.c   help echo uname whoami date free clear history reboot exit
    src/main.c            efi_main: watchdog off, banner, root volume, shell loop
    tests/host_test.c     host-compiled unit tests for format/tokenize/path/lib
    scripts/mkesp.sh      FAT image with mtools for real hardware/USB
    scripts/run-qemu.sh   boots build/esp/ via OVMF under QEMU
    scripts/smoke.py      QMP driver: type commands, screendump, exit

Command surface (the "small" line): no pipes/redirection. `~` means the
volume root (there is no /home in firmware).

Verification:

1. `make test` — host unit tests must pass (format specifiers, argument
   splitting, path normalization edge cases).
2. `make` — produces `build/BOOTX64.EFI`; `file` must report
   `PE32+ executable (EFI application) x86-64`.
3. `make smoke` — OVMF boot, QMP types `pwd`, `ls`, `cat readme.md`,
   `df`, `free`; screendump captured. Acceptance: the screenshot shows the
   prompt and command output; no hang, no firmware error screen.

## What is left to the builder

Exact wording of the banner/help text, column layout of `ls -l`, and which
extra read-only commands (e.g. `uptime`) are worth adding.
