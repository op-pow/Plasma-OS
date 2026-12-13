/* PlasmaOS - Simple File System glue.
 * The shell keeps one handle to the boot volume root and opens every path
 * absolute from there, so no handle bookkeeping is needed per directory. */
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

EFI_STATUS fs_open_abs(EFI_FILE_PROTOCOL *root, const CHAR16 *abs,
                       UINT64 mode, UINT64 attribute, EFI_FILE_PROTOCOL **out)
{
    CHAR16 rel[PLASMA_MAXPATH];
    const CHAR16 *p = abs;

    if (!root || !out) return EFI_INVALID_PARAMETER;

    while (p && *p == '\\') p++;
    if (!p || !*p) {
        /* The volume root itself: hand back the shared root handle. */
        *out = root;
        return EFI_SUCCESS;
    }

    wstrncpy(rel, p, PLASMA_MAXPATH);
    return root->Open(root, out, rel, mode, attribute);
}

void fs_close(EFI_FILE_PROTOCOL *f)
{
    if (f && f != g.root) f->Close(f);
}
