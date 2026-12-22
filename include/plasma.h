/* PlasmaOS UEFI shell - internal API. */
#ifndef PLASMA_H
#define PLASMA_H

#include <stdarg.h>
#include "efi.h"

#define PLASMA_VERSION "0.1"
#define PLASMA_MAXPATH 512
#define PLASMA_MAXARGS 24

#define ATTR(fg, bg) ((UINTN)(((UINTN)(bg) << 4) | (UINTN)(fg)))

/* UTF-16 literal with a 16-bit element on every target (host and firmware). */
#define U16(s) u##s

typedef struct {
    EFI_HANDLE image;
    EFI_SYSTEM_TABLE *st;
    EFI_BOOT_SERVICES *bs;
    EFI_RUNTIME_SERVICES *rt;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *in;
    EFI_FILE_PROTOCOL *root;
    EFI_HANDLE boot_device;
    CHAR16 cwd[PLASMA_MAXPATH];
    CHAR16 prev_cwd[PLASMA_MAXPATH];
    int exit_requested;
    int last_status;
} plasma_t;

extern plasma_t g;

/* ---- lib.c ---- */
void  *memcpy(void *dst, const void *src, UINTN n);
void  *memset(void *dst, int c, UINTN n);
void  *memmove(void *dst, const void *src, UINTN n);
int    memcmp(const void *a, const void *b, UINTN n);
UINTN  plasma_strlen(const char *s);
int    plasma_strcmp(const char *a, const char *b);
int    plasma_strncmp(const char *a, const char *b, UINTN n);
char  *plasma_strcpy(char *dst, const char *src);

UINTN  wstrlen(const CHAR16 *s);
int    wstrcmp(const CHAR16 *a, const CHAR16 *b);
int    wstrncmp(const CHAR16 *a, const CHAR16 *b, UINTN n);
CHAR16 *wstrcpy(CHAR16 *dst, const CHAR16 *src);
CHAR16 *wstrncpy(CHAR16 *dst, const CHAR16 *src, UINTN n);
UINTN  plasma_widen(const char *src, CHAR16 *dst, UINTN cap);

/* ---- format.c ---- */
UINTN plasma_vsnprintf(char *out, UINTN cap, const char *fmt, va_list ap);
UINTN plasma_snprintf(char *out, UINTN cap, const char *fmt, ...);

/* ---- tokenize.c ---- */
UINTN plasma_split(CHAR16 *line, CHAR16 **argv, UINTN max);

/* ---- path.c ---- */
/* Unix-style: absolute, '/' separated, "/" is the system root. */
int plasma_normalize(const CHAR16 *in, const CHAR16 *cwd, CHAR16 *out, UINTN cap);

/* ---- vfs.c : mount table (pure, host-testable) ----
 * "/" and "/mnt" are pseudo directories that only hold mount points;
 * every other entry is a firmware volume mounted somewhere in the tree. */
#define VFS_MAX_MOUNTS 8
#define VFS_NAME_MAX   32

enum { VFS_VOLUME = 0, VFS_PSEUDO = 1 };

typedef struct {
    CHAR16 mountpoint[PLASMA_MAXPATH];
    CHAR16 name[VFS_NAME_MAX];
    void  *volume;   /* EFI_FILE_PROTOCOL * root handle (NULL for pseudo) */
    void  *device;   /* EFI_HANDLE carrying the volume (NULL for pseudo) */
    UINT8  kind;
} vfs_mount;

void             vfs_reset(void);
int              vfs_count(void);
const vfs_mount *vfs_at(int index);
int              vfs_find(const CHAR16 *mountpoint);
int              vfs_add(const CHAR16 *mountpoint, const CHAR16 *name,
                         void *volume, void *device, UINT8 kind);
int              vfs_remove(const CHAR16 *mountpoint);
int              vfs_resolve(const CHAR16 *path, CHAR16 *rel, UINTN cap);
const CHAR16    *vfs_basename(const CHAR16 *path);
void             vfs_dirname(const CHAR16 *path, CHAR16 *out, UINTN cap);
UINTN            vfs_sanitize_name(const CHAR16 *label, CHAR16 *out, UINTN cap);

/* ---- eightball.c (pure core, host-testable) ---- */
#define EIGHTBALL_COUNT 20
#define EIGHTBALL_YES 0
#define EIGHTBALL_MAYBE 1
#define EIGHTBALL_NO 2

const char *eightball_answer(int index);
int         eightball_kind(int index);
UINT64      eightball_rand(UINT64 *state);
int         eightball_pick(UINT64 *state);

/* ---- console.c ---- */
void con_flush(void);
void con_putc(CHAR16 c);
void con_puts(const char *s);
void con_putw(const CHAR16 *s);
void con_set_color(UINTN fg, UINTN bg);
void con_reset_color(void);
void con_clear(void);
void kprintf(const char *fmt, ...);

/* ---- fs.c ---- */
EFI_STATUS fs_open_boot_root(EFI_HANDLE image, EFI_FILE_PROTOCOL **root);
EFI_STATUS fs_open_abs(EFI_FILE_PROTOCOL *root, const CHAR16 *abs,
                       UINT64 mode, UINT64 attribute, EFI_FILE_PROTOCOL **out);
void       fs_close(EFI_FILE_PROTOCOL *f);

/* Resolve a Unix path through the mount table and open it on its volume.
 * mount_index (optional) receives the vfs index, or -1 for pseudo dirs. */
