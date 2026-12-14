/* PlasmaOS - filesystem commands over the mount table.
 * Paths are Unix style: "/" is the system root (a virtual directory holding
 * mount points), "/boot" is the firmware volume the shell booted from, and
 * other volumes get mounted under "/mnt". */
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
    if (status == EFI_NOT_FOUND) {
        kprintf("no such file or directory\n");
    } else if (status == EFI_ACCESS_DENIED) {
        kprintf("permission denied\n");
    } else if (status == EFI_VOLUME_FULL) {
        kprintf("no space left on device\n");
    } else if (status == EFI_WRITE_PROTECTED) {
        kprintf("read-only file system\n");
    } else {
        kprintf("firmware status 0x%llx\n", (UINT64)status);
    }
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

static void pad_w(const CHAR16 *s, UINTN width)
{
    UINTN len = wstrlen(s);

    con_putw(s);
    while (len++ < width) con_putc(' ');
}

static void path_join(const CHAR16 *dir, const CHAR16 *name, CHAR16 *out, UINTN cap)
{
    UINTN o = 0;

    for (UINTN i = 0; dir[i] && o + 1 < cap; i++) out[o++] = dir[i];
    if (o > 0 && out[o - 1] != '/' && o + 1 < cap) out[o++] = '/';
    for (UINTN i = 0; name[i] && o + 1 < cap; i++) out[o++] = name[i];
    out[o] = 0;
}

/* Direct children of a pseudo directory: mount points and pseudo dirs. */
static void print_mount_children(const CHAR16 *path)
{
    for (int i = 0; i < vfs_count(); i++) {
        const vfs_mount *m = vfs_at(i);
        CHAR16 parent[PLASMA_MAXPATH];

        if (!m || wstrcmp(m->mountpoint, path) == 0) continue;
        vfs_dirname(m->mountpoint, parent, PLASMA_MAXPATH);
        if (wstrcmp(parent, path) != 0) continue;

        con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
        con_putw(vfs_basename(m->mountpoint));
        con_putc('/');
        con_reset_color();
        kprintf("  ");
    }
    kprintf("\n");
}

static const vfs_mount *mount_for_device(void *device)
{
    for (int i = 0; i < vfs_count(); i++) {
        const vfs_mount *m = vfs_at(i);
        if (m && m->device == device) return m;
    }
    return NULL;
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

    if (vfs_pseudo_index(path, NULL)) {
        print_mount_children(path);
        return 0;
    }

    status = vfs_open(path, EFI_FILE_MODE_READ, 0, &dir, NULL);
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
            vfs_close_file(dir);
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
    vfs_close_file(dir);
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

    if (argc > 1 && wstrcmp(argv[1], U16("-")) == 0) {
        CHAR16 target[PLASMA_MAXPATH];

        wstrncpy(target, g.prev_cwd[0] ? g.prev_cwd : U16("/"), PLASMA_MAXPATH);
        wstrncpy(g.prev_cwd, g.cwd, PLASMA_MAXPATH);
        wstrncpy(g.cwd, target, PLASMA_MAXPATH);
        con_putw(g.cwd);
        kprintf("\n");
        return 0;
    }

    if (plasma_normalize(argc > 1 ? argv[1] : U16("~"), g.cwd, path, PLASMA_MAXPATH))
        return cmd_usage("cd [path]");

    if (vfs_pseudo_index(path, NULL)) {
        wstrncpy(g.prev_cwd, g.cwd, PLASMA_MAXPATH);
        wstrncpy(g.cwd, path, PLASMA_MAXPATH);
        return 0;
    }

    status = vfs_open(path, EFI_FILE_MODE_READ, 0, &dir, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    status = dir->GetInfo(dir, &info_id, &info_size, info_buf);
    if (EFI_ERROR(status)) {
        vfs_close_file(dir);
        return cmd_error(status, path);
    }
    if (!is_dir((EFI_FILE_INFO *)info_buf)) {
        vfs_close_file(dir);
        err_msg("not a directory", path);
        return 1;
    }

    vfs_close_file(dir);
    wstrncpy(g.prev_cwd, g.cwd, PLASMA_MAXPATH);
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

        if (vfs_pseudo_index(path, NULL)) {
            err_msg("is a virtual directory", path);
            return 1;
        }

        status = vfs_open(path, EFI_FILE_MODE_READ, 0, &f, NULL);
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
        vfs_close_file(f);
        if (EFI_ERROR(status)) return cmd_error(status, path);
        if (any && last != '\n') con_putc('\n');
    }
    return 0;
}

/* ---------------- mkdir / touch / rm / cp / mv ---------------- */

/* Writes never land on the virtual root; say so plainly instead of leaking a
 * firmware status. Returns nonzero when the write must be refused. */
