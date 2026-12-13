/* PlasmaOS - file system commands: ls cd pwd cat mkdir rm cp mv touch tree
 * stat df mount. Every failure path reports and returns, never exits. */
#include "plasma.h"

static UINT8 io_buf[4096];
static UINT8 tree_buf[6][2048];

int cmd_usage(const char *usage)
{
    con_set_color(EFI_YELLOW, EFI_BLACK);
    kprintf("usage: %s\n", usage);
    con_reset_color();
    return 1;
}

int cmd_error(EFI_STATUS status, const CHAR16 *what)
{
    con_set_color(EFI_LIGHTRED, EFI_BLACK);
    kprintf("error: ");
    con_reset_color();
    if (what && *what) {
        con_putw(what);
        kprintf(": ");
    }
    kprintf("firmware status 0x%llx\n", (UINT64)status);
    return 1;
}

static void err_msg(const char *msg, const CHAR16 *what)
{
    con_set_color(EFI_LIGHTRED, EFI_BLACK);
    kprintf("error: ");
    con_reset_color();
    if (what && *what) {
        con_putw(what);
        kprintf(": ");
    }
    kprintf("%s\n", msg);
}

static int is_dot(const CHAR16 *n)
{
    return (n[0] == '.' && n[1] == 0) ||
           (n[0] == '.' && n[1] == '.' && n[2] == 0);
}

static int is_dir(const EFI_FILE_INFO *fi)
{
    return (fi->Attribute & EFI_FILE_DIRECTORY) != 0;
}

static void print_name(const EFI_FILE_INFO *fi)
{
    con_set_color(is_dir(fi) ? EFI_LIGHTCYAN : EFI_LIGHTGRAY, EFI_BLACK);
    con_putw(fi->FileName);
    if (is_dir(fi)) con_putc('/');
    con_reset_color();
}

/* ---------------- ls ---------------- */

int cmd_ls(UINTN argc, CHAR16 **argv)
{
    int long_format = 0, show_all = 0;
    UINTN argi = 1;
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *dir = NULL;
    EFI_STATUS status;

    for (; argi < argc; argi++) {
        if (wstrcmp(argv[argi], U16("-l")) == 0) long_format = 1;
        else if (wstrcmp(argv[argi], U16("-a")) == 0) show_all = 1;
        else if (wstrcmp(argv[argi], U16("-la")) == 0 ||
                 wstrcmp(argv[argi], U16("-al")) == 0) { long_format = 1; show_all = 1; }
        else break;
    }

    if (plasma_normalize(argi < argc ? argv[argi] : U16(""), g.cwd, path, PLASMA_MAXPATH))
        return cmd_usage("ls [-l] [-a] [path]");

    status = fs_open_abs(g.root, path, EFI_FILE_MODE_READ, 0, &dir);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    /* A single file argument prints just that name. */
    {
        UINT8 probe[1024];
        UINTN probe_size = sizeof probe;
        EFI_GUID info_id = gEfiFileInfoGuid;
        if (!EFI_ERROR(dir->GetInfo(dir, &info_id, &probe_size, probe)) &&
            !is_dir((EFI_FILE_INFO *)probe)) {
            print_name((EFI_FILE_INFO *)probe);
            kprintf("\n");
            fs_close(dir);
            return 0;
        }
    }

    dir->SetPosition(dir, 0);
    for (;;) {
        UINTN size = sizeof io_buf;
        status = dir->Read(dir, &size, io_buf);
        if (EFI_ERROR(status) || size == 0) break;

        EFI_FILE_INFO *fi = (EFI_FILE_INFO *)io_buf;
        if (!show_all && is_dot(fi->FileName)) continue;

        if (long_format) {
            kprintf("%c %10llu  ", is_dir(fi) ? 'd' : '-', fi->FileSize);
            print_name(fi);
            kprintf("\n");
        } else {
            print_name(fi);
            kprintf("  ");
        }
    }

    if (!long_format) kprintf("\n");
    fs_close(dir);
    return 0;
}

