/* PlasmaOS - the contract between the UEFI loader and the kernel.
 *
 * Everything the kernel needs to survive without firmware lives here. The
 * framebuffer is just a physical address, which is why graphics cross the
 * ExitBootServices boundary unharmed.
 */
#ifndef PLASMA_BOOTINFO_H
#define PLASMA_BOOTINFO_H

#include "efi_types.h"

#define BOOT_INFO_MAGIC   0x504C534D   /* "PLSM" */
#define BOOT_INFO_VERSION 1

typedef struct {
    UINT32 magic;              /*  0 */
    UINT32 version;            /*  4 */
    UINT64 stack_top;          /*  8  kernel stack, the entry stub loads this */
    UINT64 fb_base;            /* 16 */
    UINT32 fb_width;           /* 24 */
    UINT32 fb_height;          /* 28 */
    UINT32 fb_stride;          /* 32  pixels per scanline */
    UINT32 fb_bgr;             /* 36  1 = BGRA byte order */
    UINT64 mmap;               /* 40  firmware memory map, still valid */
    UINT64 mmap_size;          /* 48 */
    UINT64 mmap_desc_size;     /* 56 */
    UINT32 mmap_desc_version;  /* 64 */
    UINT32 reserved;           /* 68 */
    UINT64 rsdp;               /* 72  ACPI root table, 0 if absent */
    UINT64 kernel_base;        /* 80 */
    UINT64 kernel_size;        /* 88  including .bss */
} BOOT_INFO;

#endif /* PLASMA_BOOTINFO_H */