static int refuse_virtual_write(const CHAR16 *path)
{
    if (vfs_pseudo_index(path, NULL)) {
        err_msg("read-only virtual directory", path);
        return 1;
    }
    return 0;
}

int cmd_mkdir(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *dir = NULL;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("mkdir dir");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("mkdir dir");
    if (refuse_virtual_write(path)) return 1;

    status = vfs_open(path,
                      EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                      EFI_FILE_DIRECTORY, &dir, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, path);
    vfs_close_file(dir);
    return 0;
}

int cmd_touch(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("touch file");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("touch file");
    if (refuse_virtual_write(path)) return 1;

    status = vfs_open(path,
                      EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                      0, &f, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, path);
    f->Flush(f);
    vfs_close_file(f);
    return 0;
}

int cmd_rm(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("rm path");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("rm path");
    if (refuse_virtual_write(path)) return 1;

    status = vfs_open(path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &f, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    status = f->Delete(f);
    if (EFI_ERROR(status)) {
        vfs_close_file(f);
        err_msg("cannot delete (directory not empty?)", path);
        return 1;
    }
    /* Delete() closes the handle itself - closing it again would touch a
     * freed object and hang the shell. */
    return 0;
}

int cmd_rmdir(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *f = NULL;
    UINT8 info_buf[1024];
    UINTN info_size = sizeof info_buf;
    EFI_GUID info_id = gEfiFileInfoGuid;
    EFI_STATUS status;

    if (argc < 2) return cmd_usage("rmdir dir");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("rmdir dir");
    if (refuse_virtual_write(path)) return 1;

    status = vfs_open(path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &f, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    status = f->GetInfo(f, &info_id, &info_size, info_buf);
    if (EFI_ERROR(status) || !is_dir((EFI_FILE_INFO *)info_buf)) {
        vfs_close_file(f);
        err_msg("not a directory", path);
        return 1;
    }

    status = f->Delete(f);
    if (EFI_ERROR(status)) {
        vfs_close_file(f);
        err_msg("directory not empty", path);
        return 1;
    }
    /* Delete() already closed the handle. */
    return 0;
}

static int copy_file(const CHAR16 *src, const CHAR16 *dst)
{
    EFI_FILE_PROTOCOL *in = NULL, *out = NULL;
    EFI_STATUS status;

    status = vfs_open(src, EFI_FILE_MODE_READ, 0, &in, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, src);

    status = vfs_open(dst,
                      EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                      0, &out, NULL);
    if (EFI_ERROR(status)) {
        vfs_close_file(in);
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
    vfs_close_file(in);
    vfs_close_file(out);

    if (EFI_ERROR(status)) return cmd_error(status, dst);
    return 0;
}

int cmd_cp(UINTN argc, CHAR16 **argv)
{
    CHAR16 src[PLASMA_MAXPATH], dst[PLASMA_MAXPATH];

    if (argc < 3) return cmd_usage("cp src dst");
    if (plasma_normalize(argv[1], g.cwd, src, PLASMA_MAXPATH)) return cmd_usage("cp src dst");
    if (plasma_normalize(argv[2], g.cwd, dst, PLASMA_MAXPATH)) return cmd_usage("cp src dst");
    if (refuse_virtual_write(dst)) return 1;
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
    if (refuse_virtual_write(dst) || refuse_virtual_write(src)) return 1;

    if (copy_file(src, dst)) return 1;

    status = vfs_open(src, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &f, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, src);
    status = f->Delete(f);
    if (EFI_ERROR(status)) {
        vfs_close_file(f);
        return cmd_error(status, src);
    }
    return 0;   /* Delete() closed the source handle */
}

/* ---------------- tree ---------------- */

static void tree_dir(const CHAR16 *path, int level, int maxdepth)
{
    EFI_FILE_PROTOCOL *dir = NULL;
    UINT8 *buf;
    EFI_STATUS status;

    if (level >= 6) return;
    if (EFI_ERROR(vfs_open(path, EFI_FILE_MODE_READ, 0, &dir, NULL))) return;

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

    vfs_close_file(dir);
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

    if (vfs_pseudo_index(path, NULL)) {
        print_mount_children(path);
        return 0;
    }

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
    int pseudo = 0;

    if (argc < 2) return cmd_usage("stat path");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("stat path");

    pseudo = vfs_pseudo_index(path, NULL);
    if (pseudo) {
        kprintf("  file: ");
        con_putw(path);
        kprintf("\n  type: virtual directory (mount points)\n");
        kprintf("  size: 0 bytes\n");
        return 0;
    }

    status = vfs_open(path, EFI_FILE_MODE_READ, 0, &f, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    status = f->GetInfo(f, &info_id, &info_size, info_buf);
    if (EFI_ERROR(status)) {
        vfs_close_file(f);
        return cmd_error(status, path);
    }

    kprintf("  file: ");
    con_putw(path);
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

    vfs_close_file(f);
    return 0;
}

/* ---------------- df / mount / umount / lsvol ---------------- */

static int volume_info(EFI_FILE_PROTOCOL *root, EFI_FILE_SYSTEM_INFO *info, UINT8 *buf, UINTN cap)
{
    UINTN size = cap;
    EFI_GUID info_id = gEfiFileSystemInfoGuid;

    if (!root) return -1;
    if (EFI_ERROR(root->GetInfo(root, &info_id, &size, buf))) return -1;
    return 0;
}

int cmd_df(UINTN argc, CHAR16 **argv)
{
    int shown = 0;

    kprintf("mountpoint       label           free / total\n");
    for (int i = 0; i < vfs_count(); i++) {
        const vfs_mount *m = vfs_at(i);
        UINT8 buf[512];
        EFI_FILE_SYSTEM_INFO *info = (EFI_FILE_SYSTEM_INFO *)buf;

        if (!m || m->kind != VFS_VOLUME) continue;

        pad_w(m->mountpoint, 17);
        if (volume_info((EFI_FILE_PROTOCOL *)m->volume, info, buf, sizeof buf) == 0) {
            pad_w(info->VolumeLabel[0] ? info->VolumeLabel : m->name, 16);
            kprintf("%llu MB / %llu MB\n",
                    info->FreeSpace / (1024ULL * 1024ULL),
                    info->VolumeSize / (1024ULL * 1024ULL));
        } else {
            pad_w(m->name, 16);
            kprintf("(no volume info)\n");
        }
        shown++;
    }

    if (!shown) kprintf("(nothing mounted)\n");
    return 0;
}

int cmd_lsvol(UINTN argc, CHAR16 **argv)
{
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    EFI_STATUS status;

    status = g.bs->LocateHandleBuffer(ByProtocol, (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                      NULL, &count, &handles);
    if (EFI_ERROR(status)) return cmd_error(status, U16("LocateHandleBuffer"));

    kprintf("volume  label           size      mounted at\n");
    for (UINTN i = 0; i < count; i++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *sfs = NULL;
        EFI_FILE_PROTOCOL *volroot = NULL;
        UINT8 buf[512];
        EFI_FILE_SYSTEM_INFO *info = (EFI_FILE_SYSTEM_INFO *)buf;
        const vfs_mount *mounted;

        if (EFI_ERROR(g.bs->HandleProtocol(handles[i],
                                           (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                           (void **)&sfs))) continue;
        if (EFI_ERROR(sfs->OpenVolume(sfs, &volroot))) continue;

        kprintf("fs%llu    ", (UINT64)i);
        if (volume_info(volroot, info, buf, sizeof buf) == 0) {
            pad_w(info->VolumeLabel[0] ? info->VolumeLabel : U16("(none)"), 16);
            kprintf("%5llu MB  ", info->VolumeSize / (1024ULL * 1024ULL));
        } else {
            pad_w(U16("(none)"), 16);
            kprintf("    ? MB  ");
        }

        mounted = mount_for_device(handles[i]);
        if (mounted) {
            con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
            con_putw(mounted->mountpoint);
            con_reset_color();
        } else {
            con_set_color(EFI_DARKGRAY, EFI_BLACK);
            kprintf("-");
            con_reset_color();
        }
        kprintf("\n");

        volroot->Close(volroot);
    }

    g.bs->FreePool(handles);
    return 0;
}

static int list_mounts(void)
{
    kprintf("mountpoint       source      type\n");
    for (int i = 0; i < vfs_count(); i++) {
        const vfs_mount *m = vfs_at(i);

        if (!m) continue;
        pad_w(m->mountpoint, 17);
        pad_w(m->name, 12);
        if (m->kind == VFS_PSEUDO) {
            con_set_color(EFI_DARKGRAY, EFI_BLACK);
            kprintf("virtual dir\n");
            con_reset_color();
        } else {
            kprintf("volume\n");
        }
    }
    return 0;
}

/* `mount`             -> show the table
 * `mount fsN`         -> attach that volume at /mnt/<label>
 * `mount fsN <path>`  -> attach it at an explicit mount point            */
int cmd_mount(UINTN argc, CHAR16 **argv)
{
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    UINTN wanted = 0;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *sfs = NULL;
    EFI_FILE_PROTOCOL *volroot = NULL;
    EFI_STATUS status;
    CHAR16 name[VFS_NAME_MAX];
    CHAR16 target[PLASMA_MAXPATH];
    CHAR16 parent[PLASMA_MAXPATH];
    UINT8 buf[512];
    EFI_FILE_SYSTEM_INFO *info = (EFI_FILE_SYSTEM_INFO *)buf;

    if (argc < 2) return list_mounts();

    if (wstrncmp(argv[1], U16("fs"), 2) != 0) return cmd_usage("mount [fsN] [mountpoint]");
    for (const CHAR16 *p = argv[1] + 2; *p; p++) {
        if (*p < '0' || *p > '9') return cmd_usage("mount [fsN] [mountpoint]");
        wanted = wanted * 10 + (UINTN)(*p - '0');
    }

    status = g.bs->LocateHandleBuffer(ByProtocol, (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                      NULL, &count, &handles);
    if (EFI_ERROR(status)) return cmd_error(status, U16("LocateHandleBuffer"));

    if (wanted >= count) {
        g.bs->FreePool(handles);
        err_msg("no such volume (run 'lsvol')", argv[1]);
        return 1;
    }

    if (mount_for_device(handles[wanted])) {
        g.bs->FreePool(handles);
        err_msg("volume is already mounted", argv[1]);
        return 1;
    }

    status = g.bs->HandleProtocol(handles[wanted], (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                  (void **)&sfs);
    if (EFI_ERROR(status) || EFI_ERROR(sfs->OpenVolume(sfs, &volroot))) {
        g.bs->FreePool(handles);
        return cmd_error(status, argv[1]);
    }

    /* name: sanitized label, else fsN */
    if (volume_info(volroot, info, buf, sizeof buf) != 0 ||
        vfs_sanitize_name(info->VolumeLabel, name, VFS_NAME_MAX) == 0) {
        name[0] = 'f';
        name[1] = 's';
        name[2] = (CHAR16)('0' + (int)(wanted % 10));
        name[3] = 0;
    }

    if (argc > 2) {
        if (plasma_normalize(argv[2], g.cwd, target, PLASMA_MAXPATH)) {
            g.bs->FreePool(handles);
            volroot->Close(volroot);
            return cmd_usage("mount [fsN] [mountpoint]");
        }
    } else {
        CHAR16 resolved[PLASMA_MAXPATH];
        UINTN attempt = 0;

        wstrcpy(resolved, name);
        path_join(U16("/mnt"), resolved, target, PLASMA_MAXPATH);
        while (vfs_find(target) >= 0 && attempt < 9) {
            attempt++;
            resolved[wstrlen(name)] = (CHAR16)('0' + (int)attempt);
            resolved[wstrlen(name) + 1] = 0;
            path_join(U16("/mnt"), resolved, target, PLASMA_MAXPATH);
        }
    }

    /* mounts must hang off a directory we know about */
    vfs_dirname(target, parent, PLASMA_MAXPATH);
    {
        int parent_index = vfs_find(parent);
        const vfs_mount *pm = parent_index >= 0 ? vfs_at(parent_index) : NULL;

        if (!pm || pm->kind != VFS_PSEUDO) {
            g.bs->FreePool(handles);
            volroot->Close(volroot);
            err_msg("mount point must be under /mnt", target);
            return 1;
        }
    }

    if (vfs_add(target, name, volroot, handles[wanted], VFS_VOLUME) < 0) {
        g.bs->FreePool(handles);
        volroot->Close(volroot);
        err_msg("mount table is full", target);
        return 1;
    }

    g.bs->FreePool(handles);

    con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
    con_putw(argv[1]);
    con_reset_color();
    kprintf(" mounted on ");
    con_putw(target);
    kprintf("\n");
    return 0;
}

int cmd_umount(UINTN argc, CHAR16 **argv)
{
    CHAR16 path[PLASMA_MAXPATH];
    const vfs_mount *m;
    int index;

    if (argc < 2) return cmd_usage("umount <mountpoint>");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("umount <mountpoint>");

    index = vfs_find(path);
    if (index < 0) {
        err_msg("not mounted", path);
        return 1;
    }
    if (wstrcmp(path, U16("/")) == 0) {
        err_msg("cannot unmount the system root", path);
        return 1;
    }
    if (wstrcmp(path, U16("/boot")) == 0) {
        err_msg("boot volume holds the running shell", path);
        return 1;
    }

    m = vfs_at(index);
    if (m && m->kind == VFS_VOLUME && m->volume && m->volume != (void *)g.root) {
        ((EFI_FILE_PROTOCOL *)m->volume)->Close((EFI_FILE_PROTOCOL *)m->volume);
    }
    if (vfs_remove(path) != 0) return 1;

    con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
    kprintf("unmounted ");
    con_reset_color();
    con_putw(path);
    kprintf("\n");
    return 0;
}
