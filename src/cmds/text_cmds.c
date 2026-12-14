/* PlasmaOS - text utilities: head, tail, wc, grep, hexdump.
 * All of them stream through a small buffered line reader so a 3 KiB stack
 * frame is enough regardless of file size. */
#include "plasma.h"

typedef struct {
    EFI_FILE_PROTOCOL *file;
    UINT8 buf[512];
    UINTN len;
    UINTN pos;
    int eof;
} line_reader;

static int lr_open(line_reader *lr, const CHAR16 *path)
{
    EFI_STATUS status;

    lr->file = NULL;
    lr->len = 0;
    lr->pos = 0;
    lr->eof = 0;

    status = vfs_open(path, EFI_FILE_MODE_READ, 0, &lr->file, NULL);
    if (EFI_ERROR(status)) {
        cmd_error(status, path);
        lr->file = NULL;
        return 0;
    }
    return 1;
}

static int lr_getc(line_reader *lr)
{
    if (lr->pos >= lr->len) {
        UINTN size = sizeof lr->buf;
        EFI_STATUS status;

        if (lr->eof) return -1;
        status = lr->file->Read(lr->file, &size, lr->buf);
        if (EFI_ERROR(status) || size == 0) {
            lr->eof = 1;
            return -1;
        }
        lr->len = size;
        lr->pos = 0;
    }
    return (int)lr->buf[lr->pos++];
}

static void lr_close(line_reader *lr)
{
    if (lr->file) vfs_close_file(lr->file);
    lr->file = NULL;
}

/* 1 = a line was stored in out, 0 = end of file. Long lines are truncated but
 * fully consumed, so the stream stays in sync. */
static int lr_line(line_reader *lr, char *out, UINTN cap)
{
    int c;
    UINTN o = 0;
    int any = 0;

    if (!lr->file) return 0;
    out[0] = 0;

    for (;;) {
        c = lr_getc(lr);
        if (c < 0) {
            if (!any) return 0;
            break;
        }
        any = 1;
        if (c == '\n') break;
        if (c == '\r') continue;
        if (o + 1 < cap) out[o++] = (char)c;
    }
    out[o] = 0;
    return 1;
}

static int parse_int(const CHAR16 *s)
{
    int v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (int)(*s - '0');
        s++;
    }
    return v;
}

static void narrow(const CHAR16 *w, char *out, UINTN cap)
{
    UINTN o = 0;

    if (!out || cap == 0) return;
    while (w && w[o] && o + 1 < cap) {
        out[o] = (char)(UINT8)w[o];
        o++;
    }
    out[o] = 0;
}