/* ---------------- cd / pwd ---------------- */

int cmd_cd(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *dir = NULL;
    UINT8 info_buf[1024];
    UINTN info_size = sizeof info_buf;
    EFI_GUID info_id = gEfiFileInfoGuid;
    EFI_STATUS status;

    if (plasma_normalize(argc > 1 ? argv[1] : U16("~"), g.cwd, path, PLASMA_MAXPATH))
        return cmd_usage("cd [path]");

    status = fs_open_abs(g.root, path, EFI_FILE_MODE_READ, 0, &dir);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    status = dir->GetInfo(dir, &info_id, &info_size, info_buf);
    if (EFI_ERROR(status)) {
        fs_close(dir);
        return cmd_error(status, path);
    }
    if (!is_dir((EFI_FILE_INFO *)info_buf)) {
        fs_close(dir);
        err_msg("not a directory", path);
        return 1;
    }

    fs_close(dir);
    wstrncpy(g.cwd, path, PLASMA_MAXPATH);
    return 0;
}

int cmd_pwd(UINTN argc, CHAR16 **argv)
{
    con_putw(g.cwd);
    kprintf("\n");
    return 0;
}

/* ---------------- cat ---------------- */

int cmd_cat(UINTN argc, CHAR16 **argv)
{
    if (argc < 2) return cmd_usage("cat file...");

    for (UINTN i = 1; i < argc; i++) {
        CHAR16 path[PLASMA_MAXPATH];
        EFI_FILE_PROTOCOL *f = NULL;
        EFI_STATUS status;
        int last = '\n';
        int any = 0;

        if (plasma_normalize(argv[i], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("cat file...");

        status = fs_open_abs(g.root, path, EFI_FILE_MODE_READ, 0, &f);
        if (EFI_ERROR(status)) return cmd_error(status, path);

        for (;;) {
            UINTN size = sizeof io_buf;
            status = f->Read(f, &size, io_buf);
            if (EFI_ERROR(status)) break;
            if (size == 0) break;
            for (UINTN k = 0; k < size; k++) {
                CHAR16 c = (CHAR16)(io_buf[k] == '\n' ? '\n' : (UINT8)io_buf[k]);
                if (c == '\t') {
                    con_putc(' ');
                    con_putc(' ');
                    con_putc(' ');
                    con_putc(' ');
                } else {
                    con_putc(c);
                }
                last = (int)io_buf[k];
                any = 1;
            }
        }
        fs_close(f);
        if (EFI_ERROR(status)) return cmd_error(status, path);
        if (any && last != '\n') con_putc('\n');
    }
    return 0;
}

/* ---------------- mkdir / touch / rm / cp / mv ---------------- */

int cmd_mkdir(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *dir = NULL;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("mkdir dir");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("mkdir dir");

    status = fs_open_abs(g.root, path,
                         EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                         EFI_FILE_DIRECTORY, &dir);
    if (EFI_ERROR(status)) return cmd_error(status, path);
    fs_close(dir);
    return 0;
}

int cmd_touch(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("touch file");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("touch file");

    status = fs_open_abs(g.root, path,
                         EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                         0, &f);
    if (EFI_ERROR(status)) return cmd_error(status, path);
    f->Flush(f);
    fs_close(f);
    return 0;
}

int cmd_rm(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("rm path");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("rm path");

    status = fs_open_abs(g.root, path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &f);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    status = f->Delete(f);
    fs_close(f);
    if (EFI_ERROR(status)) {
        err_msg("cannot delete (directory not empty?)", path);
        return 1;
    }
    return 0;
}

static int copy_file(const CHAR16 *src, const CHAR16 *dst)
{
    EFI_FILE_PROTOCOL *in = NULL, *out = NULL;
    EFI_STATUS status;

    status = fs_open_abs(g.root, src, EFI_FILE_MODE_READ, 0, &in);
    if (EFI_ERROR(status)) return cmd_error(status, src);

    status = fs_open_abs(g.root, dst,
                         EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                         0, &out);
    if (EFI_ERROR(status)) {
        fs_close(in);
        return cmd_error(status, dst);
    }

    for (;;) {
        UINTN size = sizeof io_buf;
        UINTN written;

        status = in->Read(in, &size, io_buf);
        if (EFI_ERROR(status) || size == 0) break;

        written = size;
        status = out->Write(out, &written, io_buf);
        if (EFI_ERROR(status) || written != size) break;
    }

    out->Flush(out);
    fs_close(in);
    fs_close(out);

    if (EFI_ERROR(status)) return cmd_error(status, dst);
    return 0;
}

int cmd_cp(UINTN argc, CHAR16 **argv)
{
    CHAR16 src[PLASMA_MAXPATH], dst[PLASMA_MAXPATH];

    if (argc < 3) return cmd_usage("cp src dst");
    if (plasma_normalize(argv[1], g.cwd, src, PLASMA_MAXPATH)) return cmd_usage("cp src dst");
    if (plasma_normalize(argv[2], g.cwd, dst, PLASMA_MAXPATH)) return cmd_usage("cp src dst");
    return copy_file(src, dst);
}

int cmd_mv(UINTN argc, CHAR16 **argv)
{
    CHAR16 src[PLASMA_MAXPATH], dst[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS status;

    if (argc < 3) return cmd_usage("mv src dst");
    if (plasma_normalize(argv[1], g.cwd, src, PLASMA_MAXPATH)) return cmd_usage("mv src dst");
    if (plasma_normalize(argv[2], g.cwd, dst, PLASMA_MAXPATH)) return cmd_usage("mv src dst");

    if (copy_file(src, dst)) return 1;

    status = fs_open_abs(g.root, src, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &f);
    if (EFI_ERROR(status)) return cmd_error(status, src);
    status = f->Delete(f);
    fs_close(f);
    if (EFI_ERROR(status)) return cmd_error(status, src);
    return 0;
}

/* ---------------- tree ---------------- */

static void tree_dir(const CHAR16 *path, int level, int maxdepth)
{
    EFI_FILE_PROTOCOL *dir = NULL;
    UINT8 *buf;
    EFI_STATUS status;

    if (level >= 6) return;
    if (EFI_ERROR(fs_open_abs(g.root, path, EFI_FILE_MODE_READ, 0, &dir))) return;

    buf = tree_buf[level];
    dir->SetPosition(dir, 0);

    for (;;) {
        UINTN size = 2048;
        status = dir->Read(dir, &size, buf);
        if (EFI_ERROR(status) || size == 0) break;

        EFI_FILE_INFO *fi = (EFI_FILE_INFO *)buf;
        if (is_dot(fi->FileName)) continue;

        for (int i = 0; i < level; i++) kprintf("  ");
        print_name(fi);
        kprintf("\n");

        if (is_dir(fi) && level + 1 < maxdepth) {
            CHAR16 child[PLASMA_MAXPATH];
            if (plasma_normalize(fi->FileName, path, child, PLASMA_MAXPATH) == 0)
                tree_dir(child, level + 1, maxdepth);
        }
    }

    fs_close(dir);
}

int cmd_tree(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    int maxdepth = 3;
    const CHAR16 *arg = NULL;

    if (argc > 1) arg = argv[1];
    if (argc > 2) {
        /* tiny atoi for the depth argument */
        int v = 0;
        const CHAR16 *p = argv[2];
        while (*p >= '0' && *p <= '9') { v = v * 10 + (int)(*p - '0'); p++; }
        if (v > 0) maxdepth = v > 6 ? 6 : v;
    }

    if (plasma_normalize(arg ? arg : U16(""), g.cwd, path, PLASMA_MAXPATH))
        return cmd_usage("tree [path] [depth]");

    con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
    con_putw(path);
    con_reset_color();
    kprintf("\n");
    tree_dir(path, 1, maxdepth);
    return 0;
}

/* ---------------- stat ---------------- */

int cmd_stat(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *f = NULL;
    UINT8 info_buf[1024];
    UINTN info_size = sizeof info_buf;
    EFI_GUID info_id = gEfiFileInfoGuid;
    EFI_FILE_INFO *fi = (EFI_FILE_INFO *)info_buf;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("stat path");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("stat path");

    status = fs_open_abs(g.root, path, EFI_FILE_MODE_READ, 0, &f);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    status = f->GetInfo(f, &info_id, &info_size, info_buf);
    if (EFI_ERROR(status)) {
        fs_close(f);
        return cmd_error(status, path);
    }

    kprintf("  file: ");
    con_putw(fi->FileName);
    kprintf("\n");
    kprintf("  type: %s\n", is_dir(fi) ? "directory" : "regular file");
    kprintf("  size: %llu bytes\n", fi->FileSize);
    kprintf("   mod: %04d-%02d-%02d %02d:%02d:%02d\n",
            (int)fi->ModificationTime.Year, (int)fi->ModificationTime.Month,
            (int)fi->ModificationTime.Day, (int)fi->ModificationTime.Hour,
            (int)fi->ModificationTime.Minute, (int)fi->ModificationTime.Second);
    kprintf(" attrs:");
    if (fi->Attribute & EFI_FILE_DIRECTORY) kprintf(" dir");
    if (fi->Attribute & EFI_FILE_READ_ONLY) kprintf(" readonly");
    if (fi->Attribute & EFI_FILE_HIDDEN) kprintf(" hidden");
    if (fi->Attribute & EFI_FILE_SYSTEM) kprintf(" system");
    if (fi->Attribute & EFI_FILE_ARCHIVE) kprintf(" archive");
    kprintf("\n");

    fs_close(f);
    return 0;
}

/* ---------------- df / mount ---------------- */

static int list_volumes(int with_space)
{
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    EFI_STATUS status;

    status = g.bs->LocateHandleBuffer(ByProtocol, (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                      NULL, &count, &handles);
    if (EFI_ERROR(status)) return cmd_error(status, U16("LocateHandleBuffer"));

    for (UINTN i = 0; i < count; i++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *sfs = NULL;
        EFI_FILE_PROTOCOL *volroot = NULL;
        UINT8 info_buf[512];
        UINTN info_size = sizeof info_buf;
        EFI_GUID info_id = gEfiFileSystemInfoGuid;
        EFI_FILE_SYSTEM_INFO *info = (EFI_FILE_SYSTEM_INFO *)info_buf;
        int boot = (handles[i] == g.boot_device);

        if (EFI_ERROR(g.bs->HandleProtocol(handles[i],
                                           (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                           (void **)&sfs))) continue;
        if (EFI_ERROR(sfs->OpenVolume(sfs, &volroot))) continue;

        if (boot) {
            con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
            kprintf("*");
            con_reset_color();
        } else {
            kprintf(" ");
        }
        kprintf(" fs%llu: ", (UINT64)i);

        if (EFI_ERROR(volroot->GetInfo(volroot, &info_id, &info_size, info_buf))) {
            kprintf("(no volume info)\n");
        } else {
            if (info->VolumeLabel[0]) {
                con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
                con_putw(info->VolumeLabel);
                con_reset_color();
            } else {
                kprintf("(no label)");
            }
            if (with_space) {
                kprintf("  %llu MB free of %llu MB",
                        info->FreeSpace / (1024ULL * 1024ULL),
                        info->VolumeSize / (1024ULL * 1024ULL));
            }
            kprintf("\n");
        }

        volroot->Close(volroot);
    }

    g.bs->FreePool(handles);
    return 0;
}

int cmd_df(UINTN argc, CHAR16 **argv)
{
    return list_volumes(1);
}

int cmd_mount(UINTN argc, CHAR16 **argv)
{
    return list_volumes(0);
}
