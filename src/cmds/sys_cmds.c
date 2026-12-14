/* PlasmaOS - system commands: help echo uname whoami date free clear
 * history reboot exit. */
#include "plasma.h"

int cmd_help(UINTN argc, CHAR16 **argv)
{
    if (argc > 1) {
        const plasma_cmd *cmd = shell_find_command(argv[1]);

        if (!cmd) {
            con_set_color(EFI_LIGHTRED, EFI_BLACK);
            kprintf("no such command: ");
            con_putw(argv[1]);
            kprintf("\n");
            con_reset_color();
            return 1;
        }
        con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
        kprintf("%s", cmd->name);
        con_reset_color();
        kprintf(" - %s\n", cmd->help);
        kprintf("usage: %s\n", cmd->usage);
        return 0;
    }

    kprintf("PlasmaOS " PLASMA_VERSION " builtin commands\n\n");
    for (UINTN i = 0; i < plasma_cmd_count; i++) {
        con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
        kprintf("%-9s", plasma_cmds[i].name);
        con_reset_color();
        kprintf("%s\n", plasma_cmds[i].help);
    }
    kprintf("\npaths: '/' or '~' is the volume root, '..' walks up, quoting works.\n");
    return 0;
}

int cmd_echo(UINTN argc, CHAR16 **argv)
{
    for (UINTN i = 1; i < argc; i++) {
        if (i > 1) con_putc(' ');
        con_putw(argv[i]);
    }
    kprintf("\n");
    return 0;
}

int cmd_uname(UINTN argc, CHAR16 **argv)
{
    kprintf("PlasmaOS %s x86_64 uefi\n", PLASMA_VERSION);
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("firmware: ");
    con_reset_color();
    con_putw(g.st->FirmwareVendor ? g.st->FirmwareVendor : U16("(unknown)"));
    kprintf(" rev 0x%08x\n", (unsigned int)g.st->FirmwareRevision);
    return 0;
}

int cmd_whoami(UINTN argc, CHAR16 **argv)
{
    kprintf("root\n");
    return 0;
}

int cmd_date(UINTN argc, CHAR16 **argv)
{
    EFI_TIME now;
    EFI_STATUS status;

    status = g.rt->GetTime(&now, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, U16("GetTime"));

    kprintf("%04d-%02d-%02d %02d:%02d:%02d UTC%+03d:%02d\n",
            (int)now.Year, (int)now.Month, (int)now.Day,
            (int)now.Hour, (int)now.Minute, (int)now.Second,
            (int)now.TimeZone / 60, (int)(now.TimeZone % 60) * (now.TimeZone < 0 ? -1 : 1));
    return 0;
}

int cmd_free(UINTN argc, CHAR16 **argv)
{
    EFI_MEMORY_DESCRIPTOR probe;
    UINTN map_size = 0, map_key = 0, desc_size = 0;
    UINT32 desc_version = 0;
    EFI_MEMORY_DESCRIPTOR *map = NULL;
    EFI_STATUS status;
    UINT64 total = 0, available = 0, loader = 0, runtime = 0;

    status = g.bs->GetMemoryMap(&map_size, &probe, &map_key, &desc_size, &desc_version);
    if (status != EFI_BUFFER_TOO_SMALL) return cmd_error(status, U16("GetMemoryMap"));
    if (desc_size == 0) return cmd_error(status, U16("GetMemoryMap"));

    map_size += 4 * desc_size; /* the map can grow while we allocate */
    status = g.bs->AllocatePool(EfiLoaderData, map_size, (void **)&map);
    if (EFI_ERROR(status)) return cmd_error(status, U16("AllocatePool"));

    status = g.bs->GetMemoryMap(&map_size, map, &map_key, &desc_size, &desc_version);
    if (EFI_ERROR(status)) {
        g.bs->FreePool(map);
        return cmd_error(status, U16("GetMemoryMap"));
    }

    for (UINT8 *p = (UINT8 *)map; p < (UINT8 *)map + map_size; p += desc_size) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)p;
        UINT64 bytes = d->NumberOfPages * 4096ULL;

        /* MMIO windows, unusable ranges and the firmware's giant "reserved"
         * descriptor at the top of the address space are not RAM. Anything
         * above 4 GiB only counts when it is conventional memory, which is
         * where firmware puts installed RAM past the memory hole. */
        if (d->Type == EfiMemoryMappedIO ||
            d->Type == EfiMemoryMappedIOPortSpace ||
            d->Type == EfiUnusableMemory ||
            d->Type == EfiPersistentMemory) {
            continue;
        }
        /* The top of real RAM, not the sum: firmware also reports reserved
         * padding (the 256 MB PCI window at 0xE0000000, the 12 GB hole at the
         * top of the address space) that would otherwise inflate the total. */
        if (d->Type != EfiReservedMemoryType &&
            (d->PhysicalStart < 0x100000000ULL || d->Type == EfiConventionalMemory)) {
            UINT64 end = d->PhysicalStart + bytes;
            if (end > total) total = end;
        }
        switch (d->Type) {
        case EfiConventionalMemory:
            available += bytes;
            break;
        case EfiLoaderCode:
        case EfiLoaderData:
        case EfiBootServicesCode:
        case EfiBootServicesData:
            loader += bytes;
            break;
        case EfiRuntimeServicesCode:
        case EfiRuntimeServicesData:
            runtime += bytes;
            break;
        default:
            break;
        }
    }

    kprintf("%20s %8llu MB\n", "total RAM", total / (1024ULL * 1024ULL));
    kprintf("%20s %8llu MB\n", "available", available / (1024ULL * 1024ULL));
    kprintf("%20s %8llu MB\n", "loader / boot", loader / (1024ULL * 1024ULL));
    kprintf("%20s %8llu MB\n", "runtime svcs", runtime / (1024ULL * 1024ULL));

    g.bs->FreePool(map);
    return 0;
}

