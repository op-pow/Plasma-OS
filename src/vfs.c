/* PlasmaOS - mount table.
 * No firmware calls here on purpose: path resolution is the logic most likely
 * to break, so it stays host-testable. The mount table is a small fixed array;
 * entries are either a mounted firmware volume or a pseudo directory that only
 * exists to hold mount points ("/" and "/mnt"). */
#include "plasma.h"

static vfs_mount mounts[VFS_MAX_MOUNTS];
static int mount_count;

void vfs_reset(void)
{
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        mounts[i].mountpoint[0] = 0;
        mounts[i].name[0] = 0;
        mounts[i].volume = NULL;
        mounts[i].device = NULL;
        mounts[i].kind = VFS_PSEUDO;
    }
    mount_count = 0;
}

int vfs_count(void)
{
    return mount_count;
}

const vfs_mount *vfs_at(int index)
{
    if (index < 0 || index >= mount_count) return NULL;
    return &mounts[index];
}

int vfs_find(const CHAR16 *mountpoint)
{
    if (!mountpoint) return -1;
    for (int i = 0; i < mount_count; i++) {
        if (wstrcmp(mounts[i].mountpoint, mountpoint) == 0) return i;
    }
    return -1;
}

int vfs_add(const CHAR16 *mountpoint, const CHAR16 *name,
            void *volume, void *device, UINT8 kind)
{
    vfs_mount *m;

    if (!mountpoint || !*mountpoint) return -1;
    if (mount_count >= VFS_MAX_MOUNTS) return -1;
    if (vfs_find(mountpoint) >= 0) return -1;

    m = &mounts[mount_count];
    wstrncpy(m->mountpoint, mountpoint, PLASMA_MAXPATH);
    wstrncpy(m->name, name ? name : U16(""), VFS_NAME_MAX);
    m->volume = volume;
    m->device = device;
    m->kind = kind;

    return mount_count++;
}

int vfs_remove(const CHAR16 *mountpoint)
{
    int index = vfs_find(mountpoint);

    if (index < 0) return -1;
    if (wstrcmp(mounts[index].mountpoint, U16("/")) == 0) return -1;   /* system root */

    for (int i = index; i + 1 < mount_count; i++) mounts[i] = mounts[i + 1];
    mount_count--;

    mounts[mount_count].mountpoint[0] = 0;
    mounts[mount_count].name[0] = 0;
    mounts[mount_count].volume = NULL;
    mounts[mount_count].device = NULL;
    mounts[mount_count].kind = VFS_PSEUDO;
    return 0;
}

/* Longest-prefix match on whole path segments. "/" matches everything, and a
 * mount is only matched when the path continues with '/' (or ends), so
 * /bootleg does not resolve to /boot. */
int vfs_resolve(const CHAR16 *path, CHAR16 *rel, UINTN cap)
{
    int best = -1;
    UINTN best_len = 0;
    UINTN len;

    if (rel && cap) rel[0] = 0;
    if (!path) return -1;

    len = wstrlen(path);

    for (int i = 0; i < mount_count; i++) {
        UINTN mlen = wstrlen(mounts[i].mountpoint);

        if (mlen > len) continue;
        if (wstrncmp(path, mounts[i].mountpoint, mlen) != 0) continue;
        if (mlen > 1 && mlen < len && path[mlen] != '/') continue;
        if ((int)mlen > (int)best_len) {
            best = i;
            best_len = mlen;
        }
    }

    if (best < 0) return -1;

    if (rel && cap) {
        const CHAR16 *r = path + best_len;
        while (*r == '/') r++;
        wstrncpy(rel, r, cap);
    }
    return best;
}

const CHAR16 *vfs_basename(const CHAR16 *path)
{
    const CHAR16 *last;

    if (!path) return U16("");
    last = path;
    for (const CHAR16 *p = path; *p; p++) {
        if (*p == '/') last = p + 1;
    }
    if (*last == 0) return U16("/");
    return last;
}

void vfs_dirname(const CHAR16 *path, CHAR16 *out, UINTN cap)
{
    UINTN cut = 0;
    UINTN i;

    if (!out || cap == 0) return;
    out[0] = 0;
    if (!path) return;

    for (i = 0; path[i]; i++) {
        if (path[i] == '/' && path[i + 1]) cut = i;
    }
    if (cut == 0) {
        wstrncpy(out, U16("/"), cap);
        return;
    }
    for (i = 0; i < cut && i + 1 < cap; i++) out[i] = path[i];
    out[i] = 0;
}

/* Volume labels become path-safe tokens: "QEMU VVFAT" -> "QEMU_VVFAT".
 * Returns 0 when there is nothing usable, so callers can invent "fsN". */
UINTN vfs_sanitize_name(const CHAR16 *label, CHAR16 *out, UINTN cap)
{
    UINTN o = 0;

    if (!out || cap == 0) return 0;
    out[0] = 0;
    if (!label) return 0;

    for (UINTN i = 0; label[i] && o + 1 < cap && o < 16; i++) {
        CHAR16 c = label[i];
        if (c == ' ' || c == '\t') c = '_';
        if (c == '/' || c == '\\') continue;
        out[o++] = c;
    }
    out[o] = 0;
    return o;
}
