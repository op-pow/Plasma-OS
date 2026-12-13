/* PlasmaOS - x86_64 UEFI application entry point. */
#include "plasma.h"

static void banner(void)
{
    con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    kprintf("PlasmaOS " PLASMA_VERSION " - UEFI shell\n");
    con_reset_color();
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("x86_64 PE32+ EFI application, built from scratch\n");
    con_reset_color();
    kprintf("type 'help' for the command list, 'exit' to return to firmware\n");
    kprintf("\n");
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    EFI_STATUS status;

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
    wstrcpy(g.cwd, U16("\\"));

    /* We are a shell, not a boot timeout: never let the watchdog fire. */
    g.bs->SetWatchdogTimer(0, 0, 0, NULL);

    if (!g.out || !g.in) return EFI_UNSUPPORTED;

    con_clear();
    g.out->EnableCursor(g.out, TRUE);
    banner();

    status = fs_open_boot_root(image, &g.root);
    if (EFI_ERROR(status)) {
        con_set_color(EFI_LIGHTRED, EFI_BLACK);
        kprintf("fatal: cannot open the boot volume (0x%llx)\n", (UINT64)status);
        con_reset_color();
        con_flush();
        return status;
    }

    shell_run();

    con_flush();
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("[plasma] bye\n");
    con_reset_color();
    con_flush();

    return EFI_SUCCESS;
}
