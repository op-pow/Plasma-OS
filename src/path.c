/* PlasmaOS - path normalization (Unix style).
 * Produces an absolute, '/'-separated path where "/" is the system root.
 * Handles "~", ".", "..", duplicate separators, and still accepts '\' so
 * EFI-style input keeps working. ".." above the root clamps to the root. */
#include "plasma.h"

static int is_sep(CHAR16 c)
{
    return c == '/' || c == '\\';
}

static UINTN copy_clamped(CHAR16 *dst, const CHAR16 *src, UINTN cap)
{
    UINTN i = 0;

    if (cap == 0) return 0;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = (src[i] == '\\') ? '/' : src[i];
        i++;
    }
    dst[i] = 0;
    return i;
}

int plasma_normalize(const CHAR16 *in, const CHAR16 *cwd, CHAR16 *out, UINTN cap)
{
    CHAR16 buf[PLASMA_MAXPATH];
    UINTN o = 0;
    int absolute = 0;
    const CHAR16 *p;

    if (!out || cap == 0) return -1;
    if (!in) in = U16("");

    p = in;
    while (is_sep(*p)) {
        p++;
        absolute = 1;
    }
    if (*p == '~') {
        p++;
        while (is_sep(*p)) p++;
        absolute = 1;
    }

    buf[0] = 0;
    if (!absolute) {
        o = copy_clamped(buf, (cwd && *cwd) ? cwd : U16("/"), PLASMA_MAXPATH);
    }

    while (*p) {
        const CHAR16 *start = p;
        UINTN len;

        while (*p && !is_sep(*p)) p++;
        len = (UINTN)(p - start);
        while (is_sep(*p)) p++;

        if (len == 0) continue;
        if (len == 1 && start[0] == '.') continue;
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            while (o > 0 && buf[o - 1] != '/') o--;
            if (o > 0) o--;
            buf[o] = 0;
            continue;
        }

        if (o + len + 2 >= PLASMA_MAXPATH) return -1;
        if (o == 0 || buf[o - 1] != '/') buf[o++] = '/';
        for (UINTN k = 0; k < len; k++) buf[o++] = start[k];
        buf[o] = 0;
    }

    if (o == 0) {
        buf[o++] = '/';
        buf[o] = 0;
    }

    if (o + 1 > cap) return -1;
    for (UINTN k = 0; k <= o; k++) out[k] = buf[k];
    return 0;
}
