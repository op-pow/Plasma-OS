# Plasma-OS

Main Developer: ![If you want to view this larger, right click this, open image in new tab, and then change the size parameter to 360.](https://avatars.githubusercontent.com/u/115497288?v=4&size=30)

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

Needs `clang`, `lld-link`, `make`. `make iso` additionally needs `xorriso`.

```sh
make          # -> build/BOOTX64.EFI   (PE32+ EFI application, machine 0x8664)
make test     # host unit tests for the pure logic (runs on Linux, no firmware)
make esp      # -> build/esp/ + build/plasma-esp.img (64 MiB FAT32, superfloppy)
make gpt      # -> build/plasma-gpt.img (GPT disk with a real ESP, 128 MiB)
make vbox     # -> build/plasma-os.vmdk for VirtualBox
make iso      # -> build/plasma-os.iso (UEFI CD/DVD, read-only by design)
make smoke    # boot it in QEMU/OVMF, type commands, save screenshots
```

The image is a PE32+ EFI application linked with
`/subsystem:efi_application /entry:efi_main`, so firmware loads it directly.

## Run

```sh
./scripts/run-qemu.sh          # windowed QEMU + OVMF, interactive
./scripts/smoke.sh             # headless, scripted, writes build/shot*.png
```

### Windows

Native PowerShell launcher (no WSL needed at runtime):

```powershell
.\scripts\run-qemu.ps1              # gtk window
.\scripts\run-qemu.ps1 -Nographic   # serial in the console
.\scripts\run-qemu.ps1 -DryRun      # print the QEMU command line, then exit
```

Missing QEMU is auto-installed with winget (`SoftwareFreedomConservancy.QEMU`).
OVMF firmware is searched in the QEMU / MSYS2 install dirs; pass
`PLASMA_OVMF_CODE` / `PLASMA_OVMF_VARS`, or drop `OVMF_CODE.4m.fd` +
`OVMF_VARS.4m.fd` into `build\ovmf\`. If `build\plasma-esp.img` is missing the
script asks WSL to run `make esp`.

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

Real hardware: `make gpt` then
`sudo dd if=build/plasma-gpt.img of=/dev/sdX bs=4M conv=fsync` (a partitioned
disk is what most firmware wants), or `make esp` for the plain FAT32 image, or
just copy `build/esp/EFI` onto an existing FAT32 EFI system partition. You can
also drop `BOOTX64.EFI` into `EFI/BOOT/` and pick it from the firmware boot menu.

## Commands

| table | commands |
|---|---|
| files | `ls [-l] [-a] [path]` `cd [path]` `pwd` `cat file...` `mkdir dir` `rm path` `cp src dst` `mv src dst` `touch file` `tree [path] [depth]` `stat path` |
| volumes | `df` `mount` |
| system | `help` `echo` `uname` `whoami` `date` `free` `memmap [low]` `history` `8ball [question]` `clear` `reboot` `exit` |
| files | `ls [-l] [-a] [path]` `cd [path]` `cd -` `pwd` `cat file...` `head [-n N] file` `tail [-n N] file` `wc file...` `grep [-n] pattern file...` `hexdump file` |
| write | `mkdir dir` `rmdir dir` `rm path` `cp src dst` `mv src dst` `touch file` |
| volumes | `df` `mount [fsN] [path]` `umount <path>` `lsvol` |
| games | `8ball [question]` |
| graphics | `gop [list\|WxH\|desktop\|text]` |
| kernel | `plasma` (one-way: leaves UEFI and starts the Plasma OS desktop) |
| install | `setup` (UEFI shell only: scan disks, create 1 GiB GPT ESP + copy boot files, add UEFI boot entry) |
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
| `make iso` | `build/plasma-os.iso` | ISO9660 + El Torito | **no** | CD/DVD boot, read-only rescue shell |

Why the default is not an ISO: ISO9660 is read-only by definition, so half the
shell (`touch`, `mkdir`, `cp`, `rm`) would be dead on arrival. Also, UEFI El
Torito points at a **FAT filesystem image**, not at a `.EFI` binary — so an ISO
still contains a FAT image; the ISO only adds a read-only wrapper around it.
Verified on OVMF: an ISO boot shows the embedded `efiboot.img` as `/boot`,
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

## Setup command (UEFI shell only)

Run `setup` from the PlasmaOS UEFI shell before `plasma` (after `plasma` the
firmware boot services are gone and the shell is replaced by the kernel):

```
plasma# setup
PlasmaOS setup
Scanning disks...
  ID  Hardware                       Total        Used         Free
  A   QEMU HARDDISK                64.00 MB     1.70 MB      62.30 MB     [boot]
  B   QEMU HARDDISK                2.00 GB      0 B          2.00 GB
Choose disk (A-B, Q to cancel): B
Create a 1 GB partition for PlasmaOS? [y/N]: y
...
Boot entry Boot0005 added first in BootOrder.
Setup complete! Reboot and select PlasmaOS if needed.
```

It scans `EFI_BLOCK_IO_PROTOCOL` physical disks, tries ATA IDENTIFY for the
model name (falling back to a generic block-device name), and computes disk
used/free space from the firmware's FAT volume info plus other partitions.
It asks for a letter, then asks before making a 1 GiB GPT EFI System Partition.
If there is no 1 GiB free gap, setup lists the partitions on that disk as
`B1`, `B2`, ... with their GPT names / FAT32 labels and sizes, and asks which
one to shrink. A shrinkable FAT32 partition can be shrunk by ~1 GiB (its BPB
is updated and the FAT is checked so no allocated cluster is cut off); other
filesystems are refused so data is not corrupted. The freed gap is then used
for the new partition. The new partition is formatted FAT32 with
`EFI/BOOT/BOOTX64.EFI` copied from the running boot volume, then a `BootXXXX`
load option (`PlasmaOS`) is added and prepended to `BootOrder`. Existing GPT
partitions are preserved; a blank disk gets a new GPT + protective MBR.
Existing MBR partition tables and the running superfloppy boot disk are refused
to avoid data loss. Only 512-byte logical-sector disks are supported for
installation.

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

`plasma` is the one-way door. The application becomes a bootloader: it reserves
pages, copies a position-independent kernel there, fills a `BOOT_INFO`
(framebuffer, memory map, RSDP, stack), calls `ExitBootServices`, and jumps.
After that call no firmware service exists.

What runs in ring 0 now, all written here:

```
+-- TERMINAL --------------------------------- [ - ] [ [] ] [ X ] --+
| PlasmaOS 1.0 - type 'help' for commands                         |
| plasma> uname                                                    |
| PlasmaOS 1.0 x86_64                                              |
| plasma> ls                                                       |
| efi/    readme.md  27417 bytes                                   |
| plasma>                                                          |
+------------------------------------------------------------------+
PLASMA OS [>_ TERMINAL]                                   23:05:25
```

The desktop is deliberately plain: a gradient wallpaper, one terminal window
(title bar `TERMINAL` with minimize / maximize / close buttons, accent line
and frame) and a taskbar with `PLASMA OS`, a `TERMINAL` app button and a live
`HH:MM:SS` clock on the right, read from the CMOS realtime clock (BCD/24h/12h
handled, falls back to uptime if the RTC returns nonsense). The old debug HUD
(masthead, PAGING/HEAP/CR3 block, TICKS/UPTIME box, per-thread bars and
CONTEXT SWITCHES) is gone from the screen - those numbers still go to the
serial log.

- **own stack, page tables, IDT** — 2 MiB pages, identity map, CR3 switched at
  runtime, 256 gates with vector 0/13 reporting and halting
- **APIC, not the legacy PIC** — LAPIC base from MSR 0x1B, IOAPIC routes ISA
  IRQ1 (keyboard) to vector 0x21, and the LAPIC timer is calibrated against the
  PIT (one-shot from 0xFFFFFFFF for 100 ms) then runs periodic at ~100 Hz; the
  PIC is masked off entirely once that is done
- **preemptive scheduler** — `sched_tick` runs from the timer stub, saves the
  interrupted stack, and hands the next thread's stack back so the stub can
  `iretq` into it. Three worker threads are tight `counter++` loops that never
  yield, so their advancing counters prove preemption. A fourth thread is user
  mode.
- **own GDT + TSS** — kernel/user code and data descriptors, 64-bit TSS with
  `rsp0` for the ring 3 stack switch
- **ring 3 + syscalls** — a hand-written 21-byte user program is copied into a
  user-mapped page and entered with `iretq`; `int 0x80` is a DPL-3 gate that
  dispatches `sys_write` (1) and `sys_exit` (2). It works: the `U` above came
  from ring 3 through that gate
- **ATA PIO driver + FAT32 parser** — LBA28 reads on 0x1F0, then BPB parsing and
  root-directory cluster walking, because `ExitBootServices` took the firmware's
  storage stack away. It enumerates its own ESP: `EFI/` and `README.MD 15352 bytes`
- **bump allocator** over the largest `EfiConventionalMemory` region, handing out
  zeroed pages
- **own 5x7 font** drawn straight into the 1920x1080 framebuffer, plus COM1
  serial as the debug channel

Controls: `ESC` halts, `Ctrl+R` does a graceful reboot, `Ctrl+D` runs a real `div` by zero so
you can watch the handler catch vector 0.

`make kernel-test` boots, runs `plasma`, types into the kernel and then verifies
17 things from outside: entry, CR3 switch, APIC found, IOAPIC routing, timer
calibration and interrupts, allocator zeroing, keyboard delivery, ATA read,
FAT32 parse, scheduler start, all three threads progressing, context switches,
GDT/TSS load, ring 3 syscall write, ring 3 exit, and a 1920x1080 grab.

Bugs this brought up, each now encoded in the code or the test:

- **long mode interrupt frames are 5 qwords** (RIP, CS, RFLAGS, RSP, SS) even at
  the same privilege, and `IRETQ` pops all five. A 3-qword fabricated thread
  frame makes the thread start with RSP = 0 and triple fault
  (CR2 = 0xfffffffffffffff8 in the QEMU trace).
- **EPIC EOI routing**: after moving the keyboard to the IOAPIC, the handler
  still sent EOI to the PIC, so the LAPIC ISR bit never cleared and exactly one
  keystroke was delivered.
- **GDT descriptor math**: G/D/B/L/AVL live in bits 52-55 and base 24-31 in
  56-63; shifting the flags to 56 silently produced a garbage code segment.
- **`-fpie -fno-pic` is just `-fno-pic`**, so strings stayed absolute and read as
  NUL from low memory.
- **`1 / zero` in C is folded at -O2**, so the fault demo issues `div` in asm.

Closed since the first kernel version:

- **AHCI** — PCI scan (functions included, the SATA controller is 0x1f.2), ABAR,
  port take-over from the firmware, command list + FIS + PRDT, READ DMA EXT.
  The kernel test runs on q35 now and reads its ESP over AHCI DMA.
- **VFS** — `vfs_open`/`vfs_read` walk a path component by component
  (`/EFI/BOOT/BOOTX64.EFI` resolves), match 8.3 names and follow cluster chains.
  The test checksums README.MD through the VFS and compares it to the host file.
- **Console scrollback** — the console band is memmoved up a line instead of
  being wiped, exercised by typing 60 newlines in the test.
- **Per-process address spaces** — `proc_cr3` builds a private PML4 that shares
  every kernel mapping but replaces the 1 GiB chunk holding `0x40000000` with a
  fresh PD + 4 KiB page table, so the same virtual address points at different
  physical frames in different processes. Two ring 3 tasks both write and read
  `0x40000000`, see their own value (65 and 66), and run under different CR3
  values that the scheduler swaps on context switch.

- **SMP** — the MADT is parsed from ACPI to find the APIC IDs, and each
  application processor is started with INIT-SIPI through the LAPIC ICR. An AP
  wakes in real mode with no page tables of ours, so a 584-byte trampoline at
  0x8000 walks it 16 -> 32 -> 64-bit (own GDT, the BSP's CR3, its own stack) and
  calls `ap_main`. All three secondary cores report in:
  `[smp] aps online: 3 of 3`.

- **ATAPI + ISO9660** — the CD image is a real root, not just a boot medium.
  An AHCI port whose signature reads 0xEB14xxxx is an ATAPI drive, so the kernel
  sends PACKET (0xA0) with the CDB in the command table at 0x40, bit 5 of the
  command header set, features = 0x01 (DMA, *not* bit 1, which means "overlapping
  command" and gets an immediate ABRT) and the byte-count limit in lcyl/hcyl.
  READ(10) then returns 2048-byte sectors, the ISO9660 primary volume descriptor
  is parsed from LBA 16, and directory records are walked with the ";1" version
  suffix stripped. `make iso` + `make iso-test` verify `/README.MD` off the CD
  byte for byte against the host file, plus SMP and ring 3 still running.

- **Own graphics** — the kernel no longer draws into whatever mode the firmware
  left behind. It programs the mode itself through the Bochs/VBE dispi registers
  (ports `0x1CE/0x1CF`), reads `xres/yres/bpp` back to prove the mode took, and
  takes the adapter's linear framebuffer from its PCI BAR. Drawing goes to a RAM
  backbuffer and is presented to VRAM, so a frame is never half painted.
- **Resolution follows the monitor** — nothing is hardcoded: the loader passes
  the firmware's (EDID-preferred) GOP size in BOOT_INFO and the kernel sets that
  mode, falling back through 2560x1440 / 1920x1080 / 1600x900 / 1366x768 /
  1280x720 / 1024x768 / 800x600 only if the adapter refuses it or video memory
  cannot hold a frame. Layout is relative: the terminal window, console band
  and taskbar recompute from the real width/height. Verified at 1280x800 (QEMU
  default EDID) and 1600x900 (`VGA,edid=on,xres=1600,yres=900`).
- **Resolution auto-follows the computer/monitor continuously** — the kernel
  maps QEMU stdvga's read-only EDID blob (PCI BAR2 offset 0) and polls its
  preferred detailed timing at ~4 Hz in the main loop. It logs the mode read
  after boot (`[gfx] edid preferred WxH`), and whenever the computer/monitor's
  preferred resolution changes (`[gfx] edid change WxH`) it programs that mode
  itself, takes/reuses a backbuffer for the new size and re-lays out the
  desktop, terminal console, windows, taskbar and cursor live
  (`[gfx] auto modeset WxH`); the test changes EDID 1920x1080 -> 1280x800 ->
  1920x1080 while the machine is running. The dispi live-register watcher
  stays active too: external `xres/yres/bpp` changes (e.g. VirtualBox, a
  manual `mode WxH`) are picked up as `[gfx] display changed to WxH` and
  trigger the same relayout; writing `VIRT_WIDTH` (index 6) keeps the stride
  in sync on live changes.
- **Pointer integration in QEMU (virtio-tablet)** — the cursor no longer starts
  in the middle of the screen: with `-device virtio-tablet-pci` (now in
  `run-qemu.sh` / `run-qemu.ps1`) the host pointer position comes in as
  absolute device coordinates, so the cursor sits exactly under the host
  pointer. The kernel drives the modern virtio-pci transport itself: PCI
  vendor-capability walk (common / notify / device config), feature word 1
  bit 0 (`VIRTIO_F_VERSION_1`), queue 0 (eventq) prefilled with receive
  descriptors, used ring polled from the main loop. `EV_ABS` ABS_X/ABS_Y are
  mapped from the device's `0..0x7FFF` range straight to pixels (1:1 with the
  host pointer, cursor sprite clipped at the screen edges); `EV_REL`
  `REL_WHEEL` scrolls the console, and the PS/2 wheel copy is dropped while
  the tablet owns the pointer so a notch never scrolls twice. The tablet's
  64-bit BAR lands above 4 GiB on q35, so paging got a second PML4 entry
  (`map_mmio`) instead of identity-mapping the world. No tablet (VirtualBox,
  real hardware) → falls back to the PS/2 relative mouse.
- **Console scrollback + mouse wheel** — kernel console text is no longer
  pixels only: a 400x200 ring of cells (character + colour) is re-rendered on
  demand. The wheel scrolls 1 line per notch (snappy, immediate present),
  clamped both ways: wheel up stops at the oldest line, wheel down stops with
  the newest line on the bottom row of the console band. While at the live
  bottom new output auto-scrolls the view down; scrolled up, the view stays on
  the same text. The PS/2 mouse is negotiated as IntelliMouse (sample rate
  200/100/80, device id 3/4, 4-byte packets) and the wheel nibble is a signed
  4-bit delta (ps/2 sends -1 for wheel up; negated like Linux does).
- **A clock that keeps time** — the LAPIC timer is calibrated against the PIT's
  *counter* (1.193182 MHz, divisor 11931 reloads every 10 ms), not its
  interrupts: counting IRQ0 ticks came out 2.6x short (and 23x with a 10-tick
  window) and the uptime ran fast. 50 PIT reloads = 0.5 s, polled with no
  interrupts involved; the measured 100 Hz drives the kernel tick counter (and
  the RTC fallback in the taskbar clock).
- **4 second boot animation** — right after the kernel takes the display and
  allocates the backbuffer, a CD spins on screen for 4.000 s (timed off PIT
  channel 0's counter at 1.193182 MHz, ~250 frames) before the desktop comes
  up: silver radial base with faint track rings, a rotating iridescent sheen
  band, a real centre hole showing the wallpaper, and `PlasmaOS` drawn in the
  kernel font on the label, rotated around the hub so it travels with the disc.
  The label is inverse-mapped per pixel with a 512-step Q14 sin/cos table, and
  only the disc's square is copied to scanout each frame. Logs
  `[boot] splash: spinning CD, 4s` and `[boot] splash done <frames> frames`.
- **Desktop** — gradient wallpaper, one terminal window (title bar, accent
  line, body), and a 56 px taskbar with `PLASMA OS` and a live `HH:MM:SS` clock
  from the CMOS RTC. No debug HUD on screen: tick/heap/thread/context-switch
  numbers only go to serial. A 12x18 software cursor in white-on-black with the
  background under it saved and restored on every move, so it can be lifted and
  redrawn without leaving ghosts; it clips at the screen edges so an absolute
  pointer can reach the last pixel.
- **Web browser (HTML + CSS + JavaScript)** - the launcher `Browser` app (or
  `browse [url]` in the terminal; `fetch <url>` also prints a page) is a real
  HTTP client and a from-scratch engine in the kernel:
  - **Network/fetch**: e1000 NIC, ARP, IPv4, UDP/DNS, TCP, HTTP/1.0 `GET`
    with Content-Length + chunked decoding, 256 KiB page buffer, redirects.
    QEMU/VirtualBox user-mode NAT uses 10.0.2.15 / gateway 10.0.2.2 / DNS
    10.0.2.3.
  - **HTML**: DOM tree parser (void/self-closing tags, implicit `p`/`li`/
    `tr`/`td` closing, comments/doctype, raw script/style/title/textarea,
    named + numeric entity decoding); elements rendered as styled wrapped
    text: headings, paragraphs, div/span, lists (`ul`/`ol`/`li` with bullets
    or numbers), tables (`tr`/`td`/`th` with cell separation), links, bold/
    italic/underline, `<pre>` whitespace, `<hr>`, `<img>` as `[img: alt]`,
    inputs/checkboxes/textareas/selects/buttons (`[value]`, `[x]`), and
    clickable `<a href>` navigation (relative/absolute URL resolution).
  - **CSS**: inline `style=""`, `<style>` blocks and external
    `<link rel="stylesheet">` fetched over HTTP/HTTPS (up to 6). Selectors: tag,
    `*`, `.class`, `#id`, `[attr]`/`[attr=val]`, compound, descendant
    (space) and child (`>`) combinators, comma lists; specificity/order
    cascade + `!important` stripping. Properties: `color`,
    `background`/`background-color` (named colors, `#rgb`, `#rrggbb`,
    `rgb()`), `font-size` (px/pt/em/rem/%/keywords), `font-weight`,
    `font-style`, `text-decoration`, `text-align`, `text-transform`,
    `display` (`inline`/`inline-block`/`block`/`flex`/`inline-flex`/`none`),
    `flex-direction`, `justify-content`, `align-items`, `gap`,
    `margin*` (1-4 value shorthand, `auto`), `padding*`, `width`,
    `max-width`, `height`, `position` (`relative`/`absolute`/`fixed`),
    `left/top/right/bottom` (including negative relative offsets), `border`,
    `white-space`, `visibility`, `opacity`; inherited vs non-inherited props,
    UA defaults, JS `element.style` overrides. Renderer draws per-cell
    foreground/background, bold/italic/underline and CSS font scale; block
    backgrounds and borders paint their computed box width, and flex rows lay
    children side by side with gap/justify-content/align-items and per-child
    boxes.
  - **JavaScript**: lexer + AST parser + interpreter with IEEE-754 doubles
    (SSE2 code path), `var`/`let`/`const`, function declarations/expressions,
    arrow functions (including async syntax), closures, default and rest
    parameters, object/array destructuring, object/array spread, optional
    chaining (`?.`), nullish coalescing (`??`), bitwise/exponent operators,
    template literals, regex literals/`RegExp` with `test`/`exec`/`match`/
    `search`/`replace` (backtracking subset), `class`/`new`/`this`/`extends`
    (basic inheritance),
    `if`/`else`, `while`, `do...while`, `for`, `for...of`, `for...in`,
    `switch`, `try`/`catch`/`finally`, `throw`, `return`/`break`/`continue`;
    arrays and objects with string/number methods; `Math` (floor/ceil/round/
    abs/min/max/pow/sqrt/sin/cos/tan/log/exp/trunc/sign, PI/E), `JSON.parse`/
    `JSON.stringify`, `Object.keys/values/entries/assign/create`, `Array.from/
    isArray`, `map/filter/reduce/find/findIndex/some/every/includes/splice/
    fill/flat/at/reverse/sort/join`, string `padStart/padEnd/replaceAll/
    trimStart/trimEnd/at/lastIndexOf/split/replace/repeat`, `parseInt`/
    `parseFloat`/`isNaN`/`Number.toFixed`/`String.fromCharCode`, `Date.now`,
    `localStorage`/`sessionStorage`, synchronous `fetch` with `.then`/`await`/
    `Promise.resolve`/`Promise.all`, `setTimeout`/`setInterval`/`clear*`,
    plus DOM APIs: `document.getElementById/querySelector/
    querySelectorAll/getElementsByTagName/getElementsByClassName/
    createElement/createTextNode/write`, `textContent`/`innerHTML`/`value`/
    `checked`/attributes/`className`/`classList`/`style`/`children`/
    `parentNode`/`appendChild`/`removeChild`/`insertBefore`/`remove`/
    `addEventListener`/inline `onclick`/`oninput`/`onchange`/`onsubmit`/
    `onload`, `.click()`, event objects with `preventDefault`/
    `stopPropagation`, and document/window load events. Clicking inputs focuses
    them (typed text edits their value), clicking buttons runs inline
    `onclick`/listeners, and timers update the page. Web-page scripts run after
    parsing (inline + external `src` over HTTP/HTTPS, up to 6), then CSS/re-layout
    is recomputed.
  - **Images**: `<img src>` fetches over HTTP and decodes PNG (8/16-bit
    grayscale, RGB, palette, gray+alpha, RGBA; non-interlaced), draws them
    inline with aspect-preserving `width`/`height` scaling (clamped to the
    page width and 720 px high), transparent alpha blending, and logs
    `[browser] img url -> 200, N bytes (png WxH)`. Up to 12 images / 48 MB
    decoded pool per page. JPEG/GIF/WebP are not decoded yet.
  - **Box/flex layout**: block elements compute real box left/width from
    `width`/`max-width`, margins, padding and `margin: auto`, paint
    backgrounds/borders across that width, and wrap content to the resulting
    column. `display:flex` rows place children side by side with fixed/auto
    widths, heights, per-child backgrounds/borders, `gap`,
    `justify-content` (start/center/end/space-between/space-around) and
    `align-items`. `position:relative` applies signed left/right/top/bottom
    offsets; absolute/fixed overlay boxes paint above flow content.
  - **Buttons + positioned boxes**: `<button>` and `<input type=button|submit>`
    render as proper bordered button boxes with padded clickable areas (the
    whole box hit-tests to the node, inline flow preserved); CSS
    `position:absolute|fixed` with `left/top/right/bottom/width/height` and
    `background-color` paints overlay boxes with wrapped text on top of the
    page viewport.
  - **HTTPS**: TLS 1.3 client in `kernel/tls.c` — X25519 ECDHE, AES-128-GCM-
    SHA256, SHA-256/HMAC/HKDF key schedule, encrypted ClientHello/ServerHello
    handshake, server Finished verification, HTTP/1.0 inside encrypted records
    and HTTPS redirects (relative redirects keep the scheme). Logs `[tls] ...`
    and `[net] https status ...`. Certificate chains are parsed/logged but
    **signature/CA validation is not implemented yet** (encrypted transport,
    not authenticated against a trust store); browser page/script/CSS/image
    fetches all follow https://.
  - **Limits**: HTTPS has no certificate validation yet, JPEG/GIF/WebP images are not
    decoded, CSS grid/float/animations/box-shadow/transitions/@media are
    ignored or partial; flex wraps only a single row; layout is still a
    line-oriented box model rather than a full fragment tree. JS has no
    `eval`, generators, modules, `Map`/`Set`, `Date` constructor/methods (only
    `Date.now`), or full Promise microtask/error semantics — `fetch`/promises
    resolve synchronously and `async`/`await` run synchronously. Regex support
    covers common literals/classes/anchors/quantifiers but not lookarounds,
    backreferences, or full capture groups. Address bar is editable (type +
    Enter); wheel scrolls; clicking the address bar refocuses URL entry.
  - Logs: `[browser] GET url -> 200, N bytes, M lines`, `[browser] css ...`,
    `[browser] script ...`, `[js] ...`, `[net] ...`.
- **Wi-Fi app** - the launcher `WiFi` app (`wifi` command) scans continuously
  while open and lists networks 5 GHz first, 2.4 GHz below with an amber
  `! 2.4GHZ - WARNING: SLOWER` tag. Click a network to connect: open networks
  join immediately, WPA2/WPA3 ask for a password (min 8 chars, masked), and
  WPA2/WPA3 Enterprise ask for username + password (Tab/click switches fields;
  Enter or CONNECT submits, CANCEL closes). The connected network moves to the
  top as a green CONNECTED row and the connection stays active after the app
  closes; reopening shows it connected at the top with a green taskbar accent.
  The radio is a virtual backend with 10 built-in test networks covering 5/2.4
  GHz and open/WPA2/WPA3/enterprise because QEMU and VirtualBox emulate
  Ethernet NICs, not 802.11 hardware; a real card would also need a chipset
  driver and a WPA2/WPA3 supplicant. Logs `[wifi]` lines.
- **App launcher (Windows key / taskbar logo)** - tapping the Windows key
  (press+release with no other modifier/key held) toggles a start menu above
  the taskbar; clicking the `Plasma OS` taskbar wordmark does the same. It has
  a search field (type to filter by app name or keywords; Backspace edits),
  Up/Down/Tab move the selection, Enter launches, Esc closes the launcher
  instead of halting the machine, and clicking a row launches it (clicking
  outside closes). Apps: Terminal, Browser, WiFi, Settings. The launcher
  header has clickable REBOOT and SHUTDOWN buttons. These are graceful: they
  close the launcher and all open apps (running app cleanup hooks), stop the
  background worker/user tasks, sync the read-only VFS, then reset through the
  keyboard controller or power off via ACPI S5. Win+letter combos are consumed
  (they neither type into the focused app nor toggle the launcher); global
  shortcuts (Ctrl+R graceful reboot, Ctrl+D fault test,
  Ctrl+Shift+Alt+Win+J hard power off, Esc halt when the launcher is closed)
  still win over launcher state. Logs `[launcher]` / `[power]` lines.
- **Taskbar shows only open apps, in open order** - there are no permanent
  Terminal/Browser/WiFi shortcuts; a button appears when an app is launched
  (boot starts with Terminal open) and is removed when its window is closed.
  Buttons are laid out left-to-right in the order apps were opened (oldest
  first); reopening a closed app appends it to the right. Clicking a button
  restores a minimized window, brings a visible-but-behind window to the
  front, or is ignored when it is already focused; icons are per app and
  WiFi keeps its green connected accent. Taskbar buttons read the left mouse
  button from PS/2 packet byte 0 bit 0 and the virtio-tablet `EV_KEY`
  `BTN_LEFT` (0x110).
- **Settings app** - clickable rows: Display resolution toggles between
  1920x1080 and 1280x800 (same bochs-dispi mode switch as `mode WxH`, layout
  reflows), Wallpaper cycles four gradients (Midnight, Ocean, Sunset,
  Forest), and an About row. Logs `[settings] resolution -> WxH` and
  `[settings] wallpaper -> <name>`; state lives in the kernel and applies
  live to the desktop.
- **Multi-window manager (Terminal, Browser, WiFi, Settings)** - every app
  has its own window with all three title-bar boxes: minimize (hides it),
  maximize (toggles full screen above the taskbar) and close (hides and
  removes its taskbar button; app state like the browser page and wifi
  connection is kept). All apps can be open at once and layer on each other
  in a z-order; clicking any visible part of a window behind brings it to the
  front. Every window can be dragged independently by its title bar (1:1 with
  the pointer, clamped above the taskbar; maximized windows do not drag;
  console text follows the terminal frame). Logs: `[wm] focus <app>`,
  `[wm] window dropped at X,Y`, `[wm] <app> open/restore/minimize/maximize
  1|0/close/front/ignored`, `[wm] <app> -> front`.
- **Bitmap font: uppercase + lowercase** - the 5x7 glyph table now has all 26
  lowercase letters alongside A-Z, digits and punctuation, with a consistent
  baseline, ascenders, a descender row below the baseline for g/j/p/q/y, and
  fixed punctuation glyphs (period/comma/colon/question mark/exclamation/
  quotes/asterisk at their proper baselines). Window titles, taskbar labels
  and the launcher use mixed case (`Terminal`, `Browser`, `WiFi`,
  `Settings`, `Plasma OS`), and the browser draws the same glyphs.
- **Terminal shell** - the window is a real terminal emulator for the kernel's
  own shell, prompt `plasma> `, with line editing (backspace), a 16-entry
  history (Up/Down arrows recall history and restore the line you were typing)
  and built-ins: `help`, `clear`, `echo`, `uname`, `whoami`, `date`
  (full RTC date + time), `uptime`, `free` (heap), `pwd`, `ls [path]`,
  `cd [path]`, `cat <file>`, `history`, `8ball`, `gtest`, `mode WxH`,
  `poweroff`, `reboot`. Characters are echoed from the keyboard IRQ into the
  console ring; Enter copies the line to the main loop which executes it
  outside the IRQ and prints the next prompt. `ls`/`cd`/`cat` walk the same
  FAT32 / ISO9660 readers the kernel already used at boot (8.3 names on FAT,
  `;1` stripped on ISO, directory paths resolved component by component), and
  `cat` streams through the console scrollback. Shift now produces uppercase
  letters and symbols properly (previously shifted letters came out empty).
  The keyboard IRQ drains every scancode queued in the i8042 output buffer
  (leaving mouse bytes for the poller) so fast typing does not drop keys,
  and the ring 3 demo tasks (`USER TASK EXITED...`) log only to serial - they
  no longer interleave with the prompt on screen.
- **PS/2 init survives a pending keystroke** - typing `plasma` + Enter leaves
  the Enter break code (`0x9C`) in the i8042 output buffer when the kernel
  starts. `mouse_init` used to read that scancode as the controller config
  byte and write it back, which cleared the keyboard IRQ and clock bits and
  killed typing in the kernel. It now flushes the buffer, rejects config
  replies with bit 7 set (break codes are >= 0x80), and forces keyboard IRQ /
  clock / set-1 translation plus mouse IRQ / clock bits unconditionally.
- **gtest** — type `gtest` in the kernel console and it floods the whole screen
  with 1000 distinct colours, one per frame, then puts the desktop back. The
  colours are unique by construction (i * an odd constant, masked to 24 bits is
  a bijection), checked at runtime, and each one is read back from scanout
  memory before the next, so `[gtest] flashed 1000 colours, 1000 unique, scanout
  read back 1000/1000` proves the pixels really reached VRAM.
- **PS/2 mouse** — the 8042 controller is configured for aux IRQ12, the ACKs are
  checked and the 3/4-byte packets (sign bits, 1:1 motion, y inverted,
  IntelliMouse wheel nibble) are assembled into a cursor position that starts
  in the middle of the real screen.
  A move repaints only the two 12x18 cursor squares in scanout, not the whole
  frame, which is what keeps the pointer smooth. Bytes are polled out of port `0x64/0x60`
  from the main loop rather than delivered by IRQ12: the output buffer is shared
  with the keyboard, and a pending mouse byte blocks the keyboard queue, so the
  poll both drains the mouse and unblocks the keyboard.

Still missing: NVMe, a consolidated syscall ABI (three calls, no argument
marshalling), actual work on the APs (they come up, take a stack and run kernel
code, but then spin in `ap_main` — no per-CPU scheduler queue yet), a scheduler
policy beyond plain round robin, writes on the CD (ISO9660 is read-only, so the
writable paths stay the FAT/GPT images), and anything resembling window
management: one terminal window, no dragging, no keyboard focus.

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