static int contains(const char *hay, const char *needle)
{
    if (!*needle) return 1;
    for (const char *h = hay; *h; h++) {
        const char *a = h;
        const char *b = needle;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}

/* ---------------- head ---------------- */

int cmd_head(UINTN argc, CHAR16 **argv)
{
    int want = 10;
    UINTN argi = 1;
    CHAR16 path[PLASMA_MAXPATH];
    line_reader lr;
    char line[512];
    int shown = 0;

    if (argi + 1 < argc && wstrcmp(argv[argi], U16("-n")) == 0) {
        want = parse_int(argv[argi + 1]);
        argi += 2;
    }
    if (argi >= argc || want <= 0) return cmd_usage("head [-n N] file");

    if (plasma_normalize(argv[argi], g.cwd, path, PLASMA_MAXPATH))
        return cmd_usage("head [-n N] file");
    if (!lr_open(&lr, path)) return 1;

    while (shown < want && lr_line(&lr, line, sizeof line)) {
        kprintf("%s\n", line);
        shown++;
    }
    lr_close(&lr);
    return 0;
}

/* ---------------- tail ---------------- */

int cmd_tail(UINTN argc, CHAR16 **argv)
{
    int want = 10;
    UINTN argi = 1;
    CHAR16 path[PLASMA_MAXPATH];
    line_reader lr;
    char line[512];
    long total = 0, skip, seen = 0;

    if (argi + 1 < argc && wstrcmp(argv[argi], U16("-n")) == 0) {
        want = parse_int(argv[argi + 1]);
        argi += 2;
    }
    if (argi >= argc || want <= 0) return cmd_usage("tail [-n N] file");

    if (plasma_normalize(argv[argi], g.cwd, path, PLASMA_MAXPATH))
        return cmd_usage("tail [-n N] file");

    /* Count first, then replay from the computed offset: FAT has no cheap
     * backwards read, and these files are small. */
    if (!lr_open(&lr, path)) return 1;
    while (lr_line(&lr, line, sizeof line)) total++;
    lr_close(&lr);

    skip = total > want ? total - want : 0;

    if (!lr_open(&lr, path)) return 1;
    while (lr_line(&lr, line, sizeof line)) {
        if (seen++ >= skip) kprintf("%s\n", line);
    }
    lr_close(&lr);
    return 0;
}

/* ---------------- wc ---------------- */

int cmd_wc(UINTN argc, CHAR16 **argv)
{
    if (argc < 2) return cmd_usage("wc file...");

    for (UINTN i = 1; i < argc; i++) {
        CHAR16 path[PLASMA_MAXPATH];
        line_reader lr;
        long lines = 0, words = 0, bytes = 0;
        int in_word = 0, c;

        if (plasma_normalize(argv[i], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("wc file...");
        if (!lr_open(&lr, path)) return 1;

        while ((c = lr_getc(&lr)) >= 0) {
            bytes++;
            if (c == '\n') lines++;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                in_word = 0;
            } else if (!in_word) {
                in_word = 1;
                words++;
            }
        }
        lr_close(&lr);

        kprintf("%6llu %6llu %8llu  ", (UINT64)lines, (UINT64)words, (UINT64)bytes);
        con_putw(argv[i]);
        kprintf("\n");
    }
    return 0;
}

/* ---------------- grep ---------------- */

int cmd_grep(UINTN argc, CHAR16 **argv)
{
    int show_numbers = 0, matched_any = 0;
    UINTN argi = 1;
    char pattern[128];
    char line[512];

    if (argi < argc && wstrcmp(argv[argi], U16("-n")) == 0) {
        show_numbers = 1;
        argi++;
    }
    if (argi + 1 >= argc) return cmd_usage("grep [-n] pattern file...");

    narrow(argv[argi], pattern, sizeof pattern);
    argi++;

    for (UINTN i = argi; i < argc; i++) {
        CHAR16 path[PLASMA_MAXPATH];
        line_reader lr;
        long number = 0;

        if (plasma_normalize(argv[i], g.cwd, path, PLASMA_MAXPATH))
            return cmd_usage("grep [-n] pattern file...");
        if (!lr_open(&lr, path)) return 1;

        while (lr_line(&lr, line, sizeof line)) {
            number++;
            if (!contains(line, pattern)) continue;
            if (show_numbers) {
                con_set_color(EFI_DARKGRAY, EFI_BLACK);
                kprintf("%4llu  ", (UINT64)number);
                con_reset_color();
            }
            kprintf("%s\n", line);
            matched_any = 1;
        }
        lr_close(&lr);
    }

    return matched_any ? 0 : 1;   /* 1 = nothing matched, like grep */
}

/* ---------------- hexdump ---------------- */

int cmd_hexdump(UINTN argc, CHAR16 **argv)
{
    static const char hex[] = "0123456789abcdef";
    CHAR16 path[PLASMA_MAXPATH];
    EFI_FILE_PROTOCOL *file = NULL;
    EFI_STATUS status;
    UINT8 buf[16];
    UINT64 offset = 0;

    if (argc < 2) return cmd_usage("hexdump file");
    if (plasma_normalize(argv[1], g.cwd, path, PLASMA_MAXPATH)) return cmd_usage("hexdump file");

    status = vfs_open(path, EFI_FILE_MODE_READ, 0, &file, NULL);
    if (EFI_ERROR(status)) return cmd_error(status, path);

    for (;;) {
        UINTN size = sizeof buf;
        status = file->Read(file, &size, buf);
        if (EFI_ERROR(status) || size == 0) break;

        kprintf("%08llx  ", offset);
        for (UINTN i = 0; i < 16; i++) {
            if (i < size) {
                kprintf("%c%c ", hex[buf[i] >> 4], hex[buf[i] & 0xf]);
            } else {
                kprintf("   ");
            }
            if (i == 7) kprintf(" ");
        }
        kprintf(" |");
        for (UINTN i = 0; i < size; i++) {
            UINT8 c = buf[i];
            kprintf("%c", (c >= 0x20 && c < 0x7f) ? (char)c : '.');
        }
        kprintf("|\n");
        offset += size;
    }

    kprintf("%08llx\n", offset);
    vfs_close_file(file);
    return EFI_ERROR(status) ? cmd_error(status, path) : 0;
}