static const char *mem_type_name(UINT32 type)
{
    static const char *names[] = {
        "reserved", "loader code", "loader data", "boot code", "boot data",
        "rt code", "rt data", "conventional", "unusable", "acpi reclaim",
        "acpi nvs", "mmio", "mmio port", "pal", "persistent"
    };
    return type < 15 ? names[type] : "unknown";
}

int cmd_memmap(UINTN argc, CHAR16 **argv)
{
    EFI_MEMORY_DESCRIPTOR probe;
    UINTN map_size = 0, map_key = 0, desc_size = 0;
    UINT32 desc_version = 0;
    EFI_MEMORY_DESCRIPTOR *map = NULL;
    EFI_STATUS status;

    status = g.bs->GetMemoryMap(&map_size, &probe, &map_key, &desc_size, &desc_version);
    if (status != EFI_BUFFER_TOO_SMALL) return cmd_error(status, U16("GetMemoryMap"));

    map_size += 4 * desc_size;
    status = g.bs->AllocatePool(EfiLoaderData, map_size, (void **)&map);
    if (EFI_ERROR(status)) return cmd_error(status, U16("AllocatePool"));

    status = g.bs->GetMemoryMap(&map_size, map, &map_key, &desc_size, &desc_version);
    if (EFI_ERROR(status)) {
        g.bs->FreePool(map);
        return cmd_error(status, U16("GetMemoryMap"));
    }

    int low_only = (argc > 1 && wstrcmp(argv[1], U16("low")) == 0);

    kprintf("  #  type          start          pages        MB\n");
    UINTN i = 0;
    for (UINT8 *p = (UINT8 *)map; p < (UINT8 *)map + map_size; p += desc_size, i++) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)p;
        if (low_only && d->PhysicalStart >= 0x100000000ULL) continue;
        kprintf("%3llu  %-12s  0x%08llx  %8llu  %8llu\n",
                (UINT64)i, mem_type_name(d->Type), d->PhysicalStart,
                d->NumberOfPages, d->NumberOfPages * 4096ULL / (1024ULL * 1024ULL));
    }

    g.bs->FreePool(map);
    return 0;
}

int cmd_uptime(UINTN argc, CHAR16 **argv)
{
    UINT64 ticks = 0;
    UINT64 seconds, days, rest;

    if (EFI_ERROR(g.bs->GetNextMonotonicCount(&ticks))) return 1;

    seconds = ticks / 10000000ULL;      /* 100 ns units */
    days = seconds / 86400ULL;
    rest = seconds % 86400ULL;

    kprintf("up %llu day(s), %02llu:%02llu:%02llu (since firmware handoff)\n",
            days, rest / 3600ULL, (rest % 3600ULL) / 60ULL, rest % 60ULL);
    return 0;
}

int cmd_sync(UINTN argc, CHAR16 **argv)
{
    int flushed = 0;

    for (int i = 0; i < vfs_count(); i++) {
        const vfs_mount *m = vfs_at(i);

        if (!m || m->kind != VFS_VOLUME || !m->volume) continue;
        ((EFI_FILE_PROTOCOL *)m->volume)->Flush((EFI_FILE_PROTOCOL *)m->volume);
        flushed++;
    }

    kprintf("flushed %d volume(s)\n", flushed);
    return 0;
}

int cmd_clear(UINTN argc, CHAR16 **argv)
{
    con_clear();
    return 0;
}

int cmd_history(UINTN argc, CHAR16 **argv)
{
    shell_history_dump();
    return 0;
}

int cmd_magic8(UINTN argc, CHAR16 **argv)
{
    static const char *answers[] = {
        "It is certain",
        "It is decidedly so",
        "Without a doubt",
        "Yes - definitely",
        "You may rely on it",
        "As I see it, yes",
        "Most likely",
        "Outlook good",
        "Yes",
        "Signs point to yes",
        "Reply hazy, try again",
        "Ask again later",
        "Better not tell you now",
        "Cannot predict now",
        "Concentrate and ask again",
        "Don't count on it",
        "My reply is no",
        "My sources say no",
        "Outlook not so good",
        "Very doubtful"
    };
    EFI_TIME now = {0};
    EFI_STATUS status = g.rt->GetTime(&now, NULL);
    UINT64 seed;
    UINT64 answer;

    if (EFI_ERROR(status)) {
        seed = (UINT64)now.Second + (UINT64)now.Year * 1000ULL;
    } else {
        seed = (UINT64)now.Nanosecond ^
               ((UINT64)now.Second << 32) ^
               ((UINT64)now.Day << 16) ^
               (UINT64)now.Month ^ ((UINT64)now.Year << 40);
    }

    seed ^= seed >> 12;
    seed ^= seed << 25;
    seed ^= seed >> 27;
    answer = seed * 2685821657736338717ULL;

    kprintf("The Magic 8-Ball says: ");
    con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    kprintf("%s\n", answers[answer % 20ULL]);
    con_reset_color();
    return 0;
}

int cmd_reboot(UINTN argc, CHAR16 **argv)
{
    kprintf("cold reset requested...\n");
    con_flush();
    g.rt->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);

    /* ResetSystem either resets or returns an error; never fall through. */
    for (;;) g.bs->Stall(1000000);
    return 0;
}

int cmd_exit(UINTN argc, CHAR16 **argv)
{
    g.exit_requested = 1;
    return 0;
}
