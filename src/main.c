/* PlasmaOS - x86_64 UEFI application entry point. */
#include "plasma.h"

/* Volume label of the boot volume, sanitized into a path-safe name. */
static void boot_volume_name(CHAR16 *out, UINTN cap)
{
    UINT8 buf[512];
    UINTN size = sizeof buf;
    EFI_GUID info_id = gEfiFileSystemInfoGuid;
    EFI_FILE_SYSTEM_INFO *info = (EFI_FILE_SYSTEM_INFO *)buf;

    out[0] = 0;
    if (g.root && !EFI_ERROR(g.root->GetInfo(g.root, &info_id, &size, buf))) {
        if (vfs_sanitize_name(info->VolumeLabel, out, cap) > 0) return;
    }
    wstrncpy(out, U16("boot"), cap);
}

static void banner(void)
{
    con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    kprintf("PlasmaOS " PLASMA_VERSION " - UEFI shell\n");
    con_reset_color();
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("x86_64 PE32+ EFI application, built from scratch\n");
    con_reset_color();

    kprintf("  /       virtual root\n");
    kprintf("  /boot   ");
    con_putw(vfs_at(1) ? vfs_at(1)->name : U16("boot"));
    kprintf(" (firmware volume)\n");
    kprintf("  /mnt    attach other volumes with 'mount fsN'\n\n");
    kprintf("type 'help' for the command list, 'exit' to return to firmware\n\n");
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    EFI_STATUS status;
    CHAR16 boot_name[VFS_NAME_MAX];

    g.image = image;
    g.st = st;
    g.bs = st->BootServices;
    g.rt = st->RuntimeServices;
    g.out = st->ConOut;
    g.in = st->ConIn;
    g.root = NULL;
    g.boot_device = NULL;
    g.exit_requested = 0;
    g.last_status = 0;

    vfs_reset();
    wstrcpy(g.cwd, U16("/"));

    /* We are a shell, not a boot timeout: never let the watchdog fire. */
    g.bs->SetWatchdogTimer(0, 0, 0, NULL);

    if (!g.out || !g.in) return EFI_UNSUPPORTED;

    con_clear();
    g.out->EnableCursor(g.out, TRUE);

    status = fs_open_boot_root(image, &g.root);
    if (EFI_ERROR(status)) {
        con_set_color(EFI_LIGHTRED, EFI_BLACK);
        kprintf("fatal: cannot open the boot volume (0x%llx)\n", (UINT64)status);
        con_reset_color();
        con_flush();
        return status;
    }

    /* Automount: "/" and "/mnt" are virtual mount holders, /boot is the volume
     * the shell was loaded from. Everything else is attached by the user. */
    vfs_add(U16("/"), U16("root"), NULL, NULL, VFS_PSEUDO);
    boot_volume_name(boot_name, VFS_NAME_MAX);
    vfs_add(U16("/boot"), boot_name, g.root, g.boot_device, VFS_VOLUME);
    vfs_add(U16("/mnt"), U16("mnt"), NULL, NULL, VFS_PSEUDO);

    banner();
    con_flush();

    shell_run();

    con_flush();
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("[plasma] bye\n");
    con_reset_color();
    con_flush();

    return EFI_SUCCESS;
}
