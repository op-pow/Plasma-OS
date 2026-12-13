/* PlasmaOS - minimal freestanding printf: %s %c %d %i %u %x %X %p %%
 * Supports width and '-'/'0' flags. No floats, no precision. */
#include "plasma.h"

static void put_ch(char *out, UINTN cap, UINTN *n, char c)
{
    if (*n + 1 < cap) out[*n] = c;
    (*n)++;
}

static void put_pad(char *out, UINTN cap, UINTN *n, UINTN count, char c)
{
    while (count--) put_ch(out, cap, n, c);
}

static void put_num(char *out, UINTN cap, UINTN *n, UINT64 value, int negative,
                    UINTN base, int upper, UINTN width, int zero, int left)
{
    char digits[32];
    UINTN d = 0;
    const char *set = upper ? "0123456789ABCDEF" : "0123456789abcdef";

    if (value == 0) digits[d++] = '0';
    while (value) {
        digits[d++] = set[value % base];
        value /= base;
    }

    UINTN total = d + (negative ? 1u : 0u);
    UINTN pad = width > total ? width - total : 0;

    if (!left && !zero) put_pad(out, cap, n, pad, ' ');
    if (negative) put_ch(out, cap, n, '-');
    if (!left && zero) put_pad(out, cap, n, pad, '0');
    while (d) put_ch(out, cap, n, digits[--d]);
    if (left) put_pad(out, cap, n, pad, ' ');
}

UINTN plasma_vsnprintf(char *out, UINTN cap, const char *fmt, va_list ap)
{
    UINTN n = 0;

    if (!out || cap == 0 || !fmt) return 0;

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            put_ch(out, cap, &n, *fmt);
            continue;
        }
        fmt++;
        if (!*fmt) break;

        int left = 0, zero = 0;
        UINTN width = 0;

        for (;;) {
            if (*fmt == '-') { left = 1; fmt++; }
            else if (*fmt == '0') { zero = 1; fmt++; }
            else break;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (UINTN)(*fmt - '0');
            fmt++;
        }

        int is64 = 0;
        if (fmt[0] == 'l' && fmt[1] == 'l') { is64 = 1; fmt += 2; }
        else if (fmt[0] == 'l' || fmt[0] == 'z') { is64 = 1; fmt++; }

        switch (*fmt) {
        case 'd':
        case 'i': {
            INT64 v = is64 ? va_arg(ap, INT64) : (INT64)va_arg(ap, int);
            int neg = v < 0;
            UINT64 u = neg ? (UINT64)(-(v + 1)) + 1ULL : (UINT64)v;
            put_num(out, cap, &n, u, neg, 10, 0, width, zero, left);
            break;
        }
        case 'u': {
            UINT64 u = is64 ? va_arg(ap, UINT64) : (UINT64)va_arg(ap, unsigned int);
            put_num(out, cap, &n, u, 0, 10, 0, width, zero, left);
            break;
        }
        case 'x':
        case 'X': {
            UINT64 u = is64 ? va_arg(ap, UINT64) : (UINT64)va_arg(ap, unsigned int);
            put_num(out, cap, &n, u, 0, 16, *fmt == 'X', width, zero, left);
            break;
        }
        case 'p': {
            UINT64 u = (UINT64)(UINTN)va_arg(ap, void *);
            put_ch(out, cap, &n, '0');
            put_ch(out, cap, &n, 'x');
            put_num(out, cap, &n, u, 0, 16, 0, 16, 1, left);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            UINTN pad = width > 1 ? width - 1 : 0;
            if (!left) put_pad(out, cap, &n, pad, ' ');
            put_ch(out, cap, &n, c);
            if (left) put_pad(out, cap, &n, pad, ' ');
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            UINTN len = 0;
            if (!s) s = "(null)";
            while (s[len]) len++;
            UINTN pad = width > len ? width - len : 0;
            if (!left) put_pad(out, cap, &n, pad, ' ');
            for (UINTN i = 0; i < len; i++) put_ch(out, cap, &n, s[i]);
            if (left) put_pad(out, cap, &n, pad, ' ');
            break;
        }
        case '%':
            put_ch(out, cap, &n, '%');
            break;
        default:
            put_ch(out, cap, &n, '%');
            put_ch(out, cap, &n, *fmt);
            break;
        }
    }

    out[n < cap ? n : cap - 1] = 0;
    return n;
}

UINTN plasma_snprintf(char *out, UINTN cap, const char *fmt, ...)
{
    va_list ap;
    UINTN n;

    va_start(ap, fmt);
    n = plasma_vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n;
}
