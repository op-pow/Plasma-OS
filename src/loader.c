/* PlasmaOS - the loader: collect a BOOT_INFO, leave UEFI, jump to our kernel.
 *
 * This is the one-way door. After ExitBootServices succeeds, every firmware
 * service is illegal, so this file must not call one again. The kernel image was
 * linked at KERNEL_BASE and is copied there before we go.
 */
#include "plasma.h"
#include "bootinfo.h"

extern const unsigned char plasma_kernel_blob[];
extern const unsigned long plasma_kernel_blob_size;
extern const unsigned long plasma_kernel_total_size;

#define KERNEL_BASE 0x01000000ULL   /* preferred; the image is position independent */
#define STACK_SIZE  (64 * 1024)

/* 8868E871-E4F1-11D3-BC22-0080C73C8881 = ACPI 2.0+ RSDP */
static const EFI_GUID acpi20_guid = {
    0x8868E871, 0xE4F1, 0x11D3,
    { 0xBC, 0x22, 0x00, 0x80, 0xC7, 0x3C, 0x88, 0x81 }
};

typedef struct {
    EFI_GUID VendorGuid;
    void    *VendorTable;
} CONFIG_ENTRY;

static UINT64 find_rsdp(void)
{
    CONFIG_ENTRY *table = (CONFIG_ENTRY *)g.st->ConfigurationTable;

    if (!table) return 0;
    for (UINTN i = 0; i < g.st->NumberOfTableEntries; i++) {
        if (!memcmp(&table[i].VendorGuid, &acpi20_guid, sizeof(EFI_GUID)))
            return (UINT64)(UINTN)table[i].VendorTable;
    }
    return 0;
}

int cmd_boot(UINTN argc, CHAR16 **argv)
{
    UINTN pages = ((UINTN)plasma_kernel_total_size + 4095) / 4096;
    UINT64 base = KERNEL_BASE;
    UINT8 *stack = NULL, *mmap = NULL;
    BOOT_INFO *bi = NULL;
    UINTN mmap_size = 0, map_key = 0, desc_size = 0;
    UINT32 desc_version = 0;
    EFI_STATUS status;

    if (!gfx_init()) {
        con_set_color(EFI_LIGHTRED, EFI_BLACK);
        kprintf("no framebuffer to hand over\n");
        con_reset_color();
        return 1;
    }
    /* No mode is forced here: the firmware already put the card in the
     * attached monitor's preferred mode, and the kernel reads the size out of
     * BOOT_INFO and sets that mode itself. Forcing a constant here is what
     * made the resolution a constant in the first place. */

    kprintf("\ntaking the machine over:\n");
    kprintf("  kernel      %lu bytes (%lu with .bss)\n",
            plasma_kernel_blob_size, plasma_kernel_total_size);

    /* The kernel is position independent (base 0, RIP-relative), so firmware can
     * hand us any free range. We try the usual low spot first, then wherever. */
    status = g.bs->AllocatePages(AllocateAddress, EfiLoaderData, pages,
                                 (EFI_PHYSICAL_ADDRESS *)&base);
    if (EFI_ERROR(status)) {
        base = 0;
        status = g.bs->AllocatePages(AllocateAnyPages, EfiLoaderData, pages,
                                     (EFI_PHYSICAL_ADDRESS *)&base);
    }
    if (EFI_ERROR(status) || !base) {
        con_set_color(EFI_LIGHTRED, EFI_BLACK);
        kprintf("cannot reserve %lu pages for the kernel (0x%llx)\n",
                (UINT64)pages, (UINT64)status);
        con_reset_color();
        return 1;
    }

    for (UINTN i = 0; i < (UINTN)plasma_kernel_total_size; i++) ((UINT8 *)(UINTN)base)[i] = 0;
    for (UINTN i = 0; i < (UINTN)plasma_kernel_blob_size; i++)
        ((UINT8 *)(UINTN)base)[i] = plasma_kernel_blob[i];
    kprintf("  loaded at   0x%llx\n", base);

    status = g.bs->AllocatePool(EfiLoaderData, STACK_SIZE, (void **)&stack);
    if (EFI_ERROR(status)) return cmd_error(status, U16("kernel stack"));
    kprintf("  stack       %lu KiB at %p\n", (UINT64)(STACK_SIZE / 1024), stack);

    status = g.bs->AllocatePool(EfiLoaderData, sizeof(BOOT_INFO), (void **)&bi);
    if (EFI_ERROR(status)) return cmd_error(status, U16("boot info"));

    mmap_size = 0;
    g.bs->GetMemoryMap(&mmap_size, NULL, &map_key, &desc_size, &desc_version);
    mmap_size += 8 * desc_size;
    status = g.bs->AllocatePool(EfiLoaderData, mmap_size, (void **)&mmap);
    if (EFI_ERROR(status)) return cmd_error(status, U16("memory map"));

    bi->magic = BOOT_INFO_MAGIC;
    bi->version = BOOT_INFO_VERSION;
    bi->stack_top = ((UINT64)(UINTN)stack + STACK_SIZE) & ~0xFULL;
    bi->fb_base = (UINT64)(UINTN)gfx.base;
    bi->fb_width = gfx.width;
    bi->fb_height = gfx.height;
    bi->fb_stride = gfx.stride;
    bi->fb_bgr = (UINT32)(gfx.bgr ? 1 : 0);
    bi->mmap = (UINT64)(UINTN)mmap;
    bi->mmap_size = mmap_size;
    bi->mmap_desc_size = desc_size;
    bi->mmap_desc_version = desc_version;
    bi->rsdp = find_rsdp();
    bi->kernel_base = base;
    bi->kernel_size = plasma_kernel_total_size;

    kprintf("  framebuffer %llux%llu at 0x%llx\n",
            (UINT64)gfx.width, (UINT64)gfx.height, (UINT64)(UINTN)gfx.base);
    kprintf("  rsdp        0x%llx\n", bi->rsdp);
    kprintf("\nleaving UEFI now - firmware services end here\n");

    for (int attempt = 0; attempt < 8; attempt++) {
        status = g.bs->GetMemoryMap(&mmap_size, (EFI_MEMORY_DESCRIPTOR *)mmap,
                                    &map_key, &desc_size, &desc_version);
        if (EFI_ERROR(status)) break;

        bi->mmap_size = mmap_size;
        bi->mmap_desc_size = desc_size;
        bi->mmap_desc_version = desc_version;

        status = g.bs->ExitBootServices(g.image, map_key);
        if (!EFI_ERROR(status)) break;
    }

    if (EFI_ERROR(status)) {
        con_set_color(EFI_LIGHTRED, EFI_BLACK);
        kprintf("ExitBootServices failed: 0x%llx\n", (UINT64)status);
        con_reset_color();
        return 1;
    }

    /* ---- from here on there is no firmware. only our kernel. ---- */
    ((void (*)(void *))(UINTN)base)(bi);

    for (;;) { }        /* the kernel never returns */
    return 0;
}
