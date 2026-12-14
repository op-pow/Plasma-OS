/* PlasmaOS - Simple File System glue.
 * fs_* talks to one volume root; vfs_* goes through the mount table so the
 * rest of the shell only ever sees Unix paths. */
#include "plasma.h"

EFI_STATUS fs_open_boot_root(EFI_HANDLE image, EFI_FILE_PROTOCOL **root)
{
    EFI_LOADED_IMAGE_PROTOCOL *image_info = NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *simple_fs = NULL;
    EFI_STATUS status;

    status = g.bs->HandleProtocol(image, (EFI_GUID *)&gEfiLoadedImageGuid,
                                  (void **)&image_info);
    if (EFI_ERROR(status)) return status;

    status = g.bs->HandleProtocol(image_info->DeviceHandle,
                                  (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                  (void **)&simple_fs);
    if (EFI_ERROR(status)) return status;

    g.boot_device = image_info->DeviceHandle;
    return simple_fs->OpenVolume(simple_fs, root);
}

/* Open a path on one volume. Leading separators are stripped and '/' is
 * translated to '\', which is what the file protocol expects. */
EFI_STATUS fs_open_abs(EFI_FILE_PROTOCOL *root, const CHAR16 *abs,
                       UINT64 mode, UINT64 attribute, EFI_FILE_PROTOCOL **out)
{
    CHAR16 fw[PLASMA_MAXPATH];
    const CHAR16 *p = abs;
    UINTN i;

    if (!root || !out) return EFI_INVALID_PARAMETER;

    while (p && (*p == '\\' || *p == '/')) p++;
    if (!p || !*p) {
        /* The volume root itself: hand back the shared root handle. */
        *out = root;
        return EFI_SUCCESS;
    }

    for (i = 0; p[i] && i + 1 < PLASMA_MAXPATH; i++) {
        fw[i] = (p[i] == '/') ? '\\' : p[i];
    }
    fw[i] = 0;

    return root->Open(root, out, fw, mode, attribute);
}

void fs_close(EFI_FILE_PROTOCOL *f)
{
    if (f && f != g.root) f->Close(f);
}

/* Resolve a Unix path through the mount table and open it. */
EFI_STATUS vfs_open(const CHAR16 *path, UINT64 mode, UINT64 attribute,
                    EFI_FILE_PROTOCOL **out, int *mount_index)
{
    CHAR16 rel[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *volume;
    const vfs_mount *m;
    int index;

    if (out) *out = NULL;
    if (mount_index) *mount_index = -1;
    if (!out || !path || path[0] != '/') return EFI_INVALID_PARAMETER;

    index = vfs_resolve(path, rel, PLASMA_MAXPATH);
    if (index < 0) return EFI_NOT_FOUND;
    if (mount_index) *mount_index = index;

    m = vfs_at(index);
    if (!m || m->kind != VFS_VOLUME || !m->volume) return EFI_NOT_FOUND;
    volume = (EFI_FILE_PROTOCOL *)m->volume;

    if (!*rel) {
        *out = volume;      /* the mount point itself */
        return EFI_SUCCESS;
    }
    return fs_open_abs(volume, rel, mode, attribute, out);
}

/* Close a file handle unless it is the root of some mounted volume: the mount
 * table owns those for as long as the mount exists. */
void vfs_close_file(EFI_FILE_PROTOCOL *file)
{
    if (!file) return;
    if (file == g.root) return;

    for (int i = 0; i < vfs_count(); i++) {
        const vfs_mount *m = vfs_at(i);
        if (m && m->volume == (void *)file) return;
    }
    file->Close(file);
}

int vfs_pseudo_index(const CHAR16 *path, int *index)
{
    CHAR16 rel[PLASMA_MAXPATH];
    const vfs_mount *m;
    int resolved;

    if (index) *index = -1;
    if (!path) return 0;

    resolved = vfs_resolve(path, rel, PLASMA_MAXPATH);
    if (resolved < 0) return 0;

    m = vfs_at(resolved);
    if (m && m->kind == VFS_PSEUDO && rel[0] == 0) {
        if (index) *index = resolved;
        return 1;
    }
    return 0;
}
