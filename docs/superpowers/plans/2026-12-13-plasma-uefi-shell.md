# PlasmaOS UEFI shell implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans. Steps use checkbox (`- [ ]`) syntax.

**Goal:** A bootable x86_64 UEFI application that provides a small
Linux-flavored interactive shell over the firmware console and file system.

**Architecture:** Freestanding C, no libc/SDK. Hand-written EFI protocol
structs; clang emits COFF objects for `x86_64-pc-win32-coff`; `lld-link`
produces the PE32+ EFI application. Pure logic (format/tokenize/path/lib)
is host-compilable so it can be unit-tested on Linux.

**Tech Stack:** C11, clang, lld-link, GNU make, QEMU + OVMF, mtools, python3 (QMP).

**Spec:** `docs/superpowers/specs/2026-12-13-plasma-uefi-shell-design.md`

## Global Constraints

- 64-bit only: `--target=x86_64-pc-win32-coff`, `/machine:x64`,
  `/subsystem:efi_application`.
- No `#include` of any libc header except `<stdarg.h>` (compiler-provided).
- All strings handed to firmware are `CHAR16` (`-fshort-wchar`).
- No floating point, no SSE, no stack protector.
- Every file compiles standalone: `-Wall -Wextra` clean.

## Review Focus

- A command given a path that does not exist must print an error and keep
  the shell alive, never hang or exit.
- `cd` into a regular file must fail rather than change the prompt.
- Paths with `..` above the root must clamp to `\`, not wrap or emit
  backslash garbage.
- `ls` on the bare root must not crash when the volume returns `.`/`..`.
- Typing a line longer than the buffer must truncate, not overflow.

---

### Task 1: Host-testable pure logic

**Files:** Create `include/efi_types.h`, `src/lib.c`, `src/format.c`,
`src/tokenize.c`, `src/path.c`, `tests/host_test.c`, `Makefile` (test target).

**Interfaces:** Produces
- `UINTN plasma_vsnprintf(char *out, UINTN cap, const char *fmt, va_list ap)`
- `UINTN plasma_snprintf(char *out, UINTN cap, const char *fmt, ...)`
- `UINTN plasma_split(CHAR16 *line, CHAR16 **argv, UINTN max)`
- `int plasma_normalize(const CHAR16 *in, const CHAR16 *cwd, CHAR16 *out, UINTN cap)`
- `UINTN wstrlen/wstrcmp/wstrcpy/wstrncpy`, `void plasma_widen(const char*, CHAR16*, UINTN)`

- [ ] Step 1: write `tests/host_test.c` asserting `%d`/`%05d`/`%x`/`%s`/`%llu`,
  quoted-argument splitting, and 8 path-normalization cases.
- [ ] Step 2: `make test` → fails (undefined symbols / no rule).
- [ ] Step 3: implement the four modules + Makefile test target.
- [ ] Step 4: `make test` → all checks pass, exit 0.
- [ ] Step 5: commit.

### Task 2: EFI ABI headers and console

**Files:** Create `include/efi.h`, `src/guids.c`, `src/console.c`.

**Interfaces:** Produces `gEfiSimpleFileSystemGuid`, `gEfiFileInfoGuid`,
`gEfiFileSystemInfoGuid`, `gEfiLoadedImageGuid`; `con_putc/con_puts/con_putw/
con_flush/con_set_color/con_reset_color/con_clear/kprintf`.

- [ ] Step 1: declare structs with field order per UEFI 2.10 spec.
- [ ] Step 2: `make` a throwaway `hello` image, link, `file build/BOOTX64.EFI`
  reports PE32+ EFI application.
- [ ] Step 3: boot it in OVMF, confirm the banner renders, then remove the
  throwaway and commit.

### Task 3: File system layer and fs commands

**Files:** Create `src/fs.c`, `src/cmds/fs_cmds.c`.

**Interfaces:** Produces `fs_open_boot_root(EFI_HANDLE, EFI_FILE_PROTOCOL**)`,
`EFI_STATUS fs_open_abs(EFI_FILE_PROTOCOL *root, const CHAR16 *abs, UINT64 mode, UINT64 attr, EFI_FILE_PROTOCOL **out)`,
cmd `int cmd_ls|cmd_cd|cmd_pwd|cmd_cat|cmd_mkdir|cmd_rm|cmd_mv|cmd_cp|cmd_touch|cmd_tree|cmd_stat|cmd_df|cmd_mount(UINTN, CHAR16**)`.

- [ ] Step 1: `ls`/`cd`/`pwd`/`cat` over SimpleFS; every failure path returns
  through `cmd_error`.
- [ ] Step 2: boot, exercise `pwd`, `ls`, `cd EFI`, `cat readme.md` in QEMU.
- [ ] Step 3: commit.

### Task 4: System commands and shell loop

**Files:** Create `src/cmds/sys_cmds.c`, `src/shell.c`, `src/main.c`.

**Interfaces:** Produces `shell_run(void)`, `shell_history_add`, `shell_history_dump`,
`const plasma_cmd plasma_cmds[]`, `efi_main`.

- [ ] Step 1: help/echo/uname/whoami/date/free/clear/history/reboot/exit.
- [ ] Step 2: line editor with backspace + up/down history, dispatch table.
- [ ] Step 3: `make` clean, `make smoke` screenshot shows prompt + output.
- [ ] Step 4: commit.

### Task 5: Docs, packaging, smoke test

**Files:** Create `README.md`, `scripts/mkesp.sh`, `scripts/run-qemu.sh`,
`scripts/smoke.py`, `.gitignore`.

- [ ] Step 1: scripts build a FAT image and boot it; smoke.py types commands
  over QMP and writes `build/shot.ppm`.
- [ ] Step 2: run the full `make test && make && make smoke` chain, inspect
  the screenshot, record real output in the report.
- [ ] Step 3: commit.