EFI_STATUS vfs_open(const CHAR16 *path, UINT64 mode, UINT64 attribute,
                    EFI_FILE_PROTOCOL **out, int *mount_index);
void       vfs_close_file(EFI_FILE_PROTOCOL *file);
/* 1 when path is a pseudo directory ("/" or "/mnt"), index in *index. */
int        vfs_pseudo_index(const CHAR16 *path, int *index);

/* ---- shell.c ---- */
void shell_run(void);
int  shell_read_line(const char *prompt, CHAR16 *buf, UINTN cap);
void shell_history_add(const CHAR16 *line);
void shell_history_dump(void);
const CHAR16 *shell_history_get(int index_from_newest);
int  shell_history_count(void);

typedef int (*cmd_fn)(UINTN argc, CHAR16 **argv);
typedef struct {
    const char *name;
    const char *usage;
    const char *help;
    cmd_fn fn;
} plasma_cmd;

extern const plasma_cmd plasma_cmds[];
extern const UINTN plasma_cmd_count;

const plasma_cmd *shell_find_command(const CHAR16 *name);

/* ---- command helpers ---- */
int cmd_error(EFI_STATUS status, const CHAR16 *what);
int cmd_usage(const char *usage);

/* fs commands (src/cmds/fs_cmds.c) */
int cmd_ls(UINTN argc, CHAR16 **argv);
int cmd_cd(UINTN argc, CHAR16 **argv);
int cmd_pwd(UINTN argc, CHAR16 **argv);
int cmd_cat(UINTN argc, CHAR16 **argv);
int cmd_mkdir(UINTN argc, CHAR16 **argv);
int cmd_rm(UINTN argc, CHAR16 **argv);
int cmd_mv(UINTN argc, CHAR16 **argv);
int cmd_cp(UINTN argc, CHAR16 **argv);
int cmd_touch(UINTN argc, CHAR16 **argv);
int cmd_tree(UINTN argc, CHAR16 **argv);
int cmd_stat(UINTN argc, CHAR16 **argv);
int cmd_rmdir(UINTN argc, CHAR16 **argv);
int cmd_head(UINTN argc, CHAR16 **argv);
int cmd_tail(UINTN argc, CHAR16 **argv);
int cmd_wc(UINTN argc, CHAR16 **argv);
int cmd_grep(UINTN argc, CHAR16 **argv);
int cmd_hexdump(UINTN argc, CHAR16 **argv);
int cmd_uptime(UINTN argc, CHAR16 **argv);
int cmd_sync(UINTN argc, CHAR16 **argv);

/* ---- graphics: our own desktop, straight onto the GOP framebuffer ---- */
typedef struct {
    UINT32 *base;        /* linear framebuffer, 32 bits per pixel */
    UINT32  width;
    UINT32  height;
    UINT32  stride;      /* pixels per scanline, >= width */
    int     bgr;         /* 1 = B,G,R,X byte order (what OVMF usually reports) */
    int     ready;
} gfx_surface;

extern gfx_surface gfx;

int    gfx_init(void);
void   gfx_list_modes(void);
int    gfx_set_mode(UINT32 w, UINT32 h);
void   gfx_restore_mode(void);
UINT32 gfx_rgb(UINT8 r, UINT8 g, UINT8 b);
void   gfx_clear(UINT32 color);
void   gfx_pixel(UINT32 x, UINT32 y, UINT32 color);
void   gfx_rect(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 color);
void   gfx_frame(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 color);
void   gfx_gradient_v(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 top, UINT32 bottom);
void   gfx_glow(UINT32 cx, UINT32 cy, UINT32 radius, UINT32 color, UINT32 strength);
void   gfx_round_rect(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 r, UINT32 color);
void   gfx_text(UINT32 col, UINT32 row, const char *text, UINTN fg, UINTN bg);
void   gfx_bench(void);
int    gfx_desktop(void);
int cmd_gop(UINTN argc, CHAR16 **argv);
int cmd_gtest(UINTN argc, CHAR16 **argv);
int cmd_boot(UINTN argc, CHAR16 **argv);
int cmd_df(UINTN argc, CHAR16 **argv);
int cmd_mount(UINTN argc, CHAR16 **argv);
int cmd_umount(UINTN argc, CHAR16 **argv);
int cmd_lsvol(UINTN argc, CHAR16 **argv);
int cmd_setup(UINTN argc, CHAR16 **argv);

/* system commands (src/cmds/sys_cmds.c) */
int cmd_help(UINTN argc, CHAR16 **argv);
int cmd_echo(UINTN argc, CHAR16 **argv);
int cmd_uname(UINTN argc, CHAR16 **argv);
int cmd_whoami(UINTN argc, CHAR16 **argv);
int cmd_date(UINTN argc, CHAR16 **argv);
int cmd_free(UINTN argc, CHAR16 **argv);
int cmd_memmap(UINTN argc, CHAR16 **argv);
int cmd_clear(UINTN argc, CHAR16 **argv);
int cmd_history(UINTN argc, CHAR16 **argv);
int cmd_reboot(UINTN argc, CHAR16 **argv);
int cmd_exit(UINTN argc, CHAR16 **argv);
int cmd_magic8(UINTN argc, CHAR16 **argv);
int cmd_eightball(UINTN argc, CHAR16 **argv);

#endif /* PLASMA_H */
