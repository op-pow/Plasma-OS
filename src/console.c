/* PlasmaOS - console writer.
 * Output is buffered and flushed through ConOut->OutputString; '\n' is
 * expanded to CRLF because the firmware console does not translate it. */
#include "plasma.h"

plasma_t g;

static CHAR16 out_buf[4096];
static UINTN  out_len;
static UINTN  cur_attr = ATTR(EFI_LIGHTGRAY, EFI_BLACK);

static void raw(CHAR16 c)
{
    if (out_len + 2 >= sizeof out_buf / sizeof out_buf[0]) con_flush();
    out_buf[out_len++] = c;
}

void con_flush(void)
{
    if (out_len == 0) return;
    out_buf[out_len] = 0;
    if (g.out) g.out->OutputString(g.out, out_buf);
    out_len = 0;
}

void con_putc(CHAR16 c)
{
    if (c == '\n') {
        raw('\r');
        raw('\n');
    } else {
        raw(c);
    }
}

void con_puts(const char *s)
{
    if (!s) return;
    while (*s) con_putc((CHAR16)(UINT8)*s++);
}

void con_putw(const CHAR16 *s)
{
    if (!s) return;
    while (*s) con_putc(*s++);
}

void con_set_color(UINTN fg, UINTN bg)
{
    UINTN attr = ATTR(fg, bg);
    if (attr == cur_attr) return;
    con_flush();
    if (g.out) g.out->SetAttribute(g.out, attr);
    cur_attr = attr;
}

void con_reset_color(void)
{
    con_set_color(EFI_LIGHTGRAY, EFI_BLACK);
}

void con_clear(void)
{
    con_flush();
    if (!g.out) return;
    cur_attr = ATTR(EFI_LIGHTGRAY, EFI_BLACK);
    g.out->SetAttribute(g.out, cur_attr);
    g.out->ClearScreen(g.out);
    g.out->SetCursorPosition(g.out, 0, 0);
}

void kprintf(const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;

    va_start(ap, fmt);
    plasma_vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    con_puts(tmp);
}
