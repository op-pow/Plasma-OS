/* PlasmaOS - freestanding memory and string routines.
 * memcpy/memset/memmove/memcmp keep their real names because the compiler
 * emits calls to them for struct copies; the char* helpers are prefixed to
 * avoid clashing with host/libc builtins. */
#include "plasma.h"

void *memcpy(void *dst, const void *src, UINTN n)
{
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, UINTN n)
{
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;
    if (d == s || n == 0) return dst;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        while (n--) d[n] = s[n];
    }
    return dst;
}

int memcmp(const void *a, const void *b, UINTN n)
{
    const UINT8 *x = (const UINT8 *)a;
    const UINT8 *y = (const UINT8 *)b;
    while (n--) {
        if (*x != *y) return (int)*x - (int)*y;
        x++;
        y++;
    }
    return 0;
}

void *memset(void *dst, int c, UINTN n)
{
    UINT8 *d = (UINT8 *)dst;
    while (n--) *d++ = (UINT8)c;
    return dst;
}

UINTN plasma_strlen(const char *s)
{
    UINTN n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

int plasma_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(UINT8)*a - (int)(UINT8)*b;
}

int plasma_strncmp(const char *a, const char *b, UINTN n)
{
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (!n) return 0;
    return (int)(UINT8)*a - (int)(UINT8)*b;
}

char *plasma_strcpy(char *dst, const char *src)
{
    char *d = dst;
    while ((*d++ = *src++) != 0) { }
    return dst;
}

UINTN wstrlen(const CHAR16 *s)
{
    UINTN n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

int wstrcmp(const CHAR16 *a, const CHAR16 *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)*a - (int)*b;
}

int wstrncmp(const CHAR16 *a, const CHAR16 *b, UINTN n)
{
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (!n) return 0;
    return (int)*a - (int)*b;
}

CHAR16 *wstrcpy(CHAR16 *dst, const CHAR16 *src)
{
    CHAR16 *d = dst;
    while ((*d++ = *src++) != 0) { }
    return dst;
}

CHAR16 *wstrncpy(CHAR16 *dst, const CHAR16 *src, UINTN n)
{
    UINTN i = 0;
    if (n == 0) return dst;
    while (i + 1 < n && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
    return dst;
}

/* Widen a narrow (ASCII/Latin-1) string into CHAR16. Returns chars written. */
UINTN plasma_widen(const char *src, CHAR16 *dst, UINTN cap)
{
    UINTN i = 0;
    if (!src || !dst || cap == 0) return 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = (CHAR16)(UINT8)src[i];
        i++;
    }
    dst[i] = 0;
    return i;
}
