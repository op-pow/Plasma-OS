/* PlasmaOS kernel - our own code in ring 0, no firmware services.
 *
 * The UEFI application has already called ExitBootServices by the time _start
 * runs: every firmware call from here on would be illegal. So this file is
 * self-contained: own stack, own page tables, own IDT, own interrupt
 * controllers, own keyboard driver, own allocator, own font.
 */
#include "bootinfo.h"

#define ALIGN_UP(x, a)  (((x) + ((UINT64)(a) - 1)) & ~((UINT64)(a) - 1))
#define MAX_PD          64          /* 64 GiB of 2 MiB pages */
#define COM1            0x3F8
#define MARGIN          40
#define PANEL_H         56      /* taskbar height */
#define TERM_TITLE_H    36      /* terminal title bar + accent line */

#define MSR_APIC_BASE   0x1B

static BOOT_INFO *bi;

/* ---------------- MSR access (apic base lives here) ---------------- */

static UINT64 read_msr(UINT32 msr)
{
    UINT32 lo, hi;

    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((UINT64)hi << 32) | lo;
}

static void write_msr(UINT32 msr, UINT64 value)
{
    __asm__ __volatile__("wrmsr" : : "c"(msr),
                         "a"((UINT32)value), "d"((UINT32)(value >> 32)));
}

/* ---------------- port I/O ---------------- */

static void outb(UINT16 port, UINT8 value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static UINT8 inb(UINT16 port)
{
    UINT8 value;

    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static UINT64 irq_save(void)
{
    UINT64 flags;

    __asm__ __volatile__("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void irq_restore(UINT64 flags)
{
    __asm__ __volatile__("push %0; popfq" : : "r"(flags) : "memory", "cc");
}

/* ---------------- serial: the debug channel after firmware is gone ---------------- */

static void serial_init(void)
{
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);      /* 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

static void serial_putc(char c)
{
    while (!(inb(COM1 + 5) & 0x20)) { }
    outb(COM1, (UINT8)c);
}

static void slog(const char *s)
{
    while (*s) serial_putc(*s++);
}

static void slog_dec(UINT64 v)
{
    char buf[24];
    int i = 0;

    if (!v) { serial_putc('0'); return; }
    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) serial_putc(buf[i]);
}

/* ---------------- framebuffer ---------------- */

static volatile int fb_dirty;      /* pixels changed since the last present */

/* Optional global clip rectangle for partial repaints. All primitives honor it. */
static int gfx_clip_on;
static int gfx_clip_x0, gfx_clip_y0, gfx_clip_x1, gfx_clip_y1;

static void gfx_clip_set(int x, int y, int w, int h)
{
    int x1 = x + w, y1 = y + h;

    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > (int)bi->fb_width) x1 = (int)bi->fb_width;
    if (y1 > (int)bi->fb_height) y1 = (int)bi->fb_height;
    if (x1 <= x || y1 <= y) {
        gfx_clip_x0 = gfx_clip_x1 = 0;
        gfx_clip_y0 = gfx_clip_y1 = 0;
        gfx_clip_on = 1;
        return;
    }
    gfx_clip_x0 = x;
    gfx_clip_y0 = y;
    gfx_clip_x1 = x1;
    gfx_clip_y1 = y1;
    gfx_clip_on = 1;
}

static void gfx_clip_reset(void)
{
    gfx_clip_on = 0;
}

static UINT32 fb_rgb(UINT8 r, UINT8 g, UINT8 b)
{
    if (bi->fb_bgr) return ((UINT32)r << 16) | ((UINT32)g << 8) | (UINT32)b;
    return ((UINT32)b << 16) | ((UINT32)g << 8) | (UINT32)r;
}

static void fb_rect(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 color)
{
    if (!bi || !bi->fb_base || !bi->fb_width || !bi->fb_height) return;
    if (!w || !h) return;

    UINT32 x0 = x, y0 = y;
    UINT64 x1 = (UINT64)x + w, y1 = (UINT64)y + h;

    if (x1 > bi->fb_width) x1 = bi->fb_width;
    if (y1 > bi->fb_height) y1 = bi->fb_height;
    if (gfx_clip_on) {
        if (x0 < (UINT32)gfx_clip_x0) x0 = (UINT32)gfx_clip_x0;
        if (y0 < (UINT32)gfx_clip_y0) y0 = (UINT32)gfx_clip_y0;
        if (x1 > (UINT64)gfx_clip_x1) x1 = (UINT64)gfx_clip_x1;
        if (y1 > (UINT64)gfx_clip_y1) y1 = (UINT64)gfx_clip_y1;
    }
    if (x0 >= x1 || y0 >= y1) return;

    UINT32 rw = (UINT32)(x1 - x0);
    UINT32 rh = (UINT32)(y1 - y0);
    UINT64 c64 = ((UINT64)color << 32) | (UINT64)color;

    for (UINT32 j = 0; j < rh; j++) {
        UINT32 *row = (UINT32 *)(UINTN)bi->fb_base + (UINT64)(y0 + j) * bi->fb_stride;

        UINT32 i = 0;
        while (i < rw && (((UINTN)(row + x0 + i)) & 7)) row[x0 + i++] = color;
        if (i + 1 < rw) {
            UINT64 *q = (UINT64 *)(void *)(row + x0 + i);
            UINT32 pairs = (rw - i) / 2;

            for (UINT32 k = 0; k < pairs; k++) q[k] = c64;
            i += pairs * 2;
        }
        while (i < rw) row[x0 + i++] = color;
    }
    fb_dirty = 1;
}

static void fb_clear(UINT32 color)
{
    fb_rect(0, 0, bi->fb_width, bi->fb_height, color);
}

/* ---------------- 5x7 font, bit 0 = top row ---------------- */

static const UINT8 FONT[][5] = {
    { 0x7E, 0x11, 0x11, 0x11, 0x7E }, /* A */
    { 0x7F, 0x49, 0x49, 0x49, 0x36 }, /* B */
    { 0x3E, 0x41, 0x41, 0x41, 0x22 }, /* C */
    { 0x7F, 0x41, 0x41, 0x22, 0x1C }, /* D */
    { 0x7F, 0x49, 0x49, 0x49, 0x41 }, /* E */
    { 0x7F, 0x09, 0x09, 0x09, 0x01 }, /* F */
    { 0x3E, 0x41, 0x49, 0x49, 0x7A }, /* G */
    { 0x7F, 0x08, 0x08, 0x08, 0x7F }, /* H */
    { 0x00, 0x41, 0x7F, 0x41, 0x00 }, /* I */
    { 0x20, 0x40, 0x41, 0x3F, 0x01 }, /* J */
    { 0x7F, 0x08, 0x14, 0x22, 0x41 }, /* K */
    { 0x7F, 0x40, 0x40, 0x40, 0x40 }, /* L */
    { 0x7F, 0x02, 0x0C, 0x02, 0x7F }, /* M */
    { 0x7F, 0x04, 0x08, 0x10, 0x7F }, /* N */
    { 0x3E, 0x41, 0x41, 0x41, 0x3E }, /* O */
    { 0x7F, 0x09, 0x09, 0x09, 0x06 }, /* P */
    { 0x3E, 0x41, 0x51, 0x21, 0x5E }, /* Q */
    { 0x7F, 0x09, 0x19, 0x29, 0x46 }, /* R */
    { 0x46, 0x49, 0x49, 0x49, 0x31 }, /* S */
    { 0x01, 0x01, 0x7F, 0x01, 0x01 }, /* T */
    { 0x3F, 0x40, 0x40, 0x40, 0x3F }, /* U */
    { 0x1F, 0x20, 0x40, 0x20, 0x1F }, /* V */
    { 0x3F, 0x40, 0x38, 0x40, 0x3F }, /* W */
    { 0x63, 0x14, 0x08, 0x14, 0x63 }, /* X */
    { 0x07, 0x08, 0x70, 0x08, 0x07 }, /* Y */
    { 0x61, 0x51, 0x49, 0x45, 0x43 }, /* Z */
    { 0x3E, 0x51, 0x49, 0x45, 0x3E }, /* 0 */
    { 0x00, 0x42, 0x7F, 0x40, 0x00 }, /* 1 */
    { 0x42, 0x61, 0x51, 0x49, 0x46 }, /* 2 */
    { 0x21, 0x41, 0x45, 0x4B, 0x31 }, /* 3 */
    { 0x18, 0x14, 0x12, 0x7F, 0x10 }, /* 4 */
    { 0x27, 0x45, 0x45, 0x45, 0x39 }, /* 5 */
    { 0x3C, 0x4A, 0x49, 0x49, 0x30 }, /* 6 */
    { 0x01, 0x71, 0x09, 0x05, 0x03 }, /* 7 */
    { 0x36, 0x49, 0x49, 0x49, 0x36 }, /* 8 */
    { 0x06, 0x49, 0x49, 0x29, 0x1E }, /* 9 */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* space */
    { 0x00, 0x60, 0x60, 0x00, 0x00 }, /* . */
    { 0x08, 0x08, 0x08, 0x08, 0x08 }, /* - */
    { 0x00, 0x6C, 0x6C, 0x00, 0x00 }, /* : */
    { 0x20, 0x10, 0x08, 0x04, 0x02 }, /* / */
    { 0x22, 0x14, 0x08, 0x00, 0x00 }, /* > */
    { 0x08, 0x14, 0x22, 0x00, 0x01 }, /* < */
    { 0x14, 0x14, 0x14, 0x14, 0x14 }, /* = */
    { 0x00, 0x1C, 0x22, 0x41, 0x00 }, /* ( */
    { 0x00, 0x41, 0x22, 0x1C, 0x00 }, /* ) */
    { 0x08, 0x08, 0x3E, 0x08, 0x08 }, /* + */
    { 0x43, 0x33, 0x08, 0x66, 0x61 }, /* % */
    { 0x00, 0x00, 0x7F, 0x00, 0x00 }, /* | */
    { 0x02, 0x01, 0x51, 0x09, 0x06 }, /* ? */
    { 0x00, 0x03, 0x00, 0x00, 0x00 }, /* ' */
    { 0x00, 0x00, 0x5F, 0x00, 0x00 }, /* ! */
    { 0x14, 0x08, 0x3E, 0x08, 0x14 }, /* * */
    { 0x36, 0x49, 0x55, 0x22, 0x50 }, /* & */
    { 0x00, 0x03, 0x00, 0x03, 0x00 }, /* \" */
    { 0x20, 0x54, 0x54, 0x54, 0x78 }, /* a */
    { 0x7F, 0x44, 0x44, 0x44, 0x38 }, /* b */
    { 0x38, 0x44, 0x44, 0x44, 0x00 }, /* c */
    { 0x7C, 0x44, 0x44, 0x44, 0x3B }, /* d */
    { 0x38, 0x54, 0x54, 0x54, 0x18 }, /* e */
    { 0x04, 0x7E, 0x05, 0x05, 0x00 }, /* f */
    { 0x38, 0x44, 0x44, 0x44, 0x78 }, /* g */
    { 0x7F, 0x04, 0x04, 0x04, 0x78 }, /* h */
    { 0x00, 0x44, 0x7D, 0x40, 0x00 }, /* i */
    { 0x00, 0x00, 0x04, 0x7D, 0x00 }, /* j */
    { 0x7F, 0x10, 0x28, 0x44, 0x00 }, /* k */
    { 0x00, 0x41, 0x7F, 0x40, 0x00 }, /* l */
    { 0x7C, 0x04, 0x78, 0x04, 0x78 }, /* m */
    { 0x7C, 0x04, 0x04, 0x04, 0x78 }, /* n */
    { 0x38, 0x44, 0x44, 0x44, 0x38 }, /* o */
    { 0x7C, 0x44, 0x44, 0x44, 0x38 }, /* p */
    { 0x38, 0x44, 0x44, 0x44, 0x7C }, /* q */
    { 0x7C, 0x08, 0x04, 0x04, 0x00 }, /* r */
    { 0x48, 0x54, 0x54, 0x54, 0x24 }, /* s */
    { 0x04, 0x3F, 0x44, 0x44, 0x00 }, /* t */
    { 0x3C, 0x40, 0x40, 0x40, 0x7C }, /* u */
    { 0x1C, 0x20, 0x40, 0x20, 0x1C }, /* v */
    { 0x3C, 0x40, 0x30, 0x40, 0x3C }, /* w */
    { 0x44, 0x28, 0x10, 0x28, 0x44 }, /* x */
    { 0x1C, 0x20, 0x20, 0x20, 0x7C }, /* y */
    { 0x44, 0x64, 0x54, 0x4C, 0x44 }, /* z */
};

/* row 7 (below baseline) bits for lowercase descenders */
static const UINT8 FONT_DESC[26][5] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* a */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* b */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* c */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* d */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* e */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* f */
    { 0x00, 0x00, 0x00, 0x00, 0x01 }, /* g */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* h */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* i */
    { 0x00, 0x01, 0x01, 0x00, 0x00 }, /* j */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* k */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* l */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* m */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* n */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* o */
    { 0x01, 0x00, 0x00, 0x00, 0x00 }, /* p */
    { 0x00, 0x00, 0x00, 0x00, 0x01 }, /* q */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* r */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* s */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* t */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* u */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* v */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* w */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* x */
    { 0x00, 0x01, 0x01, 0x01, 0x00 }, /* y */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* z */
};

#define GLYPH_COUNT ((int)(sizeof FONT / sizeof FONT[0]))

static int glyph_index(char c)
{
    if (c >= 'a' && c <= 'z') return 55 + (c - 'a');
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= '0' && c <= '9') return 26 + (c - '0');

    switch (c) {
    case ' ': return 36;
    case '.': return 37;
    case ',': return 37;
    case '-': return 38;
    case ':': return 39;
    case ';': return 39;
    case '/': return 40;
    case '\\': return 40;
    case '>': return 41;
    case '<': return 42;
    case '=': return 43;
    case '(': return 44;
    case '[': return 44;
    case ')': return 45;
    case ']': return 45;
    case '+': return 46;
    case '%': return 47;
    case '|': return 48;
    case '?': return 49;
    case '\'': return 50;
    case '!': return 51;
    case '*': return 52;
    case '&': return 53;
    case '"': return 54;
    default:  return 36;
    }
}

static UINT32 cur_x = MARGIN, cur_y = 24;
static UINT32 text_color;
static UINT32 text_scale = 4;

static void draw_glyph(char c, UINT32 x, UINT32 y, UINT32 scale, UINT32 color)
{
    int gi = glyph_index(c);
    UINT32 *base = (UINT32 *)(UINTN)bi->fb_base;
    UINT32 stride = bi->fb_stride;
    int cx0 = gfx_clip_on ? gfx_clip_x0 : 0;
    int cy0 = gfx_clip_on ? gfx_clip_y0 : 0;
    int cx1 = gfx_clip_on ? gfx_clip_x1 : (int)bi->fb_width;
    int cy1 = gfx_clip_on ? gfx_clip_y1 : (int)bi->fb_height;

    if (gi < 0 || gi >= GLYPH_COUNT) gi = 36;
    if ((int)x >= cx1 || (int)y >= cy1 || (int)(x + 5 * scale) <= cx0 ||
        (int)(y + 8 * scale) <= cy0)
        return;

    for (int col = 0; col < 5; col++) {
        UINT8 bits = FONT[gi][col];

        for (int row = 0; row < 7; row++) {
            if (!(bits & (1u << row))) continue;
            for (UINT32 sy = 0; sy < scale; sy++) {
                UINT32 py = y + (UINT32)row * scale + sy;
                if ((int)py < cy0 || (int)py >= cy1) continue;
                for (UINT32 sx = 0; sx < scale; sx++) {
                    UINT32 px = x + (UINT32)col * scale + sx;
                    if ((int)px >= cx0 && (int)px < cx1) base[(UINT64)py * stride + px] = color;
                }
            }
        }
        if (gi >= 55 && gi < 81 && (FONT_DESC[gi - 55][col] & 1)) {
            for (UINT32 sy = 0; sy < scale; sy++) {
                UINT32 py = y + 7 * scale + sy;
                if ((int)py < cy0 || (int)py >= cy1) continue;
                for (UINT32 sx = 0; sx < scale; sx++) {
                    UINT32 px = x + (UINT32)col * scale + sx;
                    if ((int)px >= cx0 && (int)px < cx1) base[(UINT64)py * stride + px] = color;
                }
            }
        }
    }
    fb_dirty = 1;
}

static void put_char(char c)
{
    draw_glyph(c, cur_x, cur_y, text_scale, text_color);
    cur_x += 6 * text_scale;
}

static int nthreads;

/* The desktop is a wallpaper, up to three app windows (terminal, browser,
 * wifi) and a taskbar. Every app has its own open/min/max/x/y/placed state;
 * wm_z is the stacking order (bottom -> top), focused names the app that gets
 * keys and the wheel. Each window can be dragged by its title bar, and all
 * windows use the same margins so the console geometry derives from the
 * terminal's rect, not from constants. */
#define APP_TERM     0
#define APP_BROWSER  1
#define APP_WIFI     2
#define APP_SETTINGS 3
#define APP_N        4

typedef struct {
    int open;                   /* launched / visible (0 = closed) */
    int min;                    /* minimized */
    int max;                    /* maximized */
    int x, y;                   /* normal (un-maximized) position */
    int placed;
} WIN;

static WIN wins[APP_N];
static int wm_z[APP_N] = { APP_BROWSER, APP_WIFI, APP_SETTINGS, APP_TERM };  /* bottom -> top */
static int focused = APP_TERM;
static int wm_open_seq[APP_N];  /* taskbar order: sequence when app was opened */
static int wm_open_counter;
static int win_drag;            /* app + 1 while dragging a title bar */
static int drag_btn_prev, drag_off_x, drag_off_y;
static int mouse_btn;           /* left button, from ps/2 or virtio tablet */

static void browser_draw_window(void);
static void browser_rect(UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h);
static void browser_open(void);
static void browser_kbd(UINT8 sc, char c);
static void browser_scroll(int delta);
static void browser_click(UINT32 mx, UINT32 my);
static void browser_reflow(void);
static void browser_repaint_if_needed(void);
static void input_wheel(int wheel);
static void wifi_draw_window(void);
static void wifi_open(void);
static void wifi_kbd(UINT8 sc, char c);
static void wifi_click(int mx, int my);
static void wifi_scroll_by(int delta);
static void wifi_poll(void);
static void wifi_relayout(void);
static int wifi_is_connected(void);
static void settings_draw_window(void);
static void settings_open(void);
static void settings_click(int mx, int my);
static void settings_relayout(void);
static int launcher_open;
static char launcher_query[32];
static int launcher_query_len;
static int launcher_sel;
static int wallpaper_theme;
static void launcher_draw(void);
static void launcher_toggle(void);
static int launcher_mouse_press(int mx, int my);
static void launcher_kbd(UINT8 sc, char c);
static int launcher_ext_key(UINT8 sc);
static void launcher_close(void);
static void graceful_power(int reboot);

static int app_visible(int app)
{
    return wins[app].open && !wins[app].min;
}

static int win_visible(void)
{
    return app_visible(APP_TERM);
}

static int wm_top_visible(void)
{
    for (int i = APP_N - 1; i >= 0; i--)
        if (app_visible(wm_z[i])) return wm_z[i];
    return -1;
}

static void wm_bring_front(int app)
{
    int idx = -1;

    for (int i = 0; i < APP_N; i++)
        if (wm_z[i] == app) { idx = i; break; }
    if (idx < 0) return;
    for (int i = idx; i < APP_N - 1; i++) wm_z[i] = wm_z[i + 1];
    wm_z[APP_N - 1] = app;
}

static void wm_refocus(void)
{
    focused = wm_top_visible();
}

static void app_rect(int app, UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    UINT32 sw = bi->fb_width, sh = bi->fb_height;
    UINT32 mx = sw / 12, top = sh / 12, bot = PANEL_H + sh / 12;
    UINT32 tw, th;
    int max_x, max_y;

    if (mx < 12) mx = 12;
    if (top < 12) top = 12;
    if (sh <= top + bot + 140) { top = 10; bot = PANEL_H + 10; }
    tw = sw > 2 * mx ? sw - 2 * mx : sw;
    th = sh > top + bot ? sh - top - bot : 100;
    if (!wins[app].placed) {
        UINT32 ox = app == APP_BROWSER ? 40 : (app == APP_WIFI ? 80 : (app == APP_SETTINGS ? 120 : 0));
        UINT32 oy = app == APP_BROWSER ? 30 : (app == APP_WIFI ? 60 : (app == APP_SETTINGS ? 90 : 0));

        wins[app].x = (int)(mx + ox);
        wins[app].y = (int)(top + oy);
        wins[app].placed = 1;
    }
    if (wins[app].max) {
        *x = 0;
        *y = 0;
        *w = sw;
        *h = sh > PANEL_H ? sh - PANEL_H : 1;
        return;
    }
    /* keep the whole window on screen and above the taskbar */
    max_x = (int)sw - (int)tw;
    if (max_x < 0) max_x = 0;
    max_y = (int)sh - PANEL_H - (int)th;
    if (max_y < 0) max_y = 0;
    if (wins[app].x > max_x) wins[app].x = max_x;
    if (wins[app].y > max_y) wins[app].y = max_y;
    if (wins[app].x < 0) wins[app].x = 0;
    if (wins[app].y < 0) wins[app].y = 0;
    *x = (UINT32)wins[app].x;
    *y = (UINT32)wins[app].y;
    *w = tw;
    *h = th;
}

static void term_rect(UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    app_rect(APP_TERM, x, y, w, h);
}

/* title bar buttons: minimize, maximize, close - 20x18 boxes from the right */
static void title_btn_rects(UINT32 tx, UINT32 ty, UINT32 tw,
                            UINT32 *minx, UINT32 *maxx, UINT32 *closex)
{
    UINT32 right = tx + tw - 12;

    (void)ty;
    *closex = right - 20;
    *maxx = *closex - 4 - 20;
    *minx = *maxx - 4 - 20;
}

/* taskbar: only open apps get buttons, sorted by the order they were first
 * opened (oldest left). The launcher/logo area is 0..190 on the left. */
static const char APP_STRBLOB[] = "Terminal\0Browser\0WiFi\0Settings\0App\0";
static const char APP_KEYBLOB[] = "terminal\0browser\0wifi\0settings\0app\0";

static const char *app_title(int app)
{
    int off = 31;

    if (app == APP_TERM) off = 0;
    else if (app == APP_BROWSER) off = 9;
    else if (app == APP_WIFI) off = 17;
    else if (app == APP_SETTINGS) off = 22;
    return APP_STRBLOB + off;
}

static const char *app_key(int app)
{
    int off = 31;

    if (app == APP_TERM) off = 0;
    else if (app == APP_BROWSER) off = 9;
    else if (app == APP_WIFI) off = 17;
    else if (app == APP_SETTINGS) off = 22;
    return APP_KEYBLOB + off;
}

static int taskbar_order_apps(int *out)
{
    int n = 0;

    for (int a = 0; a < APP_N; a++) {
        if (!wins[a].open) continue;
        int pos = n;

        while (pos > 0 && wm_open_seq[out[pos - 1]] > wm_open_seq[a]) {
            out[pos] = out[pos - 1];
            pos--;
        }
        out[pos] = a;
        n++;
    }
    return n;
}

#define TASKBAR_BTN_W 140
#define TASKBAR_BTN_GAP 4

static int taskbar_app_btn(int app, UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    int order[APP_N];
    int n = taskbar_order_apps(order);

    for (int i = 0; i < n; i++) {
        if (order[i] == app) {
            *x = 196 + (UINT32)i * (TASKBAR_BTN_W + TASKBAR_BTN_GAP);
            *y = bi->fb_height - PANEL_H + 8;
            *w = TASKBAR_BTN_W;
            *h = PANEL_H - 16;
            return 1;
        }
    }
    return 0;
}

static UINT32 console_left(void)
{
    UINT32 x, y, w, h;

    term_rect(&x, &y, &w, &h);
    return x + 16;
}

static UINT32 console_top(void)
{
    UINT32 x, y, w, h;

    term_rect(&x, &y, &w, &h);
    return y + TERM_TITLE_H + 12;
}

static UINT32 console_bottom(void)
{
    UINT32 x, y, w, h;

    term_rect(&x, &y, &w, &h);
    return y + h - 12;
}

static void print(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            cur_x = MARGIN;
            cur_y += 7 * text_scale + 10;
        } else {
            put_char(*s);
        }
        s++;
    }
}

static void print_dec(UINT64 v)
{
    char buf[24];
    int i = 0;

    if (!v) { put_char('0'); return; }
    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) put_char(buf[i]);
}

/* ---------------- our own page tables ---------------- */

static UINT64 pml4[512] __attribute__((aligned(4096)));
static UINT64 pdpt[512] __attribute__((aligned(4096)));      /* PML4[0]: 0..512 GiB */
static UINT64 pdpt_hi[512] __attribute__((aligned(4096)));   /* PML4[1]: 512 GiB..1 TiB, PCI 64-bit MMIO */
static UINT64 pd[MAX_PD][512] __attribute__((aligned(4096)));
static int    pd_used;

static void map_2m(UINT64 addr)
{
    UINT64 pml4i = (addr >> 39) & 511;
    UINT64 idx = (addr >> 30) & 511;
    UINT64 *pt, *table;

    if (pml4i == 0) pt = pdpt;
    else if (pml4i == 1) pt = pdpt_hi;
    else return;

    if (!(pt[idx] & 1)) {
        if (pd_used >= MAX_PD) return;
        for (int i = 0; i < 512; i++) pd[pd_used][i] = 0;
        pt[idx] = (UINT64)(UINTN)pd[pd_used] | 0x3;
        pd_used++;
    }

    table = (UINT64 *)(UINTN)(pt[idx] & ~0xFFFULL);
    table[(addr >> 21) & 511] = (addr & ~0x1FFFFFULL) | 0x83;
}

/* Map an MMIO range at its physical address so the kernel can poke it
 * directly. PCI 64-bit BARs on q35 live above 512 GiB, which needs the
 * second PML4 entry - the identity map only covers the first 4 GiB. */
static void map_mmio(UINT64 addr, UINT64 size)
{
    UINT64 start = addr & ~0x1FFFFFULL;
    UINT64 end = (addr + size + 0x1FFFFFULL) & ~0x1FFFFFULL;

    for (UINT64 a = start; a < end; a += 0x200000ULL) map_2m(a);
}

static UINT64 paging_init(UINT64 limit)
{
    for (UINT64 a = 0; a < limit; a += 0x200000ULL) map_2m(a);

    pml4[0] = (UINT64)(UINTN)pdpt | 0x3;
    pml4[1] = (UINT64)(UINTN)pdpt_hi | 0x3;
    __asm__ __volatile__("mov %0, %%cr3" : : "r"((UINT64)(UINTN)pml4) : "memory");
    return (UINT64)(UINTN)pml4;
}

/* ---------------- our own IDT + interrupt stubs ---------------- */

typedef struct {
    UINT16 off_lo;
    UINT16 selector;
    UINT8  ist;
    UINT8  attributes;
    UINT16 off_mid;
    UINT32 off_hi;
    UINT32 zero;
} __attribute__((packed)) IDT_GATE;

static IDT_GATE idt[256] __attribute__((aligned(16)));

void kfault(UINT64 vector);
void kmain(BOOT_INFO *info);
void timer_irq(void);
void lapic_timer_irq(void);

extern void isr_div0(void);
extern void isr_gp(void);
extern void isr_default(void);
extern void irq0_stub(void);
extern void irq1_stub(void);
extern void lapic_stub(void);
extern void syscall_stub(void);

void syscall_handler(UINT64 *frame);

/* Entry point. The loader calls us with the Microsoft x64 convention (the UEFI
 * application is MS ABI), so the boot info arrives in RCX; reload RSP from it,
 * switch to the SysV convention and jump into C. */
__asm__(
".intel_syntax noprefix\n"
".global _start\n"
"_start:\n"
"    mov rbx, rcx\n"
"    mov rsp, qword ptr [rbx + 8]\n"
"    and rsp, -16\n"
"    mov rdi, rbx\n"
"    call kmain\n"
"1:  hlt\n"
"    jmp 1b\n"
".att_syntax prefix\n"
);

/* Exception trampolines: report and halt, never return. */
__asm__(
".intel_syntax noprefix\n"
".global isr_div0\n"
"isr_div0:\n"
"    and rsp, -16\n"
"    mov edi, 0\n"
"    call kfault\n"
"    hlt\n"
".global isr_gp\n"
"isr_gp:\n"
"    and rsp, -16\n"
"    mov edi, 13\n"
"    call kfault\n"
"    hlt\n"
".global isr_default\n"
"isr_default:\n"
"    and rsp, -16\n"
"    mov edi, 255\n"
"    call kfault\n"
"    hlt\n"
/* IRQ trampolines: these DO return, so every register has to survive. */
".global irq0_stub\n"
"irq0_stub:\n"
"    push rax\n push rcx\n push rdx\n push rbx\n push rbp\n push rsi\n push rdi\n"
"    push r8\n  push r9\n  push r10\n push r11\n push r12\n push r13\n push r14\n push r15\n"
"    mov rbp, rsp\n"
"    and rsp, -16\n"
"    call timer_irq\n"
"    mov rsp, rbp\n"
"    pop r15\n pop r14\n pop r13\n pop r12\n pop r11\n pop r10\n pop r9\n pop r8\n"
"    pop rdi\n pop rsi\n pop rbp\n pop rbx\n pop rdx\n pop rcx\n pop rax\n"
"    iretq\n"
".global irq1_stub\n"
"irq1_stub:\n"
"    push rax\n push rcx\n push rdx\n push rbx\n push rbp\n push rsi\n push rdi\n"
"    push r8\n  push r9\n  push r10\n push r11\n push r12\n push r13\n push r14\n push r15\n"
"    mov rbp, rsp\n"
"    and rsp, -16\n"
"    call keyboard_irq\n"
"    mov rsp, rbp\n"
"    pop r15\n pop r14\n pop r13\n pop r12\n pop r11\n pop r10\n pop r9\n pop r8\n"
"    pop rdi\n pop rsi\n pop rbp\n pop rbx\n pop rdx\n pop rcx\n pop rax\n"
"    iretq\n"
".global lapic_stub\n"
"lapic_stub:\n"
"    push rax\n push rcx\n push rdx\n push rbx\n push rbp\n push rsi\n push rdi\n"
"    push r8\n  push r9\n  push r10\n push r11\n push r12\n push r13\n push r14\n push r15\n"
"    mov rbp, rsp\n"
"    and rsp, -16\n"
"    mov rdi, rbp\n"
"    call sched_tick\n"
"    mov rsp, rax\n"
"    pop r15\n pop r14\n pop r13\n pop r12\n pop r11\n pop r10\n pop r9\n pop r8\n"
"    pop rdi\n pop rsi\n pop rbp\n pop rbx\n pop rdx\n pop rcx\n pop rax\n"
"    iretq\n"
".global syscall_stub\n"
"syscall_stub:\n"
"    push rax\n push rcx\n push rdx\n push rbx\n push rbp\n push rsi\n push rdi\n"
"    push r8\n  push r9\n  push r10\n push r11\n push r12\n push r13\n push r14\n push r15\n"
"    mov rbp, rsp\n"
"    and rsp, -16\n"
"    mov rdi, rbp\n"
"    call syscall_handler\n"
"    mov rsp, rbp\n"
"    pop r15\n pop r14\n pop r13\n pop r12\n pop r11\n pop r10\n pop r9\n pop r8\n"
"    pop rdi\n pop rsi\n pop rbp\n pop rbx\n pop rdx\n pop rcx\n pop rax\n"
"    iretq\n"
".att_syntax prefix\n"
);

static UINT16 read_cs(void)
{
    UINT16 cs;

    __asm__ __volatile__("mov %%cs, %0" : "=r"(cs));
    return cs;
}

static UINT16 read_ss(void)
{
    UINT16 ss;

    __asm__ __volatile__("mov %%ss, %0" : "=r"(ss));
    return ss;
}

static void idt_set_attr(int vector, void (*handler)(void), UINT8 attributes)
{
    UINT64 addr = (UINT64)(UINTN)handler;

    idt[vector].off_lo = (UINT16)(addr & 0xFFFF);
    idt[vector].selector = read_cs();
    idt[vector].ist = 0;
    idt[vector].attributes = attributes;
    idt[vector].off_mid = (UINT16)((addr >> 16) & 0xFFFF);
    idt[vector].off_hi = (UINT32)((addr >> 32) & 0xFFFFFFFF);
    idt[vector].zero = 0;
}

static void idt_set(int vector, void (*handler)(void))
{
    idt_set_attr(vector, handler, 0x8E);
}

static void idt_init(void)
{
    struct {
        UINT16 limit;
        UINT64 base;
    } __attribute__((packed)) idtr;

    for (int i = 0; i < 256; i++) idt_set(i, isr_default);
    idt_set(0, isr_div0);
    idt_set(13, isr_gp);
    idt_set(0x20, irq0_stub);       /* PIC: PIT tick during calibration */
    idt_set(0x21, irq1_stub);       /* IOAPIC: keyboard */
    idt_set(0x40, lapic_stub);      /* local APIC timer */
    idt_set_attr(0x80, syscall_stub, 0xEE);   /* ring 3 may call this one */

    idtr.limit = (UINT16)(sizeof idt - 1);
    idtr.base = (UINT64)(UINTN)idt;
    __asm__ __volatile__("lidt %0" : : "m"(idtr));
}

/* ---------------- 8259 PIC + 8254 PIT ---------------- */

static void pic_init(void)
{
    outb(0x20, 0x11);      /* ICW1: init, expect ICW4 */
    outb(0xA0, 0x11);
    outb(0x21, 0x20);      /* ICW2: master vectors start at 0x20 */
    outb(0xA1, 0x28);      /*       slave vectors start at 0x28 */
    outb(0x21, 0x04);      /* ICW3: slave cascaded on IRQ2 */
    outb(0xA1, 0x02);
    outb(0x21, 0x01);      /* ICW4: 8086 mode */
    outb(0xA1, 0x01);
    outb(0x21, 0xFE);      /* mask all but IRQ0 (timer) for calibration */
    outb(0xA1, 0xFF);
}

static void pit_init(void)
{
    UINT32 divisor = 1193182u / 100u;    /* 100 Hz */

    outb(0x43, 0x34);                    /* channel 0, lo/hi, mode 2 */
    outb(0x40, (UINT8)(divisor & 0xFF));
    outb(0x40, (UINT8)(divisor >> 8));
}

static void pic_mask_all(void)
{
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
}

/* ---------------- local APIC + IOAPIC ---------------- */

static UINT64 lapic_base;
static UINT32 lapic_hz;

static UINT32 lapic_read(UINT32 off)
{
    return *(volatile UINT32 *)(UINTN)(lapic_base + off);
}

static void lapic_write(UINT32 off, UINT32 value)
{
    *(volatile UINT32 *)(UINTN)(lapic_base + off) = value;
}

static UINT32 lapic_id(void)
{
    return lapic_read(0x20) >> 24;
}

static void lapic_init(void)
{
    UINT64 msr = read_msr(MSR_APIC_BASE);

    lapic_base = msr & 0xFFFFFF000ULL;
    if (!(msr & (1 << 11))) {
        write_msr(MSR_APIC_BASE, msr | (1 << 11));
        slog("[kernel] lapic was disabled in MSR, enabled\n");
    }

    lapic_write(0xF0, 0x1FF);        /* SVR: enable, spurious vector 0xFF */
    lapic_write(0x80, 0x00);         /* TPR: accept everything */
    lapic_write(0xB0, 0x00);         /* EOI */

    slog("[kernel] lapic base ");
    slog_dec((UINT64)lapic_base >> 20);
    slog(" MB, id ");
    slog_dec(lapic_id());
    slog("\n");
}

#define IOAPIC_BASE 0xFEC00000u

static UINT32 ioapic_read(UINT32 reg)
{
    *(volatile UINT32 *)(UINTN)IOAPIC_BASE = reg;
    return *(volatile UINT32 *)(UINTN)(IOAPIC_BASE + 0x10);
}

static void ioapic_write(UINT32 reg, UINT32 value)
{
    *(volatile UINT32 *)(UINTN)IOAPIC_BASE = reg;
    *(volatile UINT32 *)(UINTN)(IOAPIC_BASE + 0x10) = value;
}

static void ioapic_init(void)
{
    UINT32 entries = (ioapic_read(0x01) >> 16) & 0xFF;
    UINT32 id = ioapic_read(0x00) >> 24;

    for (UINT32 i = 0; i <= entries; i++) ioapic_write(0x10 + i * 2 + 1, 0x00010000);

    /* ISA IRQ1 = keyboard, edge triggered, active high, fixed delivery */
    ioapic_write(0x10 + 1 * 2 + 1, 0x00000000);        /* dest: BSP apic id 0 */
    ioapic_write(0x10 + 1 * 2, 0x00000021);            /* vector 0x21, unmasked */

    slog("[kernel] ioapic id ");
    slog_dec(id);
    slog(", ");
    slog_dec(entries + 1);
    slog(" entries, keyboard on gsi1\n");
}

/* one-shot with the maximum count so we can measure the bus rate */
static void lapic_timer_start_calibration(void)
{
    lapic_write(0x3E0, 0x03);                  /* divide by 16 */
    lapic_write(0x320, 0x40);                  /* one-shot, vector 0x40 */
    lapic_write(0x380, 0xFFFFFFFF);
}

static void lapic_timer_start_periodic(UINT32 initial)
{
    lapic_write(0x320, 0x40 | (1 << 17));      /* periodic, vector 0x40 */
    lapic_write(0x380, initial);
}


/* One reading of PIT channel 0: latch, then low, then high. */
static UINT32 pit_latch(void)
{
    UINT32 v;

    outb(0x43, 0x00);
    v = inb(0x40);
    v |= (UINT32)inb(0x40) << 8;
    return v;
}

/* Calibrate the local APIC timer against the PIT's *counter*, not its
 * interrupts.
 *
 * Counting PIT interrupts was wrong: IRQ0 can be delivered again before the
 * counter has reloaded (the PIC is still in it from not being EOI'd), so the
 * "100 ticks = 1 s" window came out ~2.6x short and the periodic timer then
 * ran 2.6x fast - and before that, with a 10 tick window, ~23x fast. The PIT
 * counter itself is a real 1.193182 MHz clock: divisor 11931 reloads every
 * 10 ms, and counting reloads needs no interrupts at all. 50 reloads are
 * exactly 0.5 s, so double the count to get the APIC counter rate per second. */
static void lapic_timer_calibrate(void)
{
    UINT32 prev = pit_latch(), cur, wraps = 0, start, end;

    lapic_timer_start_calibration();        /* one-shot max, read as a counter */
    start = lapic_read(0x390);

    while (wraps < 50) {
        cur = pit_latch();
        if (cur > prev + 6000) wraps++;     /* the counter reloaded */
        prev = cur;
    }
    end = lapic_read(0x390);

    lapic_hz = (UINT32)((UINT64)(start - end) * 2);      /* counts per second */

    lapic_timer_start_periodic(lapic_hz / 100);
    pic_mask_all();                                      /* PIC is done */

    slog("[kernel] lapic: ");
    slog_dec(lapic_hz);
    slog(" hz, timer now 100 hz via apic\n");
}

/* ---------------- ACPI: enumerate the CPUs (MADT) ---------------- */

static UINT8  cpu_apic_ids[32];
static int    cpu_count;
static UINT32 bsp_apic_id;

static UINT8 acpi_sum_ok(const UINT8 *p, UINT32 len)
{
    UINT8 sum = 0;

    for (UINT32 i = 0; i < len; i++) sum = (UINT8)(sum + p[i]);
    return sum == 0;
}

static const UINT8 *acpi_find_table(const UINT8 *rsdp, const char *sig)
{
    UINT64 sdt_addr;
    const UINT8 *sdt;
    UINT32 len, entries;
    int xsdt;

    if (rsdp[15] >= 2) {
        sdt_addr = *(const UINT64 *)(rsdp + 24);
        xsdt = 1;
    } else {
        sdt_addr = *(const UINT32 *)(rsdp + 16);
        xsdt = 0;
    }
    if (!sdt_addr) return 0;

    sdt = (const UINT8 *)(UINTN)sdt_addr;
    len = *(const UINT32 *)(sdt + 4);
    if (len < 36 || !acpi_sum_ok(sdt, len)) {
        slog("[acpi] bad root table checksum\n");
        return 0;
    }

    entries = (len - 36) / (xsdt ? 8 : 4);
    for (UINT32 i = 0; i < entries; i++) {
        UINT64 addr = xsdt ? *(const UINT64 *)(sdt + 36 + i * 8)
                           : *(const UINT32 *)(sdt + 36 + i * 4);
        const UINT8 *t = (const UINT8 *)(UINTN)addr;

        if (!addr) continue;
        if (t[0] == sig[0] && t[1] == sig[1] && t[2] == sig[2] && t[3] == sig[3])
            return t;
    }
    return 0;
}

static void acpi_cpus_init(void)
{
    const UINT8 *rsdp = (const UINT8 *)(UINTN)bi->rsdp;
    const UINT8 *madt;
    UINT32 len, off;

    bsp_apic_id = lapic_id();
    cpu_count = 0;

    if (!bi->rsdp || rsdp[0] != 'R' || rsdp[1] != 'S' || rsdp[2] != 'D') {
        slog("[acpi] no rsdp\n");
        return;
    }

    madt = acpi_find_table(rsdp, "APIC");
    if (!madt) {
        slog("[acpi] no madt\n");
        return;
    }

    len = *(const UINT32 *)(madt + 4);
    for (off = 44; off + 2 <= len; ) {
        UINT8 type = madt[off];
        UINT8 elen = madt[off + 1];

        if (!elen) break;
        if (type == 0 && elen >= 8) {            /* processor local APIC */
            UINT8 apic = madt[off + 3];
            UINT32 flags = *(const UINT32 *)(madt + off + 4);

            if ((flags & 1) && apic != bsp_apic_id && cpu_count < 32)
                cpu_apic_ids[cpu_count++] = apic;
        }
        off += elen;
    }

    slog("[acpi] cpus: ");
    slog_dec((UINT64)cpu_count + 1);
    slog(" (bsp ");
    slog_dec(bsp_apic_id);
    slog(", aps:");
    for (int i = 0; i < cpu_count; i++) {
        slog(" ");
        slog_dec(cpu_apic_ids[i]);
    }
    slog(")\n");
}


typedef struct {
    UINT32 type;
    UINT32 pad;
    UINT64 phys;
    UINT64 virt;
    UINT64 pages;
    UINT64 attr;
} MMAP_DESC;

static void *kmalloc_pages(UINT64 pages);   /* defined with the allocator */

/* ---------------- SMP: start the application processors ---------------- */

extern const unsigned char plasma_ap_blob[];
extern const unsigned long plasma_ap_blob_size;

static volatile UINT64 ap_online;
static volatile UINT64 ap_ticks;
static volatile UINT32 ap_last_id;

void ap_main(void)
{
    /* Runs on the AP: no locks, no interrupts, just announce and count. */
    ap_last_id = lapic_id();
    ap_online++;
    slog("[smp] ap ");
    slog_dec(ap_last_id);
    slog(" online\n");

    for (;;) {
        ap_ticks++;
        __asm__ __volatile__("pause");
    }
}

static void delay_loops(UINT64 n)
{
    for (volatile UINT64 i = 0; i < n; i++) __asm__ __volatile__("pause");
}

static void smp_boot_ap(UINT8 apic_id, UINT8 vector)
{
    lapic_write(0x310, (UINT32)apic_id << 24);
    lapic_write(0x300, 0x00004500);      /* INIT, level assert */
    delay_loops(2000000);

    lapic_write(0x300, 0x00008500);      /* INIT, level de-assert */
    delay_loops(1000000);

    lapic_write(0x310, (UINT32)apic_id << 24);
    lapic_write(0x300, 0x00004600 | vector);   /* SIPI */
    delay_loops(1000000);
}

/* Is the page we want to use actually free? Writing the trampoline over
 * firmware data would be silent corruption, so check the memory map. */
static int page_is_conventional(UINT64 addr)
{
    UINT8 *base = (UINT8 *)(UINTN)bi->mmap;
    UINT64 count = bi->mmap_size / bi->mmap_desc_size;

    for (UINT64 i = 0; i < count; i++) {
        MMAP_DESC *d = (MMAP_DESC *)(base + i * bi->mmap_desc_size);

        if (addr >= d->phys && addr < d->phys + d->pages * 4096)
            return d->type == 7;
    }
    return 0;
}

static void smp_start_aps(void)
{
    UINT8 *tramp = (UINT8 *)(UINTN)0x8000;
    UINT64 len = (UINT64)plasma_ap_blob_size;
    UINT64 cr3;

    if (cpu_count <= 0) {
        slog("[smp] no application processors\n");
        return;
    }
    if (!page_is_conventional(0x8000)) {
        slog("[smp] 0x8000 is not free, not starting aps\n");
        return;
    }

    for (UINT64 i = 0; i < len; i++) tramp[i] = plasma_ap_blob[i];

    __asm__ __volatile__("mov %%cr3, %0" : "=r"(cr3));

    /* slot addresses are fixed by the trampoline layout (see kernel/ap.S) */
    *(UINT64 *)(tramp + 0x200) = cr3;
    *(UINT64 *)(tramp + 0x210) = (UINT64)(UINTN)ap_main;

    slog("[smp] trampoline ");
    slog_dec(len);
    slog(" bytes at 0x8000, starting ");
    slog_dec((UINT64)cpu_count);
    slog(" aps\n");

    for (int i = 0; i < cpu_count; i++) {
        /* each AP gets its own stack: patch the slot right before its SIPI */
        UINT8 *ap_stack = (UINT8 *)kmalloc_pages(4);

        if (!ap_stack) break;
        *(UINT64 *)(tramp + 0x208) = (UINT64)(UINTN)ap_stack + 4 * 4096 - 16;
        smp_boot_ap(cpu_apic_ids[i], 0x08);
    }

    delay_loops(20000000);

    slog("[smp] aps online: ");
    slog_dec(ap_online);
    slog(" of ");
    slog_dec((UINT64)cpu_count);
    slog("\n");
}

/* ---------------- screen state ---------------- */

static volatile UINT64 ticks;
static volatile UINT64 irq1_count;
static int timer_logged;
static int shift_down, ctrl_down, alt_down, gui_down, gui_prefix, gui_tap;


static UINT64 heap_base, heap_next, heap_end, heap_pages_total;

/* ---------------- console with scrollback ----------------
 * Text lives in a ring of rows and is re-rendered on demand, so the mouse
 * wheel can scroll back through lines that already went off the top. Each
 * cell stores the character and its colour; no pixel history is kept.
 *
 * sb_view = 0 is the live bottom: the newest line sits on the bottom row and
 * new output is followed automatically. Wheel up raises sb_view (older
 * lines), clamped to sb_used - con_rows() so you cannot scroll past the
 * oldest line.
 */
#define SB_ROWS 400
#define SB_COLS 200

static UINT32 *sb_cells;        /* SB_ROWS * SB_COLS, cell = colour << 8 | char */
static int sb_used;             /* rows in use (<= SB_ROWS) */
static int sb_head;             /* ring slot of logical row 0 (oldest) */
static int sb_crow;             /* logical row the cursor is on */
static int sb_ccol;             /* cursor column */
static int sb_view;             /* rows scrolled up from the live bottom */
static int sb_ready;
static volatile int console_dirty;
static int scroll_logged;

static UINT32 con_scale(void)
{
    return console_bottom() > console_top() + 380 ? 3 : 2;
}

static UINT32 con_line_h(void)
{
    return 7 * con_scale() + 10;
}

static int con_rows(void)
{
    UINT32 top = console_top(), bottom = console_bottom(), lh = con_line_h();

    if (bottom <= top + 7) return 1;
    return (int)((bottom - top) / lh);
}

static int con_cols(void)
{
    UINT32 sc = con_scale(), x, y, w, h;
    UINT32 c;

    term_rect(&x, &y, &w, &h);
    c = w > 32 ? (w - 32) / (6 * sc) : 1;
    if (c > SB_COLS) c = SB_COLS;
    if (c < 1) c = 1;
    return (int)c;
}

static UINT32 *sb_row(int logical)
{
    return sb_cells + ((sb_head + logical) % SB_ROWS) * SB_COLS;
}

static int sb_alloc(void)
{
    if (sb_cells) { sb_ready = 1; return 1; }
    sb_cells = (UINT32 *)kmalloc_pages((SB_ROWS * SB_COLS * 4 + 4095) / 4096);
    if (!sb_cells) return 0;
    sb_ready = 1;
    return 1;
}

static void sb_clear_row(int logical)
{
    UINT32 *row = sb_row(logical);

    for (int i = 0; i < SB_COLS; i++) row[i] = 0;
}

static void sb_redraw_view(void)
{
    UINT32 wx, wy, ww, wh, sc, lh;
    int rows, cols, start;

    if (!sb_ready) return;
    if (!win_visible()) { fb_dirty = 1; return; }
    term_rect(&wx, &wy, &ww, &wh);
    sc = con_scale();
    lh = con_line_h();
    rows = con_rows();
    cols = con_cols();

    fb_rect(wx + 4, wy + TERM_TITLE_H + 4, ww - 8, wh - TERM_TITLE_H - 8,
            fb_rgb(10, 10, 20));

    start = sb_used > rows ? sb_used - rows - sb_view : 0;
    if (start < 0) start = 0;
    if (start > sb_used) start = sb_used;

    for (int r = 0; r < rows; r++) {
        int logical = start + r;
        UINT32 *row;
        UINT32 y;

        if (logical >= sb_used) break;
        row = sb_row(logical);
        y = console_top() + (UINT32)r * lh;
        for (int c = 0; c < cols; c++) {
            UINT32 cell = row[c];
            if (!(cell & 0xFF)) continue;
            draw_glyph((char)(cell & 0xFF), console_left() + (UINT32)c * 6 * sc, y, sc, cell >> 8);
        }
    }
    fb_dirty = 1;
}

/* Called from the main loop with interrupts on; the console buffer is shared
 * with the keyboard/syscall path, so take a short irq-off window. */
static void console_redraw(void)
{
    UINT64 flags = irq_save();

    sb_redraw_view();
    irq_restore(flags);
}

static void sb_newline(void)
{
    if (sb_used < SB_ROWS) {
        sb_used++;
        sb_crow = sb_used - 1;
    } else {
        sb_head = (sb_head + 1) % SB_ROWS;
        sb_crow = SB_ROWS - 1;
    }
    /* The view is bottom-relative: one more row shifts the bottom by one, so
     * bump the offset to show the same text (sb_view 0 stays pinned to the
     * live bottom = auto-scroll). */
    if (sb_view > 0) {
        int max_off = sb_used > con_rows() ? sb_used - con_rows() : 0;

        sb_view++;
        if (sb_view > max_off) sb_view = max_off;
    }
    sb_clear_row(sb_crow);
    sb_ccol = 0;

    if (sb_used > con_rows() && !scroll_logged) {
        scroll_logged = 1;
        slog("[console] scrolled instead of clearing\n");
    }
}

static void console_clear(void)
{
    if (!sb_ready && !sb_alloc()) return;
    {
        UINT64 flags = irq_save();

        for (int i = 0; i < SB_ROWS; i++) sb_clear_row(i);
        sb_used = 1;
        sb_head = 0;
        sb_crow = 0;
        sb_ccol = 0;
        sb_view = 0;
        console_dirty = 0;
        irq_restore(flags);
    }
    console_redraw();
}

/* > 0 scrolls up into older lines, < 0 back down. Clamped so the newest line
 * stops at the bottom row and the oldest stops at the top. */
static void console_scroll(int lines)
{
    int rows, max_off, v;
    UINT64 flags = irq_save();

    if (!sb_ready) { irq_restore(flags); return; }
    rows = con_rows();
    max_off = sb_used > rows ? sb_used - rows : 0;
    v = sb_view + lines;
    if (v < 0) v = 0;
    if (v > max_off) v = max_off;
    if (v != sb_view) {
        sb_view = v;
        console_dirty = 1;
        fb_dirty = 1;
        slog("[console] wheel -> view ");
        slog_dec((UINT64)v);
        slog("/");
        slog_dec((UINT64)max_off);
        slog("\n");
    }
    irq_restore(flags);
}

static void console_putc(char c)
{
    UINT64 flags;

    if (!sb_ready && !sb_alloc()) return;
    flags = irq_save();
    if (c == '\n') {
        sb_newline();
    } else if (c == '\r') {
        sb_ccol = 0;
    } else if (c == 8) {
        if (sb_ccol > 0) {
            sb_row(sb_crow)[--sb_ccol] = 0;
        }
    } else {
        if (sb_ccol >= con_cols()) sb_newline();
        sb_row(sb_crow)[sb_ccol++] = ((text_color & 0xFFFFFFu) << 8) | (UINT8)c;
    }
    console_dirty = 1;
    fb_dirty = 1;
    irq_restore(flags);
}

static void console_print(const char *s)
{
    while (*s) console_putc(*s++);
}

static char typed[256];
static int  typed_len;

/* ---------------- bump allocator over the firmware memory map ---------------- */


static void heap_init(void)
{
    UINT8 *base = (UINT8 *)(UINTN)bi->mmap;
    UINT64 count = bi->mmap_size / bi->mmap_desc_size;
    UINT64 best_start = 0, best_pages = 0;

    for (UINT64 i = 0; i < count; i++) {
        MMAP_DESC *d = (MMAP_DESC *)(base + i * bi->mmap_desc_size);

        if (d->type == 7 && d->pages > best_pages) {   /* EfiConventionalMemory */
            best_pages = d->pages;
            best_start = d->phys;
        }
    }

    heap_next = ALIGN_UP(best_start, 4096);
    heap_base = heap_next;
    heap_end = best_start + best_pages * 4096;
    heap_pages_total = (heap_end - heap_next) / 4096;

    slog("[kernel] heap ");
    slog_dec(heap_pages_total / 256);
    slog(" MB\n");
}

static void *kmalloc_pages(UINT64 pages)
{
    UINT64 bytes = pages * 4096;
    UINT8 *p;

    if (heap_next + bytes > heap_end) return 0;

    p = (UINT8 *)(UINTN)heap_next;
    heap_next += bytes;
    for (UINT64 i = 0; i < bytes; i++) p[i] = 0;
    return p;
}

/* ---------------- ATA PIO + FAT32: reading our own disk without firmware ---------------- */

static void outw(UINT16 port, UINT16 value)
{
    __asm__ __volatile__("outw %0, %1" : : "a"(value), "Nd"(port));
}

static UINT16 inw(UINT16 port)
{
    UINT16 value;

    __asm__ __volatile__("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static UINT32 inl(UINT16 port)
{
    UINT32 value;

    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static void outl(UINT16 port, UINT32 value)
{
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port));
}

/* legacy PIO: one 512-byte sector at a time, LBA28 */
static int ata_read(UINT32 lba, UINT8 *buf, UINT32 count)
{
    for (UINT32 s = 0; s < count; s++, lba++, buf += 512) {
        UINT32 spins;

        outb(0x1F6, (UINT8)(0xE0 | ((lba >> 24) & 0x0F)));   /* master, LBA */
        for (int i = 0; i < 4; i++) (void)inb(0x3F6);
        outb(0x1F2, 1);
        outb(0x1F3, (UINT8)(lba & 0xFF));
        outb(0x1F4, (UINT8)((lba >> 8) & 0xFF));
        outb(0x1F5, (UINT8)((lba >> 16) & 0xFF));
        outb(0x1F7, 0x20);                                   /* READ SECTORS */

        for (spins = 0; spins < 2000000; spins++) {
            UINT8 st = inb(0x1F7);

            if (st & 0x01) return 0;                         /* ERR */
            if (!(st & 0x80) && (st & 0x08)) break;          /* DRQ */
        }
        if (spins == 2000000) return 0;

        for (int i = 0; i < 256; i++) ((UINT16 *)buf)[i] = inw(0x1F0);
    }
    return 1;
}

/* ---------------- AHCI: the controller real machines actually ship ---------------- */

typedef struct {
    volatile UINT32 clb, clbu, fb, fbu, is, ie, cmd, rsv0;
    volatile UINT32 tfd, sig, ssts, sctl, serr, sact, ci, sntf, fbs;
} AHCI_PORT;

static AHCI_PORT *ahci_port;      /* SATA disk, if there is one */
static AHCI_PORT *ahci_cd;        /* ATAPI CD-ROM, if there is one */
static int ahci_ready, cd_ready;

static UINT8 ahci_cl[1024] __attribute__((aligned(1024)));
static UINT8 ahci_fis[256] __attribute__((aligned(256)));
static UINT8 ahci_ct[256] __attribute__((aligned(128)));
static UINT8 ahci_buf[4096] __attribute__((aligned(4096)));

static UINT32 pci_read32(UINT8 dev, UINT8 fn, UINT8 off)
{
    outl(0xCF8, 0x80000000u | ((UINT32)dev << 11) | ((UINT32)fn << 8) | (off & 0xFC));
    return inl(0xCFC);
}

static void pci_write32(UINT8 dev, UINT8 fn, UINT8 off, UINT32 value)
{
    outl(0xCF8, 0x80000000u | ((UINT32)dev << 11) | ((UINT32)fn << 8) | (off & 0xFC));
    outl(0xCFC, value);
}

static UINT8 pci_read8(UINT8 dev, UINT8 fn, UINT8 off)
{
    return (UINT8)(pci_read32(dev, fn, off) >> ((off & 3) * 8));
}

static int ahci_init(void)
{
    UINT32 abar = 0;
    UINT32 pi, ghc;

    /* function 0 tells us whether the slot is populated at all; the SATA
     * controller on q35 lives at 0x1f.2, so functions must be scanned too */
    for (UINT8 dev = 0; dev < 32 && !abar; dev++) {
        for (UINT8 fn = 0; fn < 8 && !abar; fn++) {
            UINT32 id = pci_read32(dev, fn, 0x00);
            UINT32 cls;

            if ((id & 0xFFFF) == 0xFFFF) {
                if (fn == 0) break;             /* empty slot */
                continue;
            }

            cls = pci_read32(dev, fn, 0x08);
            if (((cls >> 24) & 0xFF) == 0x01 && ((cls >> 16) & 0xFF) == 0x06) {
                abar = pci_read32(dev, fn, 0x24) & 0xFFFFFFF0u;
                pci_write32(dev, fn, 0x04, pci_read32(dev, fn, 0x04) | 0x00000006);
                slog("[disk] ahci controller at pci ");
                slog_dec(dev);
                slog(".");
                slog_dec(fn);
                slog(", abar ");
                slog_dec(abar);
                slog("\n");
            }
        }
    }
    if (!abar) return 0;

    ghc = *(volatile UINT32 *)(UINTN)(abar + 0x04);
    *(volatile UINT32 *)(UINTN)(abar + 0x04) = ghc | 0x80000000u;   /* AHCI enable */
    pi = *(volatile UINT32 *)(UINTN)(abar + 0x0C);

    for (int i = 0; i < 32; i++) {
        AHCI_PORT *p;

        if (!(pi & (1u << i))) continue;
        p = (AHCI_PORT *)(UINTN)(abar + 0x100 + (UINT64)i * 0x80);
        if ((p->ssts & 0x0F) != 3) continue;        /* DET=3: device present */

        /* Take the port over from the firmware: stop the command list, wait
         * for CR *and* FR to clear, then wipe every error bit. Skipping the FR
         * wait leaves the device BSY forever (tfd=0x80) with no error set. */
        p->cmd &= ~1u;                              /* ST = 0 */
        while (p->cmd & 0x8000) { }                 /* CR = 0 */
        p->cmd &= ~0x10u;                           /* FRE = 0 */
        while (p->cmd & 0x4000) { }                 /* FR = 0 */
        p->serr = 0xFFFFFFFF;
        p->is = 0xFFFFFFFF;

        p->clb = (UINT32)(UINTN)ahci_cl;
        p->clbu = 0;
        p->fb = (UINT32)(UINTN)ahci_fis;
        p->fbu = 0;
        p->ie = 0;
        p->cmd |= 0x10;                             /* FIS receive enable */
        p->cmd |= 0x01;                             /* start */

        /* sig low half 0x101 = SATA drive, 0xEB14 in the high half = ATAPI.
         * Both get taken over here; which one we use is up to disk_probe. */
        if ((p->sig >> 16) == 0xEB14) {
            /* ATAPI first: its signature ends in 0x0101 too, so testing the
             * low half first would call a CD-ROM a hard disk */
            if (!cd_ready) {
                /* The firmware may have stopped in the middle of an ATAPI
                 * transfer, leaving BSY/DRQ set; a PACKET then comes back
                 * ABRT. COMRESET the link and let it settle. */
                UINT32 old_sctl = p->sctl, spins;

                p->sctl = (old_sctl & ~0xFu) | 1u;      /* DET=1 comreset */
                for (spins = 0; spins < 1000000; spins++) { __asm__ __volatile__("pause"); }
                p->sctl = old_sctl & ~0xFu;
                for (spins = 0; spins < 1000000; spins++)
                    if ((p->ssts & 0x0F) == 3) break;
                p->is = 0xFFFFFFFF;
                p->serr = 0xFFFFFFFF;

                ahci_cd = p;
                cd_ready = 1;
                slog("[disk] ahci port ");
                slog_dec(i);
                slog(" sig ");
                slog_dec(p->sig);
                slog(" atapi cd\n");
            }
        } else if ((p->sig & 0xFFFF) == 0x0101) {
            if (!ahci_ready) {
                ahci_port = p;
                ahci_ready = 1;
                slog("[disk] ahci port ");
                slog_dec(i);
                slog(" sig ");
                slog_dec(p->sig);
                slog(" sata\n");
            }
        }
    }
    return ahci_ready || cd_ready;
}

static int ahci_read_one(UINT32 lba)
{
    AHCI_PORT *p = ahci_port;
    UINT32 *hdr = (UINT32 *)ahci_cl;
    UINT8 *cfis = ahci_ct;
    volatile UINT32 *prdt = (volatile UINT32 *)(ahci_ct + 0x80);
    UINT32 spins;

    for (int i = 0; i < 256; i++) hdr[i] = 0;
    for (int i = 0; i < 64; i++) ((UINT32 *)ahci_ct)[i] = 0;

    /* Command header layout (AHCI 1.3, 3.2.2):
     *   dw0  bits 0-4 CFL, bit 6 W, bits 16-31 PRDTL
     *   dw1  PRDBC (written by the HBA)
     *   dw2  CTBA low
     *   dw3  CTBA high  <- not dw1/dw2, getting this wrong means the HBA
     *                       finds no command table and the device stays BSY */
    hdr[0] = 5u | (1u << 16);                /* 5 dword FIS, one PRDT entry */
    hdr[1] = 0;
    hdr[2] = (UINT32)(UINTN)ahci_ct;
    hdr[3] = 0;
    hdr[4] = 0;

    cfis[0] = 0x27;                          /* host to device FIS */
    cfis[1] = 0x80;                          /* 'C' bit: update command */
    cfis[2] = 0x25;                          /* READ DMA EXT */
    cfis[3] = 0;
    cfis[4] = (UINT8)(lba & 0xFF);
    cfis[5] = (UINT8)((lba >> 8) & 0xFF);
    cfis[6] = (UINT8)((lba >> 16) & 0xFF);
    cfis[7] = 0x40;                          /* LBA mode */
    cfis[8] = (UINT8)((lba >> 24) & 0xFF);
    cfis[9] = 0;
    cfis[10] = 0;
    cfis[11] = 0;
    cfis[12] = 1;                            /* sector count low */
    cfis[13] = 0;

    prdt[0] = (UINT32)(UINTN)ahci_buf;
    prdt[1] = 0;
    prdt[2] = 0;
    prdt[3] = 511;                           /* byte count - 1 */

    p->is = 0xFFFFFFFF;
    p->serr = 0xFFFFFFFF;
    p->ci = 1;

    for (spins = 0; spins < 3000000; spins++) {
        if (!(p->ci & 1)) break;
    }
    if (spins == 3000000) {
        slog("[disk] ahci ci never cleared, is=");
        slog_dec(p->is);
        slog(" tfd=");
        slog_dec(p->tfd);
        slog(" cmd=");
        slog_dec(p->cmd);
        slog("\n");
        return 0;
    }
    if (p->is & 0x40000000) {                /* task file error */
        slog("[disk] ahci task file error, tfd=");
        slog_dec(p->tfd);
        slog(" is=");
        slog_dec(p->is);
        slog("\n");
        p->is = 0xFFFFFFFF;
        return 0;
    }
    p->is = 0xFFFFFFFF;
    return 1;
}

static int ahci_read(UINT32 lba, UINT8 *buf, UINT32 count)
{
    for (UINT32 s = 0; s < count; s++, lba++, buf += 512) {
        if (!ahci_read_one(lba)) return 0;
        for (int i = 0; i < 512; i++) buf[i] = ahci_buf[i];
    }
    return 1;
}

/* Read 2048-byte CD sectors through an AHCI PACKET command with an ATAPI
 * READ(10). The CDB goes in the command table at offset 0x40 (the FIS owns
 * 0x00-0x3F), and the FIS "features" word is the byte-count limit. */
static int cd_read(UINT32 lba, UINT8 *buf, UINT32 count)
{
    AHCI_PORT *p = ahci_cd;
    UINT32 *hdr = (UINT32 *)ahci_cl;
    UINT8 *cfis = ahci_ct;
    UINT8 *acmd = ahci_ct + 0x40;
    volatile UINT32 *prdt = (volatile UINT32 *)(ahci_ct + 0x80);
    UINT32 bytes, spins;

    if (!cd_ready || count == 0 || count > 2) return 0;
    bytes = count * 2048;

    for (int i = 0; i < 256; i++) hdr[i] = 0;
    for (int i = 0; i < 64; i++) ((UINT32 *)ahci_ct)[i] = 0;

    hdr[0] = 5u | (1u << 5) | (1u << 16);    /* 5 dw FIS, ATAPI bit, 1 PRDT */
    hdr[2] = (UINT32)(UINTN)ahci_ct;

    cfis[0] = 0x27;
    cfis[1] = 0x80;
    cfis[2] = 0xA0;                          /* PACKET */
    cfis[3] = 0x01;                          /* features: bit0 = DMA. Bit1 is
     * "overlapping command" and the device answers that one with ABRT before
     * it even looks at the packet */
    cfis[5] = 0xFF;                          /* byte count limit, low  */
    cfis[6] = 0xFF;                          /* byte count limit, high (lcyl/hcyl) */

    acmd[0] = 0x28;                          /* READ(10) */
    acmd[2] = (UINT8)(lba >> 24);            /* ATAPI CDBs are big endian */
    acmd[3] = (UINT8)(lba >> 16);
    acmd[4] = (UINT8)((lba >> 8) & 0xFF);
    acmd[5] = (UINT8)lba;
    acmd[7] = (UINT8)((count >> 8) & 0xFF);
    acmd[8] = (UINT8)count;

    prdt[0] = (UINT32)(UINTN)ahci_buf;
    prdt[1] = 0;
    prdt[2] = 0;
    prdt[3] = bytes - 1;

    p->is = 0xFFFFFFFF;
    p->serr = 0xFFFFFFFF;
    p->ci = 1;

    for (spins = 0; spins < 3000000; spins++) if (!(p->ci & 1)) break;
    if (spins == 3000000) {
        slog("[cd] packet timed out is=");
        slog_dec(p->is);
        slog(" tfd=");
        slog_dec(p->tfd);
        slog("\n");
        return 0;
    }
    if (p->is & 0x40000000) {
        slog("[cd] packet error tfd=");
        slog_dec(p->tfd);
        slog(" is=");
        slog_dec(p->is);
        slog("\n");
        p->is = 0xFFFFFFFF;
        return 0;
    }
    p->is = 0xFFFFFFFF;
    for (UINT32 i = 0; i < bytes; i++) buf[i] = ahci_buf[i];
    return 1;
}

/* one entry point for the FAT code: AHCI if we found one, else legacy PIO */
static int disk_read(UINT32 lba, UINT8 *buf, UINT32 count)
{
    if (ahci_ready) return ahci_read(lba, buf, count);
    return ata_read(lba, buf, count);
}

typedef struct {
    UINT32 fat_lba;
    UINT32 data_lba;
    UINT32 cluster_bytes;
    UINT32 root_cluster;
} FAT32;

static int fat32_init(FAT32 *fs, const UINT8 *boot, UINT32 part_lba)
{
    UINT16 bps = (UINT16)(boot[11] | (boot[12] << 8));
    const UINT8 spc = boot[13];
    UINT16 reserved = (UINT16)(boot[14] | (boot[15] << 8));
    const UINT8 fats = boot[16];
    UINT32 fatsz = (UINT32)boot[36] | ((UINT32)boot[37] << 8) |
                   ((UINT32)boot[38] << 16) | ((UINT32)boot[39] << 24);

    if (bps != 512 || !spc || !fatsz || !reserved) return 0;
    if (boot[82] != 'F' || boot[83] != 'A' || boot[84] != 'T') return 0;

    fs->fat_lba = part_lba + reserved;
    fs->data_lba = part_lba + reserved + fats * fatsz;
    fs->cluster_bytes = (UINT32)spc * 512;
    fs->root_cluster = (UINT32)boot[44] | ((UINT32)boot[45] << 8) |
                       ((UINT32)boot[46] << 16) | ((UINT32)boot[47] << 24);
    return 1;
}

static UINT32 fat_next(FAT32 *fs, UINT32 cluster)
{
    UINT8 sec[512];
    UINT32 off = cluster * 4;

    if (!disk_read(fs->fat_lba + off / 512, sec, 1)) return 0x0FFFFFFF;
    return ((UINT32)sec[off % 512] | ((UINT32)sec[(off % 512) + 1] << 8) |
            ((UINT32)sec[(off % 512) + 2] << 16) | ((UINT32)sec[(off % 512) + 3] << 24))
           & 0x0FFFFFFF;
}

static void fat_list(FAT32 *fs, int *files_out)
{
    UINT8 sec[512];
    UINT32 cluster = fs->root_cluster;
    int files = 0;
    int guard = 0;

    while (cluster < 0x0FFFFFF8 && guard++ < 16) {
        UINT32 per_cluster = fs->cluster_bytes / 512;

        for (UINT32 s = 0; s < per_cluster; s++) {
            if (!disk_read(fs->data_lba + (cluster - 2) * per_cluster + s, sec, 1)) return;

            for (int off = 0; off < 512; off += 32) {
                UINT8 *e = sec + off;
                char name[13];
                int n = 0;

                if (e[0] == 0x00) goto done;
                if (e[0] == 0xE5 || e[11] == 0x0F) continue;   /* deleted / LFN */
                if (e[11] & 0x08) continue;                    /* volume label */

                for (int i = 0; i < 8 && e[i] != ' '; i++) name[n++] = (char)e[i];
                if (!(e[11] & 0x10)) {
                    name[n++] = '.';
                    for (int i = 8; i < 11 && e[i] != ' '; i++) name[n++] = (char)e[i];
                }
                if (e[11] & 0x10) name[n++] = '/';
                name[n] = 0;

                slog("[disk] ");
                slog(name);
                slog(" ");
                slog_dec(((UINT32)e[28] | ((UINT32)e[29] << 8) |
                          ((UINT32)e[30] << 16) | ((UINT32)e[31] << 24)));
                slog(" bytes\n");
                files++;
            }
        }
        cluster = fat_next(fs, cluster);
    }
done:
    *files_out = files;
}

static FAT32 g_fs;
static int g_fs_ok;

static int iso_init(void);          /* defined with the ISO9660 reader below */

static int disk_probe(void)
{
    UINT8 boot[512];
    UINT32 part_lba = 0;
    FAT32 fs;
    int files = 0;

    ahci_init();

    /* no SATA disk but a CD in the drive: the ISO is the root filesystem */
    if (!ahci_ready && cd_ready) {
        if (iso_init()) return 1;
        return 0;
    }

    if (!disk_read(0, boot, 1)) {
        slog("[disk] no usable disk\n");
        return 0;
    }

    if (boot[510] == 0x55 && boot[511] == 0xAA && boot[446 + 4] != 0 &&
        (boot[446 + 8] | boot[446 + 9] | boot[446 + 10] | boot[446 + 11]) != 0) {
        part_lba = (UINT32)boot[446 + 8] | ((UINT32)boot[446 + 9] << 8) |
                   ((UINT32)boot[446 + 10] << 16) | ((UINT32)boot[446 + 11] << 24);
        if (!disk_read(part_lba, boot, 1)) return 0;
        slog("[disk] MBR, partition starts at lba ");
        slog_dec(part_lba);
        slog("\n");
    } else {
        slog("[disk] superfloppy at lba 0\n");
    }

    if (!fat32_init(&fs, boot, part_lba)) {
        slog("[disk] not FAT32: bps=");
        slog_dec((UINT64)(boot[11] | (boot[12] << 8)));
        slog(" spc=");
        slog_dec(boot[13]);
        slog(" reserved=");
        slog_dec((UINT64)(boot[14] | (boot[15] << 8)));
        slog(" fats=");
        slog_dec(boot[16]);
        slog(" fatsz=");
        slog_dec((UINT64)((UINT32)boot[36] | ((UINT32)boot[37] << 8) |
                          ((UINT32)boot[38] << 16) | ((UINT32)boot[39] << 24)));
        slog(" type=");
        for (int i = 82; i < 90; i++) serial_putc((char)(boot[i] ? boot[i] : '.'));
        slog("\n");
        return 0;
    }

    g_fs = fs;
    g_fs_ok = 1;

    slog("[disk] fat at ");
    slog_dec(fs.fat_lba);
    slog(", data at ");
    slog_dec(fs.data_lba);
    slog(", root cluster ");
    slog_dec(fs.root_cluster);
    slog("\n");

    fat_list(&fs, &files);
    slog("[disk] ");
    slog_dec((UINT64)files);
    slog(" entries in the root\n");
    return files;
}


/* ---------------- VFS: open/read files by path over FAT32 ---------------- */

typedef struct {
    UINT32 start_cluster;
    UINT32 cluster;
    UINT32 size;
    UINT32 pos;
    UINT32 cluster_bytes;
    UINT32 data_lba;
    UINT32 fat_lba;
    int iso;                 /* 1 = file lives on the ISO9660 volume */
    UINT32 iso_lba;
    int valid;
} KFILE;

static char upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

/* compare a directory entry against a component like "README.MD" or "EFI" */
static int name_matches(const UINT8 *e, const char *name)
{
    char want[11];

    for (int i = 0; i < 11; i++) want[i] = ' ';

    int i = 0, j = 0;
    while (name[i] && name[i] != '.' && j < 8) want[j++] = upper(name[i++]);
    if (name[i] == '.') {
        i++;
        j = 8;
        while (name[i] && j < 11) want[j++] = upper(name[i++]);
    }
    if (name[i] != 0) return 0;

    for (i = 0; i < 11; i++) if ((char)e[i] != want[i]) return 0;
    return 1;
}

static int dir_find(FAT32 *fs, UINT32 dir_cluster, const char *name,
                    UINT32 *cluster_out, UINT32 *size_out, int *is_dir)
{
    UINT8 sec[512];
    UINT32 cluster = dir_cluster;
    int guard = 0;

    while (cluster >= 2 && cluster < 0x0FFFFFF8 && guard++ < 64) {
        UINT32 per = fs->cluster_bytes / 512;

        for (UINT32 s = 0; s < per; s++) {
            if (!disk_read(fs->data_lba + (cluster - 2) * per + s, sec, 1)) return 0;

            for (int off = 0; off < 512; off += 32) {
                UINT8 *e = sec + off;

                if (e[0] == 0x00) return 0;                  /* end of directory */
                if (e[0] == 0xE5 || e[11] == 0x0F) continue;  /* deleted / LFN */
                if (e[11] & 0x08) continue;                   /* volume label */
                if (!name_matches(e, name)) continue;

                *cluster_out = ((UINT32)e[26] | ((UINT32)e[27] << 8)) |
                               (((UINT32)e[20] | ((UINT32)e[21] << 8)) << 16);
                *size_out = (UINT32)e[28] | ((UINT32)e[29] << 8) |
                            ((UINT32)e[30] << 16) | ((UINT32)e[31] << 24);
                *is_dir = (e[11] & 0x10) ? 1 : 0;
                return 1;
            }
        }
        cluster = fat_next(fs, cluster);
    }
    return 0;
}

/* ---------------- ISO9660: the CD-ROM as a read-only root ---------------- */

static int g_iso_ok;
static UINT32 iso_root_lba, iso_root_size;
static UINT8 iso_sec[2048] __attribute__((aligned(16)));

static UINT32 le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

/* ISO names are uppercase with a ";1" version suffix, and "README.;1" for a
 * file with no extension. Compare the way a user would type it. */
static int iso_name_eq(const UINT8 *nm, int nlen, const char *want)
{
    int i;

    for (i = 0; i < nlen; i++) if (nm[i] == ';') { nlen = i; break; }
    while (nlen > 0 && (nm[nlen - 1] == '.' || nm[nlen - 1] == ' ')) nlen--;

    for (i = 0; i < nlen && want[i]; i++) {
        char c = (char)nm[i], w = want[i];

        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (w >= 'a' && w <= 'z') w = (char)(w - 32);
        if (c != w) return 0;
    }
    return i == nlen && want[i] == 0;
}

static int iso_lookup(UINT32 dir_lba, UINT32 dir_size, const char *name,
                      UINT32 *lba_out, UINT32 *size_out, int *is_dir)
{
    UINT32 nsec = (dir_size + 2047) / 2048;

    for (UINT32 s = 0; s < nsec && s < 128; s++) {
        if (!cd_read(dir_lba + s, iso_sec, 1)) return 0;

        for (UINT32 off = 0; off < 2048;) {
            UINT8 len = iso_sec[off];
            UINT8 *e;

            if (len == 0) break;                    /* padding to sector end */
            if (off + len > 2048) break;
            e = iso_sec + off;

            /* skip "." and ".." (name length 1, byte 0 or 1) */
            if (!(e[32] == 1 && (e[33] == 0 || e[33] == 1)) && e[32] > 0) {
                if (iso_name_eq(e + 33, e[32], name)) {
                    *lba_out = le32(e + 2);
                    *size_out = le32(e + 10);
                    *is_dir = (e[25] & 0x02) ? 1 : 0;
                    return 1;
                }
            }
            off += len;
        }
    }
    return 0;
}

static int iso_init(void)
{
    UINT8 pvd[2048];

    if (!cd_ready) return 0;
    if (!cd_read(16, pvd, 1)) {
        slog("[iso] cannot read the volume descriptor\n");
        return 0;
    }
    if (pvd[0] != 1 || pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' ||
        pvd[4] != '0' || pvd[5] != '1') {
        slog("[iso] no CD001 at lba 16, first bytes: ");
        for (int i = 0; i < 8; i++) {
            static const char hex[] = "0123456789abcdef";
            char c = (char)pvd[i];
            if (c >= 32 && c < 127) serial_putc(c);
            else serial_putc('.');
            serial_putc(hex[(pvd[i] >> 4) & 0xF]);
            serial_putc(hex[pvd[i] & 0xF]);
            serial_putc(' ');
        }
        slog("\n");
        return 0;
    }

    iso_root_lba = le32(pvd + 156 + 2);
    iso_root_size = le32(pvd + 156 + 10);
    g_iso_ok = 1;
    slog("[iso] CD001, root at lba ");
    slog_dec(iso_root_lba);
    slog(" size ");
    slog_dec(iso_root_size);
    slog("\n");
    return 1;
}

static int iso_open(const char *path, KFILE *f)
{
    UINT32 dir_lba = iso_root_lba, dir_size = iso_root_size;
    const char *p = path;

    while (*p == '/') p++;

    for (;;) {
        char comp[32];
        int n = 0;
        UINT32 lba = 0, size = 0;
        int is_dir = 0;

        while (p[n] && p[n] != '/' && n < 31) { comp[n] = p[n]; n++; }
        comp[n] = 0;
        p += n;
        while (*p == '/') p++;

        if (n == 0) return 0;
        if (!iso_lookup(dir_lba, dir_size, comp, &lba, &size, &is_dir)) return 0;

        if (*p == 0) {
            if (is_dir) return 0;
            f->iso = 1;
            f->iso_lba = lba;
            f->size = size;
            f->pos = 0;
            f->valid = 1;
            return 1;
        }
        if (!is_dir) return 0;
        dir_lba = lba;
        dir_size = size;
    }
}

static int fat_open(FAT32 *fs, const char *path, KFILE *f)
{
    UINT32 dir = fs->root_cluster;
    const char *p = path;

    while (*p == '/') p++;

    for (;;) {
        char comp[13];
        int n = 0;
        UINT32 cluster = 0, size = 0;
        int is_dir = 0;

        while (p[n] && p[n] != '/' && n < 12) { comp[n] = p[n]; n++; }
        comp[n] = 0;
        p += n;
        while (*p == '/') p++;

        if (n == 0) return 0;
        if (!dir_find(fs, dir, comp, &cluster, &size, &is_dir)) return 0;

        if (*p == 0) {
            if (is_dir) return 0;
            f->start_cluster = cluster;
            f->cluster = cluster;
            f->size = size;
            f->pos = 0;
            f->cluster_bytes = fs->cluster_bytes;
            f->data_lba = fs->data_lba;
            f->fat_lba = fs->fat_lba;
            f->iso = 0;              /* not on the CD: the struct is a stack
                                      * local, so this has to be set */
            f->valid = 1;
            return 1;
        }
        if (!is_dir) return 0;
        dir = cluster;
    }
}

static UINT32 vfs_read(KFILE *f, void *buf, UINT32 len)
{
    UINT8 *out = (UINT8 *)buf;
    UINT8 sec[512];
    UINT32 done = 0;

    if (f->iso) {
        while (done < len && f->pos < f->size) {
            UINT32 secno = f->pos / 2048, in = f->pos % 2048;
            UINT32 n = 2048 - in;

            if (n > f->size - f->pos) n = f->size - f->pos;
            if (n > len - done) n = len - done;
            if (!cd_read(f->iso_lba + secno, iso_sec, 1)) break;
            for (UINT32 i = 0; i < n; i++) out[done + i] = iso_sec[in + i];
            done += n;
            f->pos += n;
        }
        return done;
    }

    while (done < len && f->pos < f->size && f->cluster < 0x0FFFFFF8) {
        UINT32 per = f->cluster_bytes / 512;
        UINT32 in_cluster = f->pos % f->cluster_bytes;
        UINT32 lba = f->data_lba + (f->cluster - 2) * per + in_cluster / 512;
        UINT32 in_sector = in_cluster % 512;
        UINT32 n = 512 - in_sector;

        if (n > f->size - f->pos) n = f->size - f->pos;
        if (n > len - done) n = len - done;

        if (!disk_read(lba, sec, 1)) break;
        for (UINT32 i = 0; i < n; i++) out[done + i] = sec[in_sector + i];
        done += n;
        f->pos += n;

        if (f->pos < f->size && (f->pos % f->cluster_bytes) == 0) {
            UINT8 fatsec[512];
            UINT32 off = f->cluster * 4;

            if (!disk_read(f->fat_lba + off / 512, fatsec, 1)) break;
            f->cluster = ((UINT32)fatsec[off % 512] |
                          ((UINT32)fatsec[(off % 512) + 1] << 8) |
                          ((UINT32)fatsec[(off % 512) + 2] << 16) |
                          ((UINT32)fatsec[(off % 512) + 3] << 24)) & 0x0FFFFFFF;
        }
    }
    return done;
}

/* one open() for both filesystems: FAT32 first, then the CD */
static int vfs_open(const char *path, KFILE *f)
{
    if (g_fs_ok && fat_open(&g_fs, path, f)) return 1;
    if (g_iso_ok && iso_open(path, f)) return 1;
    return 0;
}

/* checksum a whole file through the VFS and report it, so the host can verify
 * the kernel read exactly what is on the disk */
/* NOTE: the path is passed as a literal at each call site on purpose. A table
 * of string pointers in .data needs absolute addresses, and this image is
 * position independent at base 0: the loader could not apply those, so the
 * pointers would silently point into low memory. */
static void vfs_dump(const char *path)
{
    UINT8 buf[256];
    KFILE f;
    UINT32 sum = 0, total = 0, n;
    UINT8 head[24];
    int head_len = 0;

    if (!g_fs_ok && !g_iso_ok) return;

    {
        if (!vfs_open(path, &f)) {
            slog("[vfs] cannot open ");
            slog(path);
            slog("\n");
            return;
        }

        while ((n = vfs_read(&f, buf, sizeof buf)) > 0) {
            for (UINT32 i = 0; i < n; i++) {
                sum = (sum + buf[i]) & 0xFFFFFFFFu;
                if (head_len < (int)sizeof head) head[head_len++] = buf[i];
            }
            total += n;
        }

        slog("[vfs] ");
        slog(path);
        slog(" size=");
        slog_dec(total);
        slog(" sum=");
        slog_dec(sum);
        slog(" head=");
        for (int i = 0; i < head_len; i++) {
            char c = (char)head[i];
            serial_putc(c >= 32 && c < 127 ? c : '.');
        }
        slog("\n");
    }
}

static void vfs_demo(void)
{
    vfs_dump("/README.MD");
    vfs_dump("/EFI/BOOT/BOOTX64.EFI");
}

/* ---------------- own graphics: VBE mode set, backbuffer, desktop ---------------- */

/* Bochs/VBE dispi registers. The firmware hands us a framebuffer pointer; we
 * prefer to program the mode ourselves so the display is ours, not GOP's. */
#define VBE_INDEX 0x01CE
#define VBE_DATA  0x01CF

static UINT64 gfx_lfb;          /* linear framebuffer BAR, 0 if we could not find one */
static UINT32 *gfx_vram;
static UINT32 *gfx_bb;
static UINT64 gfx_bb_cap;       /* bytes allocated for gfx_bb, reused across mode changes */
static volatile UINT8 *gfx_edid_mmio;   /* QEMU stdvga EDID blob (PCI BAR2) */
static int gfx_edid_known;
static UINT32 gfx_edid_last_w, gfx_edid_last_h;
static UINT64 gfx_edid_last_ticks;
static int mouse_x, mouse_y;
static volatile int mouse_moved;
static volatile UINT64 mouse_packets;
static volatile int mouse_logged;

static UINT16 vbe_read(UINT16 idx)
{
    outw(VBE_INDEX, idx);
    return inw(VBE_DATA);
}

static void vbe_write(UINT16 idx, UINT16 value)
{
    outw(VBE_INDEX, idx);
    outw(VBE_DATA, value);
}

/* the VGA adapter's linear framebuffer BAR (PCI class 0x03) */
static UINT64 vga_lfb(void)
{
    for (UINT8 dev = 0; dev < 32; dev++) {
        for (UINT8 fn = 0; fn < 8; fn++) {
            UINT32 id = pci_read32(dev, fn, 0x00);
            UINT32 cls, bar0;

            if ((id & 0xFFFF) == 0xFFFF) {
                if (fn == 0) break;
                continue;
            }
            cls = pci_read32(dev, fn, 0x08);
            if (((cls >> 24) & 0xFF) != 0x03) continue;

            bar0 = pci_read32(dev, fn, 0x10);
            pci_write32(dev, fn, 0x04, pci_read32(dev, fn, 0x04) | 0x00000002);
            if ((bar0 & 0x6) == 0x6) {
                UINT32 bar1 = pci_read32(dev, fn, 0x14);
                return ((UINT64)bar1 << 32) | (bar0 & ~0xFu);
            }
            return (UINT64)(bar0 & ~0xFu);
        }
    }
    return 0;
}

/* Program one bochs-dispi mode. VIRT_WIDTH must be written as well: QEMU
 * keeps the previous virtual width once VBE has been enabled, so a live
 * mode change without it scans out with the old stride (the old frame shows
 * up wrapped at the new width). */
static void vbe_set_mode(UINT32 w, UINT32 h)
{
    vbe_write(1, (UINT16)w);        /* xres */
    vbe_write(2, (UINT16)h);        /* yres */
    vbe_write(3, 32);               /* bpp  */
    vbe_write(6, (UINT16)w);        /* virt width = xres = stride */
    vbe_write(8, 0);                /* x offset */
    vbe_write(9, 0);                /* y offset */
    vbe_write(4, 0x41);             /* enable + linear framebuffer */
}

static int gfx_modeset(UINT32 w, UINT32 h)
{
    UINT16 id = vbe_read(0);
    UINT64 lfb;

    if (id < 0xB0C0 || id > 0xB0C5) {
        slog("[gfx] no bochs dispi, keeping the firmware framebuffer\n");
        return 0;
    }

    vbe_set_mode(w, h);

    /* trust the read-back, not the write */
    if (vbe_read(1) != (UINT16)w || vbe_read(2) != (UINT16)h || vbe_read(3) != 32) {
        slog("[gfx] modeset refused: ");
        slog_dec(vbe_read(1));
        slog("x");
        slog_dec(vbe_read(2));
        slog("x");
        slog_dec(vbe_read(3));
        slog("\n");
        return 0;
    }

    lfb = vga_lfb();
    if (!lfb) {
        slog("[gfx] no linear framebuffer BAR\n");
        return 0;
    }

    gfx_lfb = lfb;
    bi->fb_base = lfb;              /* BGRX in memory for 32bpp bochs modes */
    bi->fb_bgr = 1;
    bi->fb_width = w;
    bi->fb_height = h;
    bi->fb_stride = w;

    slog("[gfx] own modeset ");
    slog_dec(w);
    slog("x");
    slog_dec(h);
    slog("x32 via bochs dispi, lfb ");
    slog_dec(lfb);
    slog("\n");
    return 1;
}

/* Dynamic mode: the monitor decides, not a constant.
 *
 * The firmware already put the card into the attached monitor's preferred
 * mode (OVMF reads the monitor's EDID, and BOOT_INFO carries the GOP size), so
 * that is the first thing we try. The bochs dispi has no EDID register of its
 * own, so this is the only resolution hint the kernel has; below it is a list
 * of sane fallbacks, largest first, and each candidate is only tried if the
 * adapter's video memory can hold a 32bpp frame for it. Whatever takes is
 * verified by the read-back inside gfx_modeset. */
static const UINT16 gfx_try[][2] = {
    { 2560, 1440 }, { 1920, 1080 }, { 1600, 900 }, { 1366, 768 },
    { 1280, 720 }, { 1024, 768 }, { 800, 600 },
};

static void gfx_modeset_dynamic(void)
{
    UINT32 vram = (UINT32)vbe_read(0x0A) * 65536u;    /* read-only index, 64K units */

    /* VirtualBox's VBE reports 0 (or a few KB) here even though it has plenty
     * of VRAM, and a tiny number filters out every candidate mode. Anything
     * below a single 640x480 frame means "not reported" - let gfx_modeset's
     * read-back be the judge instead. */
    if (vram < 4u * 1024 * 1024) vram = 512u * 1024 * 1024;

    if (bi->fb_width >= 640 && bi->fb_height >= 480 &&
        (UINT64)bi->fb_width * bi->fb_height * 4 <= vram) {
        if (gfx_modeset((UINT16)bi->fb_width, (UINT16)bi->fb_height)) return;
    }

    for (UINT32 i = 0; i < sizeof gfx_try / sizeof gfx_try[0]; i++) {
        UINT16 w = gfx_try[i][0], h = gfx_try[i][1];

        if ((UINT64)w * h * 4 > vram) continue;
        if (w == (UINT16)bi->fb_width && h == (UINT16)bi->fb_height) continue;
        if (gfx_modeset(w, h)) return;
    }

    slog("[gfx] no mode took, staying on the firmware framebuffer\n");
}

/* ---- monitor EDID polling ------------------------------------------------
 * QEMU's stdvga exposes its 384-byte EDID blob read-only at PCI BAR2 offset
 * 0. The firmware reads it once to pick the GOP mode, but the monitor's
 * preferred mode can change after boot (monitor swap / host resolution
 * change); polling the blob lets the kernel follow it live instead of only
 * sampling the firmware's choice at boot. Real GPUs without this MMIO blob
 * simply fall through to the dispi live-register watcher below. */
static UINT64 vga_edid_bar(void)
{
    for (UINT8 dev = 0; dev < 32; dev++) {
        for (UINT8 fn = 0; fn < 8; fn++) {
            UINT32 id = pci_read32(dev, fn, 0x00);
            UINT32 cls, bar2;
            UINT64 base;

            if ((id & 0xFFFF) == 0xFFFF) {
                if (fn == 0) break;
                continue;
            }
            if (id != 0x11111234u) continue;      /* QEMU stdvga 1234:1111 */
            cls = pci_read32(dev, fn, 0x08);
            if (((cls >> 24) & 0xFF) != 0x03) continue;
            bar2 = pci_read32(dev, fn, 0x18);
            if (bar2 & 1) continue;
            pci_write32(dev, fn, 0x04, pci_read32(dev, fn, 0x04) | 0x2);
            base = (UINT64)(bar2 & ~0xFu);
            if ((bar2 & 0x6) == 0x4)
                base |= (UINT64)pci_read32(dev, fn, 0x1C) << 32;
            if (base) return base;
        }
    }
    return 0;
}

static int edid_preferred(const UINT8 *d, UINT32 *ow, UINT32 *oh)
{
    static const UINT8 hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    UINT32 sum = 0;

    for (int i = 0; i < 8; i++) if (d[i] != hdr[i]) return 0;
    for (int i = 0; i < 128; i++) sum += d[i];
    if (sum & 0xFF) return 0;                     /* bad checksum */

    /* first detailed timing descriptor (offset 54) is the preferred mode */
    for (int i = 0; i < 4; i++) {
        int b = 54 + i * 18;
        UINT32 clk = (UINT32)d[b] | ((UINT32)d[b + 1] << 8);
        UINT32 w, h;

        if (!clk) continue;                       /* monitor descriptor */
        w = (UINT32)d[b + 2] | (((UINT32)d[b + 4] & 0xF0) << 4);
        h = (UINT32)d[b + 5] | (((UINT32)d[b + 7] & 0xF0) << 4);
        if (w >= 640 && h >= 480 && w <= 4096 && h <= 4096) {
            *ow = w;
            *oh = h;
            return 1;
        }
    }
    return 0;
}

static int gfx_edid_read(UINT32 *ow, UINT32 *oh)
{
    UINT8 d[128];

    if (!gfx_edid_mmio) return 0;
    for (int i = 0; i < 128; i++) d[i] = gfx_edid_mmio[i];
    return edid_preferred(d, ow, oh);
}

/* all drawing goes to a RAM backbuffer so a frame is never half-painted */
static void gfx_init(void)
{
    UINT64 bytes = (UINT64)bi->fb_width * bi->fb_height * 4;

    gfx_vram = (UINT32 *)(UINTN)(gfx_lfb ? gfx_lfb : bi->fb_base);
    gfx_bb = (UINT32 *)kmalloc_pages((bytes + 4095) / 4096);
    if (!gfx_bb) {
        slog("[gfx] no memory for a backbuffer, drawing straight to vram\n");
        return;
    }

    bi->fb_base = (UINT64)(UINTN)gfx_bb;
    gfx_bb_cap = bytes;
    slog("[gfx] backbuffer ");
    slog_dec(bytes >> 20);
    slog(" MB at ");
    slog_dec((UINT64)(UINTN)gfx_bb);
    slog("\n");
}

static void gfx_copy_row(UINT32 *dst, const UINT32 *src, UINT32 n)
{
    UINT32 i = 0;

    if ((((UINTN)dst | (UINTN)src) & 7) == 0) {
        UINT64 *d = (UINT64 *)(void *)dst;
        const UINT64 *s = (const UINT64 *)(const void *)src;
        UINT32 q = n / 2;

        for (UINT32 k = 0; k < q; k++) d[k] = s[k];
        i = q * 2;
    }
    for (; i < n; i++) dst[i] = src[i];
}

static void gfx_present(void)
{
    UINT32 w = bi->fb_width, h = bi->fb_height, stride = bi->fb_stride;

    fb_dirty = 0;
    if (!gfx_bb || !gfx_vram) return;

    if (stride == w) {
        gfx_copy_row(gfx_vram, gfx_bb, w * h);
        return;
    }
    for (UINT32 y = 0; y < h; y++) {
        UINT32 *src = gfx_bb + (UINT64)y * w;
        UINT32 *dst = gfx_vram + (UINT64)y * stride;

        gfx_copy_row(dst, src, w);
    }
}

/* Copy one rectangle from the backbuffer to scanout. */
static void gfx_present_rect(UINT32 x, UINT32 y, UINT32 w, UINT32 h)
{
    if (!gfx_bb || !gfx_vram) return;
    if (x >= bi->fb_width || y >= bi->fb_height) return;
    if (x + w > bi->fb_width) w = bi->fb_width - x;
    if (y + h > bi->fb_height) h = bi->fb_height - y;
    if (!w || !h) return;

    for (UINT32 row = 0; row < h; row++) {
        UINT32 *src = gfx_bb + (UINT64)(y + row) * bi->fb_width + x;
        UINT32 *dst = gfx_vram + (UINT64)(y + row) * bi->fb_stride + x;

        gfx_copy_row(dst, src, w);
    }
}


/* ---- boot animation: a 4 second spinning CD with PlasmaOS on its label ----
 *
 * Runs right after the backbuffer exists, before the rest of bring-up, so the
 * animation is what you see from the moment the kernel grabs the display until
 * the desktop is ready. Time comes from PIT channel 0 (reprogrammed to its
 * slowest rate, 65535 counts = 54.9 ms per wrap, so a 16 ms frame loop never
 * misses a wrap); pit_init reprograms the same channel to 100 Hz later.
 * The disc is redrawn by maths per frame: silver radial base, rotating
 * iridescent sheen band, and the PlasmaOS label rotated around the hub so it
 * travels with the disc. Only the disc's square is copied to scanout.
 */

static const INT16 SPLASH_COS[512] = {
     16384, 16383, 16379, 16373, 16364, 16353, 16340, 16324, 16305, 16284, 16261, 16235, 16207,
     16176, 16143, 16107, 16069, 16029, 15986, 15941, 15893, 15843, 15791, 15736, 15679, 15619,
     15557, 15493, 15426, 15357, 15286, 15213, 15137, 15059, 14978, 14896, 14811, 14724, 14635,
     14543, 14449, 14354, 14256, 14155, 14053, 13949, 13842, 13733, 13623, 13510, 13395, 13279,
     13160, 13039, 12916, 12792, 12665, 12537, 12406, 12274, 12140, 12004, 11866, 11727, 11585,
     11442, 11297, 11151, 11003, 10853, 10702, 10549, 10394, 10238, 10080,  9921,  9760,  9598,
      9434,  9269,  9102,  8935,  8765,  8595,  8423,  8250,  8076,  7900,  7723,  7545,  7366,
      7186,  7005,  6823,  6639,  6455,  6270,  6084,  5897,  5708,  5520,  5330,  5139,  4948,
      4756,  4563,  4370,  4176,  3981,  3786,  3590,  3393,  3196,  2999,  2801,  2603,  2404,
      2205,  2006,  1806,  1606,  1406,  1205,  1005,   804,   603,   402,   201,     0,  -201,
      -402,  -603,  -804, -1005, -1205, -1406, -1606, -1806, -2006, -2205, -2404, -2603, -2801,
     -2999, -3196, -3393, -3590, -3786, -3981, -4176, -4370, -4563, -4756, -4948, -5139, -5330,
     -5520, -5708, -5897, -6084, -6270, -6455, -6639, -6823, -7005, -7186, -7366, -7545, -7723,
     -7900, -8076, -8250, -8423, -8595, -8765, -8935, -9102, -9269, -9434, -9598, -9760, -9921,
    -10080,-10238,-10394,-10549,-10702,-10853,-11003,-11151,-11297,-11442,-11585,-11727,-11866,
    -12004,-12140,-12274,-12406,-12537,-12665,-12792,-12916,-13039,-13160,-13279,-13395,-13510,
    -13623,-13733,-13842,-13949,-14053,-14155,-14256,-14354,-14449,-14543,-14635,-14724,-14811,
    -14896,-14978,-15059,-15137,-15213,-15286,-15357,-15426,-15493,-15557,-15619,-15679,-15736,
    -15791,-15843,-15893,-15941,-15986,-16029,-16069,-16107,-16143,-16176,-16207,-16235,-16261,
    -16284,-16305,-16324,-16340,-16353,-16364,-16373,-16379,-16383,-16384,-16383,-16379,-16373,
    -16364,-16353,-16340,-16324,-16305,-16284,-16261,-16235,-16207,-16176,-16143,-16107,-16069,
    -16029,-15986,-15941,-15893,-15843,-15791,-15736,-15679,-15619,-15557,-15493,-15426,-15357,
    -15286,-15213,-15137,-15059,-14978,-14896,-14811,-14724,-14635,-14543,-14449,-14354,-14256,
    -14155,-14053,-13949,-13842,-13733,-13623,-13510,-13395,-13279,-13160,-13039,-12916,-12792,
    -12665,-12537,-12406,-12274,-12140,-12004,-11866,-11727,-11585,-11442,-11297,-11151,-11003,
    -10853,-10702,-10549,-10394,-10238,-10080, -9921, -9760, -9598, -9434, -9269, -9102, -8935,
     -8765, -8595, -8423, -8250, -8076, -7900, -7723, -7545, -7366, -7186, -7005, -6823, -6639,
     -6455, -6270, -6084, -5897, -5708, -5520, -5330, -5139, -4948, -4756, -4563, -4370, -4176,
     -3981, -3786, -3590, -3393, -3196, -2999, -2801, -2603, -2404, -2205, -2006, -1806, -1606,
     -1406, -1205, -1005,  -804,  -603,  -402,  -201,     0,   201,   402,   603,   804,  1005,
      1205,  1406,  1606,  1806,  2006,  2205,  2404,  2603,  2801,  2999,  3196,  3393,  3590,
      3786,  3981,  4176,  4370,  4563,  4756,  4948,  5139,  5330,  5520,  5708,  5897,  6084,
      6270,  6455,  6639,  6823,  7005,  7186,  7366,  7545,  7723,  7900,  8076,  8250,  8423,
      8595,  8765,  8935,  9102,  9269,  9434,  9598,  9760,  9921, 10080, 10238, 10394, 10549,
     10702, 10853, 11003, 11151, 11297, 11442, 11585, 11727, 11866, 12004, 12140, 12274, 12406,
     12537, 12665, 12792, 12916, 13039, 13160, 13279, 13395, 13510, 13623, 13733, 13842, 13949,
     14053, 14155, 14256, 14354, 14449, 14543, 14635, 14724, 14811, 14896, 14978, 15059, 15137,
     15213, 15286, 15357, 15426, 15493, 15557, 15619, 15679, 15736, 15791, 15843, 15893, 15941,
     15986, 16029, 16069, 16107, 16143, 16176, 16207, 16235, 16261, 16284, 16305, 16324, 16340,
     16353, 16364, 16373, 16379, 16383,
};
static const INT16 SPLASH_SIN[512] = {
         0,   201,   402,   603,   804,  1005,  1205,  1406,  1606,  1806,  2006,  2205,  2404,
      2603,  2801,  2999,  3196,  3393,  3590,  3786,  3981,  4176,  4370,  4563,  4756,  4948,
      5139,  5330,  5520,  5708,  5897,  6084,  6270,  6455,  6639,  6823,  7005,  7186,  7366,
      7545,  7723,  7900,  8076,  8250,  8423,  8595,  8765,  8935,  9102,  9269,  9434,  9598,
      9760,  9921, 10080, 10238, 10394, 10549, 10702, 10853, 11003, 11151, 11297, 11442, 11585,
     11727, 11866, 12004, 12140, 12274, 12406, 12537, 12665, 12792, 12916, 13039, 13160, 13279,
     13395, 13510, 13623, 13733, 13842, 13949, 14053, 14155, 14256, 14354, 14449, 14543, 14635,
     14724, 14811, 14896, 14978, 15059, 15137, 15213, 15286, 15357, 15426, 15493, 15557, 15619,
     15679, 15736, 15791, 15843, 15893, 15941, 15986, 16029, 16069, 16107, 16143, 16176, 16207,
     16235, 16261, 16284, 16305, 16324, 16340, 16353, 16364, 16373, 16379, 16383, 16384, 16383,
     16379, 16373, 16364, 16353, 16340, 16324, 16305, 16284, 16261, 16235, 16207, 16176, 16143,
     16107, 16069, 16029, 15986, 15941, 15893, 15843, 15791, 15736, 15679, 15619, 15557, 15493,
     15426, 15357, 15286, 15213, 15137, 15059, 14978, 14896, 14811, 14724, 14635, 14543, 14449,
     14354, 14256, 14155, 14053, 13949, 13842, 13733, 13623, 13510, 13395, 13279, 13160, 13039,
     12916, 12792, 12665, 12537, 12406, 12274, 12140, 12004, 11866, 11727, 11585, 11442, 11297,
     11151, 11003, 10853, 10702, 10549, 10394, 10238, 10080,  9921,  9760,  9598,  9434,  9269,
      9102,  8935,  8765,  8595,  8423,  8250,  8076,  7900,  7723,  7545,  7366,  7186,  7005,
      6823,  6639,  6455,  6270,  6084,  5897,  5708,  5520,  5330,  5139,  4948,  4756,  4563,
      4370,  4176,  3981,  3786,  3590,  3393,  3196,  2999,  2801,  2603,  2404,  2205,  2006,
      1806,  1606,  1406,  1205,  1005,   804,   603,   402,   201,     0,  -201,  -402,  -603,
      -804, -1005, -1205, -1406, -1606, -1806, -2006, -2205, -2404, -2603, -2801, -2999, -3196,
     -3393, -3590, -3786, -3981, -4176, -4370, -4563, -4756, -4948, -5139, -5330, -5520, -5708,
     -5897, -6084, -6270, -6455, -6639, -6823, -7005, -7186, -7366, -7545, -7723, -7900, -8076,
     -8250, -8423, -8595, -8765, -8935, -9102, -9269, -9434, -9598, -9760, -9921,-10080,-10238,
    -10394,-10549,-10702,-10853,-11003,-11151,-11297,-11442,-11585,-11727,-11866,-12004,-12140,
    -12274,-12406,-12537,-12665,-12792,-12916,-13039,-13160,-13279,-13395,-13510,-13623,-13733,
    -13842,-13949,-14053,-14155,-14256,-14354,-14449,-14543,-14635,-14724,-14811,-14896,-14978,
    -15059,-15137,-15213,-15286,-15357,-15426,-15493,-15557,-15619,-15679,-15736,-15791,-15843,
    -15893,-15941,-15986,-16029,-16069,-16107,-16143,-16176,-16207,-16235,-16261,-16284,-16305,
    -16324,-16340,-16353,-16364,-16373,-16379,-16383,-16384,-16383,-16379,-16373,-16364,-16353,
    -16340,-16324,-16305,-16284,-16261,-16235,-16207,-16176,-16143,-16107,-16069,-16029,-15986,
    -15941,-15893,-15843,-15791,-15736,-15679,-15619,-15557,-15493,-15426,-15357,-15286,-15213,
    -15137,-15059,-14978,-14896,-14811,-14724,-14635,-14543,-14449,-14354,-14256,-14155,-14053,
    -13949,-13842,-13733,-13623,-13510,-13395,-13279,-13160,-13039,-12916,-12792,-12665,-12537,
    -12406,-12274,-12140,-12004,-11866,-11727,-11585,-11442,-11297,-11151,-11003,-10853,-10702,
    -10549,-10394,-10238,-10080, -9921, -9760, -9598, -9434, -9269, -9102, -8935, -8765, -8595,
     -8423, -8250, -8076, -7900, -7723, -7545, -7366, -7186, -7005, -6823, -6639, -6455, -6270,
     -6084, -5897, -5708, -5520, -5330, -5139, -4948, -4756, -4563, -4370, -4176, -3981, -3786,
     -3590, -3393, -3196, -2999, -2801, -2603, -2404, -2205, -2006, -1806, -1606, -1406, -1205,
     -1005,  -804,  -603,  -402,  -201,
};

static UINT32 splash_bg(UINT32 y)
{
    UINT32 h = bi->fb_height;
    UINT8 r = (UINT8)(8 + (UINT64)y * 14 / h);
    UINT8 g = (UINT8)(10 + (UINT64)y * 10 / h);
    UINT8 b = (UINT8)(26 + (UINT64)y * 34 / h);

    return fb_rgb(r, g, b);
}

static void splash_draw(UINT32 ms)
{
    static const char label[] = "PlasmaOS";
    const int n = 8;
    UINT32 sw = bi->fb_width, sh = bi->fb_height;
    UINT32 m = sw < sh ? sw : sh;
    UINT32 R = m / 5;
    UINT32 cx = sw / 2, cy = sh / 2;
    UINT32 x0, y0, x1, y1;
    UINT32 R2, holeR2, bevelR2, hubR2, rimR2, edgeR2, band, qfac;
    UINT32 ang = ((UINT64)ms * 512u / 1000u) & 511u;
    INT32 cs = SPLASH_COS[ang], sn = SPLASH_SIN[ang];
    UINT32 scale = m / 260;
    int tw, th, ty0, ty1;

    if (R < 48) R = 48;
    if (scale < 2) scale = 2;
    if (scale > 6) scale = 6;

    tw = n * 6 * (int)scale - (int)scale;      /* 47*scale pixels wide */
    th = 7 * (int)scale;
    ty0 = -(int)(R * 42 / 100) - th / 2;       /* label sits above the hub */
    ty1 = ty0 + th;

    R2 = R * R;
    holeR2  = (R * 17 / 100) * (R * 17 / 100);
    bevelR2 = (R * 20 / 100) * (R * 20 / 100);
    hubR2   = (R * 25 / 100) * (R * 25 / 100);
    rimR2   = (R * 95 / 100) * (R * 95 / 100);
    edgeR2  = (R * 98 / 100) * (R * 98 / 100);
    band    = R / 5;
    qfac    = 6553600u / R2;                   /* q = r2 * qfac >> 16, 0..100 */

    x0 = cx > R ? cx - R : 0;
    y0 = cy > R ? cy - R : 0;
    x1 = cx + R < sw ? cx + R : sw - 1;
    y1 = cy + R < sh ? cy + R : sh - 1;

    for (UINT32 py = y0; py <= y1; py++) {
        UINT32 *row = (UINT32 *)(UINTN)bi->fb_base + (UINT64)py * bi->fb_stride;
        UINT32 bg = splash_bg(py);
        int dy = (int)py - (int)cy;

        for (UINT32 px = x0; px <= x1; px++) {
            int dx = (int)px - (int)cx;
            UINT32 r2 = (UINT32)(dx * dx + dy * dy);
            UINT32 col;

            if (r2 > R2) {
                row[px] = bg;
                continue;
            }
            if (r2 < holeR2) {
                row[px] = bg;                   /* the hole shows wallpaper */
                continue;
            }

            {
                UINT32 q = (r2 * qfac) >> 16;
                UINT32 s;
                UINT32 cr, cg, cb;

                if (r2 < bevelR2) {
                    cr = 108; cg = 116; cb = 142;        /* hole bevel */
                } else if (r2 < hubR2) {
                    cr = 206; cg = 214; cb = 236;        /* inner hub ring */
                } else if (r2 > edgeR2) {
                    cr = 198; cg = 206; cb = 228;        /* thin bright edge */
                } else if (r2 > rimR2) {
                    cr = 74; cg = 82; cb = 108;          /* dark outer rim */
                } else {
                    UINT32 qq = q < 6 ? 6 : (q > 90 ? 90 : q);

                    /* q is area percent: hub radius 25% is q=6, rim 95% is q=90 */
                    s = 160 + ((qq - 6) * 55) / 84;      /* silver gradient */
                    cr = s - 10; cg = s - 2; cb = s + 20;
                    if (qq & 2) {                        /* faint track rings */
                        cr -= 4; cg -= 4; cb -= 4;
                    }
                }

                /* rotating iridescent sheen: two opposite arcs sweeping round */
                {
                    int dot = (int)(((INT64)dx * cs + (INT64)dy * sn) >> 14);
                    int perp = (int)((-(INT64)dx * sn + (INT64)dy * cs) >> 14);
                    UINT32 ad = (UINT32)(dot < 0 ? -dot : dot);

                    if (ad < band) {
                        UINT32 k = (band - ad) * 190u / band;
                        int pb = ((perp + (int)R) * 5) / (int)(2 * R);
                        UINT32 tr, tg, tb;

                        if (pb < 0) pb = 0;
                        if (pb > 4) pb = 4;
                        switch (pb) {
                        case 0:  tr = 120; tg = 220; tb = 255; break;
                        case 1:  tr = 240; tg = 245; tb = 255; break;
                        case 2:  tr = 255; tg = 180; tb = 225; break;
                        case 3:  tr = 186; tg = 165; tb = 255; break;
                        default: tr = 160; tg = 235; tb = 220; break;
                        }
                        if (k > 180) k = 180;
                        cr = (cr * (256 - k) + tr * k) >> 8;
                        cg = (cg * (256 - k) + tg * k) >> 8;
                        cb = (cb * (256 - k) + tb * k) >> 8;
                    }
                }
                col = fb_rgb((UINT8)cr, (UINT8)cg, (UINT8)cb);
            }

            /* PlasmaOS label rotated with the disc (inverse-map local pixels) */
            {
                int lx = (int)(((INT64)dx * cs + (INT64)dy * sn) >> 14);
                int ly = (int)((-(INT64)dx * sn + (INT64)dy * cs) >> 14);

                if (lx >= -tw / 2 && lx < tw - tw / 2 && ly >= ty0 && ly < ty1) {
                    int sx = lx + tw / 2;
                    int sy = ly - ty0;
                    int ci = sx / (6 * (int)scale);
                    int rem = sx - ci * 6 * (int)scale;
                    int rowg = sy / (int)scale;

                    if (ci >= 0 && ci < n && rem < 5 * (int)scale && rowg >= 0 && rowg < 7) {
                        int colg = rem / (int)scale;

                        if (FONT[glyph_index(label[ci])][colg] & (1u << rowg))
                            col = fb_rgb(14, 22, 48);
                    }
                }
            }

            row[px] = col;
        }
    }
    fb_dirty = 1;
    gfx_present_rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

static void boot_splash(void)
{
    const UINT64 four_s = 4772728ULL;           /* 4.000 s * 1.193182 MHz */
    UINT32 prev, frames = 0;
    UINT64 cyc = 0, frame_at = 0;

    /* PIT channel 0: mode 2, divisor 65535 -> wrap every 54.9 ms */
    outb(0x43, 0x34);
    outb(0x40, 0xFF);
    outb(0x40, 0xFF);

    slog("[boot] splash: spinning CD, 4s\n");

    /* wallpaper first so the disc can be presented in a small rectangle */
    for (UINT32 y = 0; y < bi->fb_height; y++)
        fb_rect(0, y, bi->fb_width, 1, splash_bg(y));
    gfx_present();

    prev = pit_latch();
    for (;;) {
        UINT32 cur = pit_latch();
        UINT32 d = prev >= cur ? prev - cur : prev + 65535u - cur;

        cyc += d;
        prev = cur;
        if (cyc >= four_s) break;
        if (cyc >= frame_at) {
            UINT32 ms = (UINT32)(cyc / 1193ULL);

            splash_draw(ms);
            frames++;
            frame_at = cyc + 19000u;           /* ~16 ms between frames */
        }
    }
    slog("[boot] splash done ");
    slog_dec(frames);
    slog(" frames\n");
}

/* ---- desktop ---- */

static UINT8 cmos_read(UINT8 reg)
{
    outb(0x70, (UINT8)(0x80 | reg));
    return inb(0x71);
}

static void rtc_read_time(UINT32 *hh, UINT32 *mm, UINT32 *ss)
{
    UINT8 s = 0, m = 0, h = 0, b, pm;

    for (int tries = 0; tries < 3; tries++) {
        UINT8 s2;

        s = cmos_read(0x00);
        m = cmos_read(0x02);
        h = cmos_read(0x04);
        s2 = cmos_read(0x00);
        if (s == s2) break;
    }
    b = cmos_read(0x0B);
    pm = (UINT8)(h & 0x80);
    h &= 0x7F;
    if (!(b & 0x04)) {                           /* BCD */
        s = (UINT8)((s >> 4) * 10 + (s & 0x0F));
        m = (UINT8)((m >> 4) * 10 + (m & 0x0F));
        h = (UINT8)((h >> 4) * 10 + (h & 0x0F));
    }
    if (!(b & 0x02)) h = (UINT8)((h % 12) + (pm ? 12 : 0));   /* 12-hour clock */
    *hh = h > 23 ? 0 : h;
    *mm = m > 59 ? 0 : m;
    *ss = s > 59 ? 0 : s;
}

static void rtc_read_date(UINT32 *yy, UINT32 *mo, UINT32 *dd)
{
    UINT8 d = 1, mon = 1, y = 0, b;

    for (int tries = 0; tries < 3; tries++) {
        UINT8 d2;

        d = cmos_read(0x07);
        mon = cmos_read(0x08);
        y = cmos_read(0x09);
        d2 = cmos_read(0x07);
        if (d == d2) break;
    }
    b = cmos_read(0x0B);
    if (!(b & 0x04)) {
        d = (UINT8)((d >> 4) * 10 + (d & 0x0F));
        mon = (UINT8)((mon >> 4) * 10 + (mon & 0x0F));
        y = (UINT8)((y >> 4) * 10 + (y & 0x0F));
    }
    *yy = (UINT32)(2000 + y);
    *mo = (mon >= 1 && mon <= 12) ? mon : 1;
    *dd = (d >= 1 && d <= 31) ? d : 1;
}

/* "HH:MM:SS" from the firmware realtime clock; bad readings fall back to the
 * tick counter so the taskbar clock always shows something sane */
static void clock_text(char *out)
{
    UINT32 hh, mm, ss;

    rtc_read_time(&hh, &mm, &ss);
    if (hh > 23 || mm > 59 || ss > 59) {         /* nonsense: show uptime */
        UINT64 t = ticks / 100;

        hh = (UINT32)((t / 3600) % 24);
        mm = (UINT32)((t / 60) % 60);
        ss = (UINT32)(t % 60);
    }
    out[0] = (char)('0' + hh / 10);
    out[1] = (char)('0' + hh % 10);
    out[2] = ':';
    out[3] = (char)('0' + mm / 10);
    out[4] = (char)('0' + mm % 10);
    out[5] = ':';
    out[6] = (char)('0' + ss / 10);
    out[7] = (char)('0' + ss % 10);
    out[8] = 0;
}

static void draw_title_box(UINT32 x, UINT32 y, UINT32 bg, UINT32 fg)
{
    fb_rect(x, y, 20, 18, bg);
    fb_rect(x, y, 20, 2, fg);
    fb_rect(x, y + 16, 20, 2, fg);
    fb_rect(x, y, 2, 18, fg);
    fb_rect(x + 18, y, 2, 18, fg);
}

static void wm_title_text(UINT32 x, UINT32 y, const char *str, UINT32 scale, UINT32 color)
{
    while (*str) {
        draw_glyph(*str, x, y, scale, color);
        x += 6 * scale;
        str++;
    }
}

/* shared frame + title bar + minimize/maximize/close boxes for every app */
static void wm_draw_frame(int app, const char *title, UINT32 accent)
{
    UINT32 tx, ty, tw, th, minx, maxx, closex;

    app_rect(app, &tx, &ty, &tw, &th);
    fb_rect(tx - 4, ty - 4, tw + 8, th + 8, fb_rgb(18, 18, 44));
    fb_rect(tx, ty, tw, th, fb_rgb(10, 10, 20));
    fb_rect(tx, ty, tw, 34, fb_rgb(28, 28, 62));
    fb_rect(tx, ty + 34, tw, 2, accent);
    fb_rect(tx, ty + 36, 2, th - 36, fb_rgb(46, 46, 92));
    fb_rect(tx + tw - 2, ty + 36, 2, th - 36, fb_rgb(46, 46, 92));
    fb_rect(tx, ty + th - 2, tw, 2, fb_rgb(46, 46, 92));
    wm_title_text(tx + 14, ty + 10, title, 2, fb_rgb(200, 220, 255));

    title_btn_rects(tx, ty, tw, &minx, &maxx, &closex);
    draw_title_box(minx, ty + 8, fb_rgb(28, 28, 62), fb_rgb(150, 170, 220));
    draw_title_box(maxx, ty + 8, fb_rgb(28, 28, 62), fb_rgb(150, 170, 220));
    draw_title_box(closex, ty + 8, fb_rgb(28, 28, 62), fb_rgb(150, 170, 220));
    fb_rect(minx + 5, ty + 16, 10, 2, fb_rgb(200, 220, 255));
    fb_rect(maxx + 5, ty + 12, 10, 2, fb_rgb(200, 220, 255));
    fb_rect(maxx + 5, ty + 12, 2, 10, fb_rgb(200, 220, 255));
    fb_rect(maxx + 13, ty + 12, 2, 10, fb_rgb(200, 220, 255));
    fb_rect(maxx + 5, ty + 20, 10, 2, fb_rgb(200, 220, 255));
    for (UINT32 i = 0; i < 10; i++) {
        fb_rect(closex + 5 + i, ty + 12 + i, 2, 2, fb_rgb(255, 140, 140));
        fb_rect(closex + 14 - i, ty + 12 + i, 2, 2, fb_rgb(255, 140, 140));
    }
}

static void wallpaper_rgb(int theme, UINT32 y, UINT32 h, UINT8 *r, UINT8 *g, UINT8 *b)
{
    UINT32 t = h ? (UINT32)((UINT64)y * 100 / h) : 0;

    if (theme == 1) {          /* Ocean */
        *r = (UINT8)(4 + t * 10 / 100);
        *g = (UINT8)(22 + t * 58 / 100);
        *b = (UINT8)(38 + t * 50 / 100);
    } else if (theme == 2) {   /* Sunset */
        *r = (UINT8)(40 + t * 42 / 100);
        *g = (UINT8)(10 + t * 24 / 100);
        *b = (UINT8)(45 + t * 18 / 100);
    } else if (theme == 3) {   /* Forest */
        *r = (UINT8)(6 + t * 12 / 100);
        *g = (UINT8)(22 + t * 36 / 100);
        *b = (UINT8)(18 + t * 18 / 100);
    } else {                   /* Midnight */
        *r = (UINT8)(8 + t * 14 / 100);
        *g = (UINT8)(10 + t * 10 / 100);
        *b = (UINT8)(26 + t * 34 / 100);
    }
}

static void desktop_draw(void)
{
    UINT32 w = bi->fb_width, h = bi->fb_height;
    UINT32 sx = cur_x, sy = cur_y, sc = text_color, ss = text_scale;

    /* wallpaper: a vertical gradient, band by band (clamped to clip if partial) */
    int wy0 = gfx_clip_on ? gfx_clip_y0 : 0;
    int wy1 = gfx_clip_on ? gfx_clip_y1 : (int)h;

    if (wy0 < 0) wy0 = 0;
    if (wy1 > (int)h) wy1 = (int)h;
    for (int y = wy0; y < wy1; y++) {
        UINT8 r, g, b;

        wallpaper_rgb(wallpaper_theme, (UINT32)y, h, &r, &g, &b);
        fb_rect(0, (UINT32)y, w, 1, fb_rgb(r, g, b));
    }

    /* taskbar */
    fb_rect(0, h - PANEL_H, w, 2, fb_rgb(0, 190, 255));
    fb_rect(0, h - PANEL_H + 2, w, PANEL_H - 2, fb_rgb(16, 16, 38));

    /* layered windows, bottom to top; terminal text is drawn in its layer so
     * a window in front correctly covers it */
    for (int zi = 0; zi < APP_N; zi++) {
        int app = wm_z[zi];

        if (!app_visible(app)) continue;
        if (app == APP_BROWSER) {
            browser_draw_window();
        } else if (app == APP_WIFI) {
            wifi_draw_window();
        } else if (app == APP_SETTINGS) {
            settings_draw_window();
        } else {
            wm_draw_frame(APP_TERM, "Terminal", fb_rgb(0, 190, 255));
            console_redraw();
        }
    }
    if (launcher_open) launcher_draw();

    cur_x = sx; cur_y = sy; text_color = sc; text_scale = ss;
}

static void taskbar_app_icon(int app, UINT32 bx, UINT32 by, UINT32 edge, UINT32 body, int lit)
{
    if (app == APP_TERM) {
        fb_rect(bx + 12, by + 11, 18, 14, lit ? fb_rgb(160, 220, 255) : fb_rgb(90, 100, 140));
        fb_rect(bx + 14, by + 13, 14, 10, body);
        fb_rect(bx + 16, by + 16, 2, 2, edge);
        fb_rect(bx + 18, by + 18, 2, 2, edge);
        fb_rect(bx + 16, by + 20, 2, 2, edge);
    } else if (app == APP_BROWSER) {
        UINT32 ic = lit ? fb_rgb(160, 220, 255) : fb_rgb(90, 100, 140);

        fb_rect(bx + 12, by + 11, 18, 14, ic);
        fb_rect(bx + 13, by + 13, 16, 10, body);
        fb_rect(bx + 15, by + 16, 12, 2, ic);
        fb_rect(bx + 15, by + 13, 2, 10, ic);
        fb_rect(bx + 25, by + 13, 2, 10, ic);
        fb_rect(bx + 20, by + 13, 2, 10, ic);
    } else if (app == APP_WIFI) {
        fb_rect(bx + 19, by + 22, 4, 4, edge);
        fb_rect(bx + 15, by + 18, 12, 2, edge);
        fb_rect(bx + 12, by + 14, 18, 2, edge);
    } else {                   /* settings: gear-like block with spokes */
        UINT32 ic = lit ? fb_rgb(180, 210, 255) : fb_rgb(90, 100, 140);

        fb_rect(bx + 14, by + 14, 14, 14, ic);
        fb_rect(bx + 17, by + 17, 8, 8, body);
        fb_rect(bx + 19, by + 19, 4, 4, ic);
        fb_rect(bx + 19, by + 10, 4, 4, ic);
        fb_rect(bx + 19, by + 28, 4, 4, ic);
        fb_rect(bx + 10, by + 19, 4, 4, ic);
        fb_rect(bx + 28, by + 19, 4, 4, ic);
    }
}

static void panel_text(void)
{
    UINT32 sx = cur_x, sy = cur_y, sc = text_color, ss = text_scale;
    UINT32 w = bi->fb_width, h = bi->fb_height;
    UINT32 bx, by, bw, bh;
    char clock[9];
    int order[APP_N];
    int n = taskbar_order_apps(order);

    fb_rect(0, h - PANEL_H + 2, w, PANEL_H - 2, fb_rgb(16, 16, 38));

    /* launcher button (PLASMA OS wordmark); clicking it toggles the launcher */
    if (launcher_open) fb_rect(0, h - PANEL_H + 2, 190, PANEL_H - 2, fb_rgb(26, 34, 70));
    if (launcher_open) fb_rect(0, h - PANEL_H, 190, 2, fb_rgb(120, 200, 255));
    if (launcher_open) fb_rect(0, h - PANEL_H + PANEL_H - 2, 190, 2, fb_rgb(120, 200, 255));
    {
        UINT32 gx = 18, gy = h - PANEL_H + 21;
        UINT32 gc = launcher_open ? fb_rgb(190, 235, 255) : fb_rgb(150, 190, 255);

        fb_rect(gx, gy, 5, 5, gc);
        fb_rect(gx + 8, gy, 5, 5, gc);
        fb_rect(gx, gy + 8, 5, 5, gc);
        fb_rect(gx + 8, gy + 8, 5, 5, gc);
    }
    wm_title_text(42, h - PANEL_H + 21, "Plasma OS", 2, launcher_open ? fb_rgb(225, 242, 255) : fb_rgb(190, 220, 255));

    /* one taskbar button per open app, oldest-opened first */
    for (int i = 0; i < n; i++) {
        int app = order[i];
        UINT32 edge, body;
        int lit = app_visible(app);
        int conn = (app == APP_WIFI && wifi_is_connected());

        if (!taskbar_app_btn(app, &bx, &by, &bw, &bh)) continue;
        if (app == APP_WIFI) {
            edge = lit ? fb_rgb(0, 190, 255) : (conn ? fb_rgb(70, 230, 140) : fb_rgb(60, 72, 108));
        } else {
            edge = lit ? fb_rgb(0, 190, 255) : fb_rgb(60, 72, 108);
        }
        if (focused == app && lit) edge = fb_rgb(120, 225, 255);
        body = lit ? fb_rgb(30, 30, 70) : fb_rgb(22, 22, 46);
        fb_rect(bx, by, bw, 2, edge);
        fb_rect(bx, by + bh - 2, bw, 2, edge);
        fb_rect(bx, by, 2, bh, edge);
        fb_rect(bx + bw - 2, by, 2, bh, edge);
        fb_rect(bx + 2, by + 2, bw - 4, bh - 4, body);
        taskbar_app_icon(app, bx, by, edge, body, lit);
        wm_title_text(bx + 38, by + 13, app_title(app), 2,
                      lit ? fb_rgb(220, 235, 255) : (conn ? fb_rgb(160, 245, 195) : fb_rgb(120, 132, 168)));
    }

    clock_text(clock);
    text_scale = 3;
    cur_x = w - 24 - 8 * 6 * 3;          /* right aligned HH:MM:SS */
    cur_y = h - PANEL_H + 17;
    text_color = fb_rgb(130, 150, 190);
    print(clock);

    cur_x = sx; cur_y = sy; text_color = sc; text_scale = ss;
}

/* ---- software cursor ---- */

#define CUR_W 12
#define CUR_H 18

static const char CURSOR[CUR_H][CUR_W + 1] = {
    "oo..........",
    "o#o.........",
    "o##o........",
    "o###o.......",
    "o####o......",
    "o#####o.....",
    "o######o....",
    "o#######o...",
    "o########o..",
    "o#########o.",
    "o##########o",
    "o#####oooooo",
    "o##o##o.....",
    "o#o.o##o....",
    "oo...o##o...",
    "......o##o..",
    ".......o##o.",
    "........oo..",
};

static int cur_drawn, cur_px, cur_py;
static UINT32 cursor_save[CUR_H][CUR_W];

static void cursor_restore(void)
{
    UINT32 *base = (UINT32 *)(UINTN)bi->fb_base;
    UINT32 stride = bi->fb_stride;

    if (!cur_drawn) return;
    for (int r = 0; r < CUR_H; r++) {
        int py = cur_py + r;

        if (py < 0 || py >= (int)bi->fb_height) continue;
        for (int c = 0; c < CUR_W; c++) {
            int px = cur_px + c;

            if (px < 0 || px >= (int)bi->fb_width) continue;
            base[(UINT64)py * stride + px] = cursor_save[r][c];
        }
    }
    cur_drawn = 0;
}

static void cursor_draw(void)
{
    UINT32 *base = (UINT32 *)(UINTN)bi->fb_base;
    UINT32 stride = bi->fb_stride;
    int mx = mouse_x, my = mouse_y;

    cursor_restore();

    /* the tip can sit on the last pixel; the sprite is clipped at the edges
     * so an absolute pointer matches the host pointer 1:1 across the screen */
    if (mx > (int)bi->fb_width - 1) mx = (int)bi->fb_width - 1;
    if (my > (int)bi->fb_height - 1) my = (int)bi->fb_height - 1;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;

    for (int r = 0; r < CUR_H; r++) {
        int py = my + r;

        if (py < 0 || py >= (int)bi->fb_height) continue;
        for (int c = 0; c < CUR_W; c++) {
            char ch = CURSOR[r][c];
            int px = mx + c;
            UINT32 *p;

            if (px < 0 || px >= (int)bi->fb_width) continue;
            p = &base[(UINT64)py * stride + px];
            cursor_save[r][c] = *p;
            if (ch == 'o') *p = 0x00000000;
            else if (ch == '#') *p = 0x00FFFFFF;
        }
    }
    cur_px = mx;
    cur_py = my;
    cur_drawn = 1;
}

/* ---- window manager: focus/z-order, controls, taskbar, drag ---- */
static void window_repaint(void)
{
    cursor_restore();
    desktop_draw();
    panel_text();
    cursor_draw();
    gfx_present();
}

/* Repaint only a screen rectangle (used while dragging windows). */
static void window_repaint_rect(UINT32 rx, UINT32 ry, UINT32 rw, UINT32 rh)
{
    if (!rw || !rh) return;
    if (rx >= bi->fb_width || ry >= bi->fb_height) return;
    if (rx + rw > bi->fb_width) rw = bi->fb_width - rx;
    if (ry + rh > bi->fb_height) rh = bi->fb_height - ry;
    int ocx = cur_px, ocy = cur_py, had = cur_drawn;

    cursor_restore();
    gfx_clip_set((int)rx, (int)ry, (int)rw, (int)rh);
    desktop_draw();
    panel_text();
    gfx_clip_reset();
    cursor_draw();
    gfx_present_rect(rx, ry, rw, rh);
    if (had) gfx_present_rect((UINT32)ocx, (UINT32)ocy, CUR_W, CUR_H);
    if (cur_drawn) gfx_present_rect((UINT32)cur_px, (UINT32)cur_py, CUR_W, CUR_H);
    fb_dirty = 0;
}

/* Repaint only the taskbar strip (clock tick). */
static void panel_repaint(void)
{
    UINT32 w = bi->fb_width, h = bi->fb_height, y0 = h - PANEL_H;
    int ocx = cur_px, ocy = cur_py, had = cur_drawn;

    cursor_restore();
    gfx_clip_set(0, (int)y0, (int)w, PANEL_H);
    panel_text();
    gfx_clip_reset();
    cursor_draw();
    gfx_present_rect(0, y0, w, PANEL_H);
    if (had) gfx_present_rect((UINT32)ocx, (UINT32)ocy, CUR_W, CUR_H);
    if (cur_drawn) gfx_present_rect((UINT32)cur_px, (UINT32)cur_py, CUR_W, CUR_H);
    fb_dirty = 0;
}

static void wm_app_init(int app)
{
    if (app == APP_BROWSER) browser_open();
    else if (app == APP_WIFI) wifi_open();
    else if (app == APP_SETTINGS) settings_open();
}

/* launch/open an app (from the launcher, shell command or taskbar) */
static void wm_launch_app(int app)
{
    if (app < 0 || app >= APP_N) return;
    if (!wins[app].open) {
        wins[app].open = 1;
        wins[app].min = 0;
        wm_open_seq[app] = ++wm_open_counter;
        wm_bring_front(app);
        focused = app;
        wm_app_init(app);
        slog("[wm] ");
        slog(app_key(app));
        slog(" open\n");
        window_repaint();
    } else if (wins[app].min) {
        wins[app].min = 0;
        wm_bring_front(app);
        focused = app;
        slog("[wm] ");
        slog(app_key(app));
        slog(" restore\n");
        window_repaint();
    } else if (focused != app) {
        wm_bring_front(app);
        focused = app;
        slog("[wm] ");
        slog(app_key(app));
        slog(" -> front\n");
        window_repaint();
    } else {
        slog("[wm] ");
        slog(app_key(app));
        slog(" -> ignored\n");
    }
}

static void wm_taskbar_click(int app)
{
    if (!wins[app].open) return;
    if (wins[app].min) {
        wins[app].min = 0;
        wm_bring_front(app);
        focused = app;
        slog("[wm] ");
        slog(app_key(app));
        slog(" restore\n");
        window_repaint();
    } else if (focused != app) {
        wm_bring_front(app);
        focused = app;
        slog("[wm] ");
        slog(app_key(app));
        slog(" -> front\n");
        window_repaint();
    } else {
        slog("[wm] ");
        slog(app_key(app));
        slog(" -> ignored\n");
    }
}

static int wm_hit_window(int mx, int my)
{
    for (int zi = APP_N - 1; zi >= 0; zi--) {
        int app = wm_z[zi];
        UINT32 tx, ty, tw, th;

        if (!app_visible(app)) continue;
        app_rect(app, &tx, &ty, &tw, &th);
        if (mx >= (int)tx - 4 && mx < (int)(tx + tw) + 4 &&
            my >= (int)ty - 4 && my < (int)(ty + th) + 4)
            return app;
    }
    return -1;
}

static void wm_close_app(int app)
{
    wins[app].open = 0;
    wins[app].min = 0;
    win_drag = 0;
    slog("[wm] ");
    slog(app_key(app));
    slog(" close\n");
    if (app == APP_WIFI && wifi_is_connected()) slog("[wifi] connection kept in background\n");
    wm_refocus();
    window_repaint();
}

static void wm_minimize_app(int app)
{
    wins[app].min = 1;
    win_drag = 0;
    slog("[wm] ");
    slog(app_key(app));
    slog(" minimize\n");
    wm_refocus();
    window_repaint();
}

static void wm_maximize_app(int app)
{
    wins[app].max = !wins[app].max;
    win_drag = 0;
    slog("[wm] ");
    slog(app_key(app));
    slog(" maximize ");
    slog_dec((UINT64)wins[app].max);
    slog("\n");
    if (app == APP_BROWSER) browser_reflow();
    else if (app == APP_WIFI) wifi_relayout();
    else if (app == APP_SETTINGS) settings_relayout();
    window_repaint();
}

static void window_mouse_update(void)
{
    int pressed = mouse_btn && !drag_btn_prev;
    int was_drag = win_drag;
    int moved = 0;
    UINT32 drag_ox = 0, drag_oy = 0, drag_ow = 0, drag_oh = 0;

    drag_btn_prev = mouse_btn;

    if (pressed) {
        UINT32 bx, by, bw, bh;

        gui_tap = 0;
        /* the launcher overlay is above everything */
        if (launcher_mouse_press(mouse_x, mouse_y)) {
            drag_btn_prev = mouse_btn;
            return;
        }
        /* taskbar launcher button (left wordmark area) */
        if (mouse_x >= 0 && mouse_x < 190 &&
            mouse_y >= (int)(bi->fb_height - PANEL_H)) {
            launcher_toggle();
            drag_btn_prev = mouse_btn;
            return;
        }
        /* taskbar buttons exist only for open apps, sorted by open order */
        for (int a = 0; a < APP_N; a++) {
            if (!wins[a].open) continue;
            if (!taskbar_app_btn(a, &bx, &by, &bw, &bh)) continue;
            if (mouse_x >= (int)bx && mouse_x < (int)(bx + bw) &&
                mouse_y >= (int)by && mouse_y < (int)(by + bh)) {
                wm_taskbar_click(a);
                drag_btn_prev = mouse_btn;
                return;
            }
        }

        {
            int hit = wm_hit_window(mouse_x, mouse_y);

            if (hit >= 0) {
                if (hit != focused) {
                    /* clicking a window behind brings it to the front */
                    wm_bring_front(hit);
                    focused = hit;
                    win_drag = 0;
                    slog("[wm] focus ");
                    slog(app_key(hit));
                    slog("\n");
                    window_repaint();
                    drag_btn_prev = mouse_btn;
                    return;
                }

                {
                    UINT32 tx, ty, tw, th, minx, maxx, closex;

                    app_rect(hit, &tx, &ty, &tw, &th);
                    title_btn_rects(tx, ty, tw, &minx, &maxx, &closex);
                    if (mouse_y >= (int)(ty + 6) && mouse_y < (int)(ty + 28)) {
                        if (mouse_x >= (int)closex && mouse_x < (int)(closex + 20)) {
                            wm_close_app(hit);
                            drag_btn_prev = mouse_btn;
                            return;
                        }
                        if (mouse_x >= (int)maxx && mouse_x < (int)(maxx + 20)) {
                            wm_maximize_app(hit);
                            drag_btn_prev = mouse_btn;
                            return;
                        }
                        if (mouse_x >= (int)minx && mouse_x < (int)(minx + 20)) {
                            wm_minimize_app(hit);
                            drag_btn_prev = mouse_btn;
                            return;
                        }
                    }
                    if (!wins[hit].max &&
                        mouse_x >= (int)tx && mouse_x < (int)(tx + tw) &&
                        mouse_y >= (int)ty && mouse_y < (int)(ty + 34)) {
                        win_drag = hit + 1;
                        drag_off_x = mouse_x - (int)tx;
                        drag_off_y = mouse_y - (int)ty;
                    } else if (hit == APP_WIFI) {
                        wifi_click(mouse_x, mouse_y);
                    } else if (hit == APP_BROWSER) {
                        browser_click((UINT32)mouse_x, (UINT32)mouse_y);
                    } else if (hit == APP_SETTINGS) {
                        settings_click(mouse_x, mouse_y);
                    }
                }
            }
        }
    }

    if (!mouse_btn) win_drag = 0;
    if (was_drag && !win_drag) {
        int app = was_drag - 1;

        slog("[wm] window dropped at ");
        slog_dec((UINT64)wins[app].x);
        slog(",");
        slog_dec((UINT64)wins[app].y);
        slog("\n");
    }
    if (!win_drag) return;

    {
        int app = win_drag - 1;
        UINT32 tx, ty, tw, th;
        int nx, ny, max_x, max_y;

        app_rect(app, &tx, &ty, &tw, &th);
        drag_ox = tx; drag_oy = ty; drag_ow = tw; drag_oh = th;
        nx = mouse_x - drag_off_x;
        ny = mouse_y - drag_off_y;
        max_x = (int)bi->fb_width - (int)tw;
        if (max_x < 0) max_x = 0;
        max_y = (int)bi->fb_height - PANEL_H - (int)th;
        if (max_y < 0) max_y = 0;
        if (nx > max_x) nx = max_x;
        if (nx < 0) nx = 0;
        if (ny > max_y) ny = max_y;
        if (ny < 0) ny = 0;
        if (nx != wins[app].x || ny != wins[app].y) {
            wins[app].x = nx;
            wins[app].y = ny;
            moved = 1;
        }
    }
    if (moved) {
        int app = win_drag - 1;
        UINT32 ntx, nty, ntw, nth;

        app_rect(app, &ntx, &nty, &ntw, &nth);
        int x0 = (int)(drag_ox < ntx ? drag_ox : ntx) - 4;
        int y0 = (int)(drag_oy < nty ? drag_oy : nty) - 4;
        int x1 = (int)((drag_ox + drag_ow) > (ntx + ntw) ? (drag_ox + drag_ow) : (ntx + ntw)) + 4;
        int y1 = (int)((drag_oy + drag_oh) > (nty + nth) ? (drag_oy + drag_oh) : (nty + nth)) + 4;

        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int)bi->fb_width) x1 = (int)bi->fb_width;
        if (y1 > (int)bi->fb_height) y1 = (int)bi->fb_height;
        if (x1 > x0 && y1 > y0)
            window_repaint_rect((UINT32)x0, (UINT32)y0, (UINT32)(x1 - x0), (UINT32)(y1 - y0));
    }
}

/* ---- PS/2 mouse (IRQ12) ---- */

static UINT8 mouse_byte[4];
static int mouse_idx;
static int mouse_packet_len = 3;
static int vt_ready;                 /* virtio-tablet absolute pointer is live */

static void mouse_wait_write(void)
{
    for (UINT64 i = 0; i < 1000000; i++)
        if (!(inb(0x64) & 0x02)) return;
}

static UINT8 mouse_read(void)
{
    for (UINT64 i = 0; i < 1000000; i++)
        if (inb(0x64) & 0x01) return inb(0x60);
    return 0;
}

static void mouse_cmd(UINT8 cmd)
{
    UINT8 ack;

    mouse_wait_write(); outb(0x64, 0xD4);
    mouse_wait_write(); outb(0x60, cmd);
    ack = mouse_read();                  /* ACK */
    if (ack != 0xFA) {
        slog("[mouse] command ");
        slog_dec(cmd);
        slog(" answered ");
        slog_dec(ack);
        slog("\n");
    }
    (void)ack;
}

static UINT8 mouse_cmd_reply(UINT8 cmd)
{
    UINT8 ack;

    mouse_wait_write(); outb(0x64, 0xD4);
    mouse_wait_write(); outb(0x60, cmd);
    ack = mouse_read();                  /* ACK */
    if (ack != 0xFA) {
        slog("[mouse] command ");
        slog_dec(cmd);
        slog(" answered ");
        slog_dec(ack);
        slog("\n");
    }
    return mouse_read();                 /* the reply byte */
}

static void mouse_init(void)
{
    UINT8 cfg = 0;

    mouse_x = (int)bi->fb_width / 2;
    mouse_y = (int)bi->fb_height / 2;

    outb(0x64, 0xA8);                            /* enable the aux port */

    /* The firmware can exit with the last keystroke (usually the Enter break
     * code from typing 'plasma') still sitting in the i8042 output buffer.
     * Reading the config byte would pick that scancode up instead of the
     * reply and then write it back as the config, which clears the keyboard
     * IRQ/clock bits and kills typing in the kernel. Flush first, reject any
     * reply with bit 7 set (break codes are >= 0x80, config bytes are not),
     * and force the keyboard+mouse enable bits regardless of what came back. */
    for (int tries = 0; tries < 4; tries++) {
        for (int i = 0; i < 64; i++) {
            if (!(inb(0x64) & 0x01)) break;
            (void)inb(0x60);
        }
        mouse_wait_write(); outb(0x64, 0x20);    /* read config */
        cfg = mouse_read();
        if (!(cfg & 0x80)) break;
    }
    cfg |= 0x01;                                 /* keyboard IRQ on */
    cfg &= (UINT8)~0x10;                         /* keyboard clock on */
    cfg |= 0x40;                                 /* set-1 translation on */
    cfg |= 0x02;                                 /* IRQ12 on */
    cfg &= (UINT8)~0x20;                         /* aux clock on */
    mouse_wait_write(); outb(0x64, 0x60);
    mouse_wait_write(); outb(0x60, cfg);

    mouse_cmd(0xF6);                             /* set defaults */

    /* IntelliMouse handshake: sample rate 200, 100, 80 then read the id.
     * id 3 (or 4 for 5 buttons) means 4-byte packets with a wheel nibble. */
    mouse_cmd(0xF3); mouse_cmd(200);
    mouse_cmd(0xF3); mouse_cmd(100);
    mouse_cmd(0xF3); mouse_cmd(80);
    {
        UINT8 id = mouse_cmd_reply(0xF2);

        if (id == 3 || id == 4) {
            mouse_packet_len = 4;
            slog("[mouse] intellimouse wheel, 4-byte packets\n");
        } else {
            slog("[mouse] plain ps/2 mouse, 3-byte packets\n");
        }
    }

    mouse_cmd(0xF4);                             /* enable reporting */
    for (int i = 0; i < 32; i++) {               /* drain any queued bytes */
        if (!(inb(0x64) & 0x01)) break;
        (void)inb(0x60);
    }
    slog("[mouse] ps/2 mouse streaming, polled from the main loop\n");
}

/* One byte of a 3-byte ps/2 packet. The controller holds the byte in its
 * shared output buffer, so while one is pending the keyboard queue is
 * blocked too - something has to drain it, which is why we poll. */
static void mouse_feed(UINT8 b)
{
    if (mouse_idx == 0 && !(b & 0x08)) return;           /* resync on a stray byte */
    mouse_byte[mouse_idx++] = b;

    if (mouse_idx == mouse_packet_len) {
        UINT8 f = mouse_byte[0];
        int dx = (int)mouse_byte[1] - ((f & 0x10) ? 256 : 0);
        int dy = (int)mouse_byte[2] - ((f & 0x20) ? 256 : 0);
        int wheel = 0;

        if (mouse_packet_len == 4) {
            int z = (int)(mouse_byte[3] & 0x0F);     /* signed 4-bit wheel */

            if (z & 0x08) z -= 16;
            /* ps/2 sends -1 for wheel up (Linux negates it too: REL_WHEEL
             * positive = up); console_scroll wants + = up/older */
            wheel = -z;
        }
        mouse_idx = 0;
        mouse_x += dx;                               /* 0xF6 left it at 1:1 */
        mouse_y -= dy;                               /* ps/2 y grows upwards */
        if (mouse_x < 0) mouse_x = 0;
        if (mouse_y < 0) mouse_y = 0;
        if (mouse_x > (int)bi->fb_width - 1) mouse_x = (int)bi->fb_width - 1;
        if (mouse_y > (int)bi->fb_height - 1) mouse_y = (int)bi->fb_height - 1;
        mouse_packets++;
        mouse_moved = 1;
        mouse_btn = mouse_byte[0] & 1;
        /* with a virtio-tablet both devices see wheel buttons: the tablet
         * reports REL_WHEEL, so the ps/2 copy is dropped to avoid 2x scroll */
        if (wheel && !vt_ready) input_wheel(wheel);   /* 1 wheel notch = 1 line */
    }
}

/* Called from the main loop (it wakes on the 100 Hz timer). Only aux bytes are
 * consumed here: a keyboard byte stays put for the keyboard IRQ. */
static void mouse_poll(void)
{
    for (int i = 0; i < 8; i++) {
        UINT8 st = inb(0x64);

        if (!(st & 0x01) || !(st & 0x20)) break;
        mouse_feed(inb(0x60));
    }
}

/* ---- virtio-input tablet: absolute pointer (QEMU virtio-tablet-pci) ----
 * With a tablet the host pointer position arrives in absolute device
 * coordinates, so the cursor sits exactly under the host pointer instead of
 * starting centred and moving relative. Only the modern virtio-pci transport
 * is done here: walk the PCI vendor capabilities, set up one virtqueue (the
 * eventq), prefill receive descriptors and poll the used ring. */
static UINT32 vt_max_x = 0x7FFF, vt_max_y = 0x7FFF;
static UINT32 vt_min_x, vt_min_y;
static UINT32 vt_raw_x, vt_raw_y;
static UINT16 vt_qsize, vt_last_used;
static UINT64 vt_slots, vt_notify_addr;
static volatile UINT16 *vt_avail;
static volatile UINT16 *vt_used;
static int vt_logged;

typedef struct {
    UINT64 addr;
    UINT32 len;
    UINT16 flags;
    UINT16 next;
} VT_DESC;

static UINT32 vt_r32(UINT64 b, UINT32 o) { return *(volatile UINT32 *)(UINTN)(b + o); }
static UINT16 vt_r16(UINT64 b, UINT32 o) { return *(volatile UINT16 *)(UINTN)(b + o); }
static UINT8  vt_r8 (UINT64 b, UINT32 o) { return *(volatile UINT8  *)(UINTN)(b + o); }
static void vt_w32(UINT64 b, UINT32 o, UINT32 v) { *(volatile UINT32 *)(UINTN)(b + o) = v; }
static void vt_w16(UINT64 b, UINT32 o, UINT16 v) { *(volatile UINT16 *)(UINTN)(b + o) = v; }
static void vt_w8 (UINT64 b, UINT32 o, UINT8  v) { *(volatile UINT8  *)(UINTN)(b + o) = v; }
static void vt_w64(UINT64 b, UINT32 o, UINT64 v) { *(volatile UINT64 *)(UINTN)(b + o) = v; }

static UINT64 vt_bar_base(UINT8 dev, UINT8 fn, UINT8 bar)
{
    UINT32 lo = pci_read32(dev, fn, (UINT8)(0x10 + bar * 4));
    UINT64 base;

    if (lo & 1) return 0;                        /* I/O BAR, not MMIO */
    base = (UINT64)(lo & ~0xFu);
    if ((lo & 0x6) == 0x4) {                     /* 64-bit BAR */
        UINT32 hi = pci_read32(dev, fn, (UINT8)(0x10 + (bar + 1) * 4));

        base |= (UINT64)hi << 32;
    }
    return base;
}

static void vt_notify(void)
{
    *(volatile UINT16 *)(UINTN)vt_notify_addr = 0;
}

static void virtio_input_event(UINT16 type, UINT16 code, UINT32 value)
{
    if (type == 3) {                             /* EV_ABS */
        UINT32 xr, yr;
        int nx, ny;

        if (code == 0) vt_raw_x = value;         /* ABS_X */
        else if (code == 1) vt_raw_y = value;    /* ABS_Y */
        else return;

        xr = vt_raw_x > vt_min_x ? vt_raw_x - vt_min_x : 0;
        yr = vt_raw_y > vt_min_y ? vt_raw_y - vt_min_y : 0;
        nx = (int)((UINT64)xr * (bi->fb_width - 1) / (vt_max_x ? vt_max_x : 1));
        ny = (int)((UINT64)yr * (bi->fb_height - 1) / (vt_max_y ? vt_max_y : 1));
        if (nx < 0) nx = 0;
        if (ny < 0) ny = 0;
        if (nx != mouse_x || ny != mouse_y) {
            mouse_x = nx;
            mouse_y = ny;
            mouse_moved = 1;
            if (!vt_logged) {
                vt_logged = 1;
                slog("[tablet] moved to ");
                slog_dec((UINT64)mouse_x);
                slog(",");
                slog_dec((UINT64)mouse_y);
                slog("\n");
            }
        }
    } else if (type == 2) {                      /* EV_REL */
        if (code == 8 && value) input_wheel((int)value);   /* REL_WHEEL */
    } else if (type == 1) {                      /* EV_KEY */
        if (code == 0x110) mouse_btn = value ? 1 : 0;   /* BTN_LEFT */
    }
}

static void virtio_input_poll(void)
{
    UINT16 uidx;

    if (!vt_ready) return;
    __asm__ __volatile__("" ::: "memory");
    uidx = vt_used[1];                           /* used.idx */
    while (vt_last_used != uidx) {
        volatile UINT32 *elem = (volatile UINT32 *)(vt_used + 2)
                                + (UINT32)(vt_last_used % vt_qsize) * 2;
        UINT32 id = elem[0];
        UINT64 slot;
        volatile UINT16 *ev;
        UINT16 type, code;
        UINT32 value;

        vt_last_used++;
        if (id >= vt_qsize) continue;
        slot = vt_slots + (UINT64)id * 8;
        ev = (volatile UINT16 *)(UINTN)slot;
        type = ev[0];
        code = ev[1];
        value = *(volatile UINT32 *)(UINTN)(slot + 4);
        virtio_input_event(type, code, value);
        /* hand the slot back to the device */
        vt_avail[2 + (vt_avail[1] % vt_qsize)] = (UINT16)id;
        __asm__ __volatile__("" ::: "memory");
        vt_avail[1]++;
    }
    vt_notify();
}

static void virtio_input_init(void)
{
    UINT8 dev = 0xFF, fn = 0xFF;
    UINT64 common = 0, notify = 0, devcfg = 0, base = 0;
    UINT32 notify_mult = 0;
    UINT8 cap;
    UINT16 qsize;
    VT_DESC *desc;
    UINT16 *avail, *used;

    for (int d = 0; d < 32 && dev == 0xFF; d++) {
        for (int f = 0; f < 8; f++) {
            UINT32 id = pci_read32((UINT8)d, (UINT8)f, 0x00);
            UINT16 vendor, device;

            if ((id & 0xFFFF) == 0xFFFF) { if (f == 0) break; continue; }
            vendor = (UINT16)(id & 0xFFFF);
            device = (UINT16)(id >> 16);
            if (vendor == 0x1AF4 && (device == 0x1052 || device == 0x1012)) {
                dev = (UINT8)d;
                fn = (UINT8)f;
                break;
            }
        }
    }
    if (dev == 0xFF) return;                     /* no tablet: ps/2 stays the pointer */

    /* memory space + bus master so the device can write the used ring */
    pci_write32(dev, fn, 0x04, pci_read32(dev, fn, 0x04) | 0x6);

    cap = pci_read8(dev, fn, 0x34);
    for (int guard = 0; guard < 48 && cap >= 0x40; guard++) {
        UINT8 cid = pci_read8(dev, fn, cap);
        UINT8 next = pci_read8(dev, fn, (UINT8)(cap + 1));

        if (cid == 0x09) {                       /* virtio vendor capability */
            UINT8 type = pci_read8(dev, fn, (UINT8)(cap + 3));
            UINT8 baridx = pci_read8(dev, fn, (UINT8)(cap + 4));
            UINT32 off = pci_read32(dev, fn, (UINT8)(cap + 8));

            base = vt_bar_base(dev, fn, baridx);
            if (base) {
                UINT32 len = pci_read32(dev, fn, (UINT8)(cap + 12));

                map_mmio(base, off + len);       /* 64-bit BARs sit above 4 GiB */
                if (type == 1) common = base + off;
                else if (type == 2) {
                    notify = base + off;
                    notify_mult = pci_read32(dev, fn, (UINT8)(cap + 16));
                } else if (type == 4) devcfg = base + off;
            }
        }
        cap = next;
    }
    if (!common || !notify || !devcfg) {
        slog("[tablet] virtio-input without modern PCI caps, using the ps/2 mouse\n");
        return;
    }

    /* ABS_X / ABS_Y range from the device config (VIRTIO_INPUT_CFG_ABS_INFO) */
    vt_w16(devcfg, 0, (UINT16)(0x12 | (0 << 8)));
    {
        UINT32 mn = vt_r32(devcfg, 8), mx = vt_r32(devcfg, 12);

        if (mx > mn) { vt_min_x = mn; vt_max_x = mx - mn; }
    }
    vt_w16(devcfg, 0, (UINT16)(0x12 | (1 << 8)));
    {
        UINT32 mn = vt_r32(devcfg, 8), mx = vt_r32(devcfg, 12);

        if (mx > mn) { vt_min_y = mn; vt_max_y = mx - mn; }
    }

    /* modern virtio handshake, feature word 1 bit 0 = VIRTIO_F_VERSION_1 */
    vt_w8(common, 20, 0);                        /* reset */
    vt_w8(common, 20, 1 | 2);                    /* ACK | DRIVER */
    vt_w32(common, 0, 1);
    if (!(vt_r32(common, 4) & 1)) {
        slog("[tablet] virtio-input lacks VERSION_1\n");
        vt_w8(common, 20, 1 | 2 | 128);
        return;
    }
    vt_w32(common, 8, 1);
    vt_w32(common, 12, 1);
    vt_w32(common, 8, 0);
    vt_w32(common, 12, 0);
    vt_w8(common, 20, 1 | 2 | 8);                /* FEATURES_OK */
    if (!(vt_r8(common, 20) & 8)) {
        slog("[tablet] virtio-input refused features\n");
        vt_w8(common, 20, 1 | 2 | 128);
        return;
    }

    vt_w16(common, 22, 0);                       /* queue 0 = eventq */
    qsize = vt_r16(common, 24);
    if (qsize < 2 || qsize > 256) {
        slog("[tablet] virtio-input odd queue size\n");
        return;
    }
    vt_qsize = qsize;
    vt_w16(common, 24, qsize);
    desc = (VT_DESC *)kmalloc_pages((qsize * 16 + 4095) / 4096);
    avail = (UINT16 *)kmalloc_pages(1);
    used = (UINT16 *)kmalloc_pages(1);
    vt_slots = (UINT64)(UINTN)kmalloc_pages((qsize * 8 + 4095) / 4096);
    if (!desc || !avail || !used || !vt_slots) {
        slog("[tablet] no memory for the virtqueue\n");
        return;
    }

    for (UINT16 i = 0; i < qsize; i++) {
        desc[i].addr = vt_slots + (UINT64)i * 8;
        desc[i].len = 8;
        desc[i].flags = 2;                       /* VIRTQ_DESC_F_WRITE */
        desc[i].next = 0;
        avail[2 + i] = i;
    }
    avail[0] = 0;
    avail[1] = qsize;
    used[0] = 0;
    used[1] = 0;
    vt_avail = avail;
    vt_used = used;
    vt_last_used = 0;

    vt_w64(common, 32, (UINT64)(UINTN)desc);
    vt_w64(common, 40, (UINT64)(UINTN)avail);
    vt_w64(common, 48, (UINT64)(UINTN)used);
    vt_w16(common, 28, 1);                       /* queue_enable */
    vt_notify_addr = notify + (UINT64)vt_r16(common, 30) * (UINT64)notify_mult;

    vt_w8(common, 20, 1 | 2 | 8 | 4);            /* DRIVER_OK */
    vt_notify();
    vt_ready = 1;

    slog("[tablet] virtio-input absolute pointer, abs ");
    slog_dec((UINT64)vt_max_x);
    slog("x");
    slog_dec((UINT64)vt_max_y);
    slog(", queue ");
    slog_dec((UINT64)qsize);
    slog("\n");
}

/* ---- gtest: flash 1000 distinct colours through the real scanout ---- */

static volatile int gtest_requested;
static UINT32 gtest_seen[1000];

static int gtest_same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* 'mode WxH' writes the bochs dispi registers directly - the same thing an
 * external display change would do - and the watcher in the main loop notices
 * and re-lays everything out. Also a way to test post-boot mode changes. */
static volatile int mode_requested;
static int mode_w, mode_h;

static int parse_uint(const char **pp, int *out)
{
    const char *p = *pp;
    int v = 0, n = 0;

    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; n++; }
    if (!n) return 0;
    *pp = p;
    *out = v;
    return 1;
}

static int mode_parse(const char *s)
{
    int w, h;

    if (!(s[0] == 'm' && s[1] == 'o' && s[2] == 'd' && s[3] == 'e' && s[4] == ' '))
        return 0;
    s += 5;
    if (!parse_uint(&s, &w)) return 0;
    if (*s != 'x' && *s != 'X') return 0;
    s++;
    if (!parse_uint(&s, &h)) return 0;
    if (*s) return 0;
    if (w < 640 || w > 2560 || h < 480 || h > 1600) return 0;
    mode_w = w;
    mode_h = h;
    return 1;
}

/* Distinct by construction: multiplying by an odd constant is a bijection on
 * the low 24 bits, so i = 0..999 can never collide. */
static UINT32 gtest_colour(UINT32 i)
{
    UINT32 v = (i * 0x9E3779B1u) & 0xFFFFFFu;

    return fb_rgb((UINT8)((v >> 16) & 0xFF), (UINT8)((v >> 8) & 0xFF), (UINT8)(v & 0xFF));
}

static void gtest_run(void)
{
    UINT32 w = bi->fb_width, h = bi->fb_height;
    UINT64 pixels = (UINT64)w * h, bytes = pixels * 4;
    UINT32 *save = (UINT32 *)kmalloc_pages((bytes + 4095) / 4096);
    UINT32 unique = 0, readback = 0;
    UINT64 t0 = ticks;

    if (save) for (UINT64 i = 0; i < pixels; i++) save[i] = gfx_bb[i];

    for (UINT32 i = 0; i < 1000; i++) {
        UINT32 c = gtest_colour(i);
        int dup = 0;

        for (UINT32 j = 0; j < unique; j++) if (gtest_seen[j] == c) { dup = 1; break; }
        if (!dup) gtest_seen[unique++] = c;

        fb_rect(0, 0, w, h, c);
        gfx_present();

        /* one sample straight out of scanout memory, not out of our backbuffer */
        if (gfx_vram[(UINT64)(h / 2) * bi->fb_stride + w / 2] == c) readback++;

        if ((i & 3) == 3) {
            UINT64 t = ticks;
            while (ticks == t) __asm__ __volatile__("pause");
        }
    }

    if (save) {
        for (UINT64 i = 0; i < pixels; i++) gfx_bb[i] = save[i];
        fb_dirty = 1;
        gfx_present();
    }

    slog("[gtest] flashed 1000 colours, ");
    slog_dec((UINT64)unique);
    slog(" unique, scanout read back ");
    slog_dec((UINT64)readback);
    slog("/1000 in ");
    slog_dec(ticks - t0);
    slog(" ticks\n");
}

/* ---------------- user mode: our own GDT, TSS, ring 3 and int 0x80 ---------------- */

static UINT64 gdt[8] __attribute__((aligned(16)));
static UINT8 tss[104] __attribute__((aligned(16)));

static volatile int user_exited;

static void gdt_entry(int i, UINT32 base, UINT32 limit, UINT8 access, UINT8 flags)
{
    /* byte 6 (bits 48..55) = limit high nibble | G, D/B, L, AVL
     * byte 7 (bits 56..63) = base bits 24..31 */
    gdt[i] = ((UINT64)(limit & 0xFFFF)) |
             ((UINT64)(base & 0xFFFF) << 16) |
             ((UINT64)((base >> 16) & 0xFF) << 32) |
             ((UINT64)access << 40) |
             ((UINT64)((limit >> 16) & 0x0F) << 48) |
             ((UINT64)(flags & 0x0F) << 52) |
             ((UINT64)((base >> 24) & 0xFF) << 56);
}

static void gdt_reload(void)
{
    struct {
        UINT16 limit;
        UINT64 base;
    } __attribute__((packed)) gdtr;

    gdtr.limit = (UINT16)(sizeof gdt - 1);
    gdtr.base = (UINT64)(UINTN)gdt;

    __asm__ __volatile__(
        "lgdt %0\n"
        "mov $0x10, %%ax\n"
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "mov %%ax, %%ss\n"
        "mov %%ax, %%fs\n"
        "mov %%ax, %%gs\n"
        "pushq $0x08\n"
        "lea 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "mov $0x28, %%ax\n"
        "ltr %%ax\n"
        : : "m"(gdtr) : "rax", "memory");
}

static void gdt_init(UINT64 kernel_stack_top)
{
    for (int i = 0; i < 8; i++) gdt[i] = 0;

    gdt_entry(1, 0, 0xFFFFF, 0x9A, 0x0A);     /* 0x08 kernel code, long mode */
    gdt_entry(2, 0, 0xFFFFF, 0x92, 0x0C);     /* 0x10 kernel data */
    gdt_entry(3, 0, 0xFFFFF, 0xFA, 0x0A);     /* 0x18 user code, DPL 3 */
    gdt_entry(4, 0, 0xFFFFF, 0xF2, 0x0C);     /* 0x20 user data, DPL 3 */

    /* 64-bit TSS: one extra descriptor slot for the high base */
    for (int i = 0; i < 104; i++) tss[i] = 0;
    *(UINT32 *)(tss + 4) = 0;                 /* rsp0 low, set below */
    *(UINT32 *)(tss + 12) = 0;                /* rsp1/2 */
    *(UINT16 *)(tss + 102) = 104;             /* iomap base: none */

    gdt_entry(5, (UINT32)(UINTN)tss, 0x67, 0x89, 0x00);
    gdt[6] = ((UINT64)(UINTN)tss) >> 32;

    *(UINT64 *)(tss + 4) = kernel_stack_top;


    gdt_reload();
}

/* Build a private address space: every kernel mapping is shared by copying the
 * PDPT, but the 1 GiB chunk that holds USER_VA gets a fresh PD + PT so the same
 * virtual address can point at different physical frames in different
 * processes. Returns a physical CR3 value. */
#define USER_VA 0x40000000ULL

static UINT64 proc_cr3(UINT64 phys_frame)
{
    UINT64 *pml4n = (UINT64 *)kmalloc_pages(1);
    UINT64 *pdptn = (UINT64 *)kmalloc_pages(1);
    UINT64 *pdn = (UINT64 *)kmalloc_pages(1);
    UINT64 *ptn = (UINT64 *)kmalloc_pages(1);
    UINT64 pdx = (USER_VA >> 30) & 511;
    UINT64 pddx = (USER_VA >> 21) & 511;

    if (!pml4n || !pdptn || !pdn || !ptn) return 0;

    for (int i = 0; i < 512; i++) pdptn[i] = pdpt[i];      /* share kernel identity map */
    pml4n[0] = (UINT64)(UINTN)pdptn | 0x7;
    pml4n[1] = pml4[1];                                    /* high MMIO (virtio BARs) */

    pdptn[pdx] = (UINT64)(UINTN)pdn | 0x7;
    pdn[pddx] = (UINT64)(UINTN)ptn | 0x7;                  /* PS=0: a real 4 KiB page table */

    ptn[(USER_VA >> 12) & 511] = phys_frame | 0x7;                 /* code */
    ptn[((USER_VA + 0x1000) >> 12) & 511] = (phys_frame + 0x1000) | 0x7;  /* stack */

    return (UINT64)(UINTN)pml4n;
}

static void enter_user(UINT64 rip, UINT64 rsp)
{
    __asm__ __volatile__(
        "mov $0x23, %%ax\n"        /* user data | 3 */
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "pushq $0x23\n"            /* SS */
        "pushq %1\n"               /* RSP */
        "pushq $0x202\n"           /* RFLAGS */
        "pushq $0x1B\n"            /* CS: user code | 3 */
        "pushq %0\n"               /* RIP */
        "iretq\n"
        : : "r"(rip), "r"(rsp) : "rax", "memory");
}

/* Syscall frame: [0]=r15 ... [8]=rdi, [14]=rax */
void syscall_handler(UINT64 *f)
{
    UINT64 nr = f[14];

    if (nr == 1) {
        char c = (char)(f[8] & 0xFF);

        slog("[user] sys_write ");
        serial_putc(c);
        slog("\n");
        console_putc(c);
    } else if (nr == 2) {
        slog("[user] sys_exit\n");
        user_exited = 1;
        /* the demo ring 3 tasks just exit; keep that off the desktop terminal
         * (the serial log still records it) */
        /* park this thread; interrupts stay enabled so the scheduler keeps
         * rotating and the rest of the system survives a well behaved exit */
        __asm__ __volatile__("sti");
        for (;;) __asm__ __volatile__("hlt");
    } else if (nr == 3) {
        slog("[proc] value ");
        slog_dec(f[8] & 0xFF);
        slog(" read back from 0x40000000\n");
    } else {
        slog("[user] unknown syscall\n");
    }
}

#define MAX_THREADS 7

typedef struct {
    UINT64 rsp;                 /* saved stack pointer while descheduled */
    UINT64 stack_top;
    UINT64 cr3;                 /* 0 = share the kernel address space */
    volatile UINT64 counter;
    int used;
    int user;                   /* needs TSS.rsp0 updated when scheduled */
} THREAD;

static THREAD threads[MAX_THREADS];
static int current;
static volatile UINT64 switches;

static void user_task(UINT8 value, const char *name)
{
    /* ring 3 program: write a byte to the SAME virtual address in every
     * process, read it back, report it, exit */
    UINT8 program[] = {
        0xC6, 0x04, 0x25, 0x00, 0x00, 0x00, 0x40, 0x00,   /* mov byte [0x40000000], imm8 */
        0x8B, 0x3C, 0x25, 0x00, 0x00, 0x00, 0x40,         /* mov edi, [0x40000000] */
        0xB8, 0x03, 0x00, 0x00, 0x00,                     /* mov eax, 3 (report) */
        0xCD, 0x80,                                       /* int 0x80 */
        0xB8, 0x02, 0x00, 0x00, 0x00,                     /* mov eax, 2 (exit) */
        0xCD, 0x80,                                       /* int 0x80 */
        0xF4,
    };
    UINT8 *frames = (UINT8 *)kmalloc_pages(1);   /* code page + stack page */
    UINT64 cr3;

    if (!frames) return;

    program[7] = value;
    for (UINT64 i = 0; i < sizeof program; i++) frames[i] = program[i];

    cr3 = proc_cr3((UINT64)(UINTN)frames);
    if (!cr3) return;

    threads[current].cr3 = cr3;                  /* this thread owns the space */
    threads[current].user = 1;
    /* the switch into this thread happened before it was marked as a user
     * thread, so TSS.rsp0 still points at the previous stack: fix it here or
     * the first interrupt taken from ring 3 lands on the wrong stack */
    *(UINT64 *)(tss + 4) = threads[current].stack_top;

    /* switch to the process's own page tables *before* dropping to ring 3;
     * waiting for the next context switch means ring 3 runs in the kernel's
     * address space and faults on its first store */
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(cr3) : "memory");

    /* atomic: a timer tick mid-message interleaves the two processes' lines */
    __asm__ __volatile__("cli");
    slog("[proc] ");
    slog(name);
    slog(" loading ring 3 at 0x40000000, cr3 ");
    slog_dec(cr3);
    slog("\n");
    __asm__ __volatile__("sti");

    enter_user(USER_VA, USER_VA + 0x1000 + 0x1000 - 16);
    for (;;) __asm__ __volatile__("hlt");
}

static void user_task_a(void) { user_task(65, "task A"); }
static void user_task_b(void) { user_task(66, "task B"); }

/* ---------------- preemptive round-robin scheduler ---------------- */



UINT64 sched_tick(UINT64 rsp);   /* entered from lapic_stub */

static void worker_a(void);
static void worker_b(void);
static void worker_c(void);
static void user_task_a(void);
static void user_task_b(void);

static void thread_create(THREAD *t, void (*entry)(void))
{
    const UINT64 stack_pages = 4;
    UINT8 *stack = kmalloc_pages(stack_pages);
    UINT64 top;
    UINT64 *frame;

    if (!stack) return;

    top = ((UINT64)(UINTN)stack + stack_pages * 4096) & ~0xFULL;
    frame = (UINT64 *)(UINTN)(top - (15 + 5) * 8);

    /* The stub pops 15 general registers then iretq's. In long mode an
     * interrupt frame is always 5 qwords - RIP, CS, RFLAGS, RSP, SS - even at
     * the same privilege, and IRETQ pops all five. Get RSP/SS wrong and the
     * thread starts with a stack pointer of 0. */
    for (int i = 0; i < 15; i++) frame[i] = 0;
    frame[15] = (UINT64)(UINTN)entry;      /* RIP */
    frame[16] = (UINT64)read_cs();         /* CS */
    frame[17] = 0x202;                     /* RFLAGS: IF set */
    frame[18] = top;                       /* RSP */
    frame[19] = (UINT64)read_ss();         /* SS */

    t->rsp = (UINT64)(UINTN)frame;
    t->stack_top = top;
    t->used = 1;
}

UINT64 sched_tick(UINT64 rsp)
{
    int next;

    if (nthreads <= 1) {
        lapic_timer_irq();
        return rsp;
    }

    threads[current].rsp = rsp;
    lapic_timer_irq();                     /* bookkeeping: ticks, status line */

    next = (current + 1) % nthreads;

    if (threads[next].cr3 && threads[next].cr3 != threads[current].cr3) {
        __asm__ __volatile__("mov %0, %%cr3" : : "r"(threads[next].cr3) : "memory");
    }
    if (threads[next].user) *(UINT64 *)(tss + 4) = threads[next].stack_top;

    current = next;
    switches++;
    return threads[next].rsp;
}

static void worker_a(void) { slog("[worker] a\n"); for (;;) threads[1].counter++; }
static void worker_b(void) { slog("[worker] b\n"); for (;;) threads[2].counter++; }
static void worker_c(void) { slog("[worker] c\n"); for (;;) threads[3].counter++; }


/* ---- display change watcher ----
 * vbe_read(1/2/3) is the live mode of the adapter. If something changes it
 * after boot (a mode write, a monitor swap through the vbios, another guest
 * agent) the kernel spots the mismatch, takes a new backbuffer for the new
 * size and repaints every layer at the new geometry. */
static void gfx_relayout(void)
{
    for (int a = 0; a < APP_N; a++) wins[a].placed = 0;
    for (int a = 0; a < APP_N; a++) {
        UINT32 dx, dy, dw, dh;

        app_rect(a, &dx, &dy, &dw, &dh);
    }
    if (app_visible(APP_BROWSER)) browser_reflow();
    if (app_visible(APP_WIFI)) wifi_relayout();
    if (app_visible(APP_SETTINGS)) settings_relayout();
    desktop_draw();
    panel_text();
    cur_drawn = 0;
    cursor_draw();
    gfx_present();
}

/* Switch the kernel's view of the display to w x h: grab/refresh the
 * backbuffer (reusing the allocation when it is already large enough so
 * repeated resolution changes do not leak MBs of heap) and clamp the mouse. */
static int gfx_apply_display(UINT32 w, UINT32 h)
{
    UINT64 lfb = vga_lfb();
    UINT64 bytes = (UINT64)w * h * 4;

    if (!lfb) return 0;
    if (!gfx_bb || bytes > gfx_bb_cap) {
        UINT32 *bb = (UINT32 *)kmalloc_pages((bytes + 4095) / 4096);

        if (bb) {
            gfx_bb = bb;
            gfx_bb_cap = bytes;
            bi->fb_base = (UINT64)(UINTN)bb;
        } else {
            gfx_bb = 0;
            gfx_bb_cap = 0;
            bi->fb_base = lfb;
        }
    } else {
        bi->fb_base = (UINT64)(UINTN)gfx_bb;
    }
    gfx_lfb = lfb;
    gfx_vram = (UINT32 *)(UINTN)lfb;
    bi->fb_bgr = 1;
    bi->fb_width = w;
    bi->fb_height = h;
    bi->fb_stride = w;
    if (mouse_x > (int)bi->fb_width - 1) mouse_x = (int)bi->fb_width - 1;
    if (mouse_y > (int)bi->fb_height - 1) mouse_y = (int)bi->fb_height - 1;
    return 1;
}

/* called once after paging_init: map the VGA EDID MMIO window, log the
 * monitor's preferred mode and adopt it if the firmware picked something
 * else. Later changes are picked up by gfx_poll_edid() in the main loop. */
static void gfx_edid_init(void)
{
    UINT64 bar = vga_edid_bar();
    UINT32 w, h;

    if (!bar) return;
    map_mmio(bar, 0x1000);
    gfx_edid_mmio = (volatile UINT8 *)(UINTN)bar;
    if (!gfx_edid_read(&w, &h)) {
        gfx_edid_mmio = (volatile UINT8 *)0;
        return;
    }
    gfx_edid_known = 1;
    gfx_edid_last_w = w;
    gfx_edid_last_h = h;
    slog("[gfx] edid preferred ");
    slog_dec(w);
    slog("x");
    slog_dec(h);
    slog("\n");
    if (w != bi->fb_width || h != bi->fb_height) {
        if (gfx_modeset(w, h)) {
            slog("[gfx] auto modeset ");
            slog_dec(w);
            slog("x");
            slog_dec(h);
            slog("\n");
        }
    }
}

static void gfx_edid_changed(UINT32 w, UINT32 h)
{
    if (w == bi->fb_width && h == bi->fb_height) return;
    if (gfx_modeset(w, h)) {
        slog("[gfx] auto modeset ");
        slog_dec(w);
        slog("x");
        slog_dec(h);
        slog("\n");
        if (gfx_apply_display(w, h)) gfx_relayout();
    } else {
        slog("[gfx] auto modeset refused ");
        slog_dec(w);
        slog("x");
        slog_dec(h);
        slog("\n");
    }
}

static void gfx_poll_edid(void)
{
    UINT32 w, h;

    if (!gfx_edid_mmio) return;
    if (gfx_edid_last_ticks == ticks) return;
    if (gfx_edid_last_ticks && ticks - gfx_edid_last_ticks < 25) return;  /* ~4 Hz */
    gfx_edid_last_ticks = ticks;
    if (!gfx_edid_read(&w, &h)) return;
    if (gfx_edid_known && w == gfx_edid_last_w && h == gfx_edid_last_h) return;
    slog("[gfx] edid change ");
    slog_dec(w);
    slog("x");
    slog_dec(h);
    slog("\n");
    if (gfx_edid_known) {
        gfx_edid_last_w = w;
        gfx_edid_last_h = h;
        gfx_edid_changed(w, h);
    }
    gfx_edid_known = 1;
    gfx_edid_last_w = w;
    gfx_edid_last_h = h;
}

static void gfx_check_display(void)
{
    UINT16 id = vbe_read(0);
    UINT16 w, h, b;

    if (id < 0xB0C0 || id > 0xB0C5) return;      /* no dispi, nothing to watch */
    w = vbe_read(1);
    h = vbe_read(2);
    b = vbe_read(3);
    if (w < 640 || h < 480 || b != 32) return;
    if (w == (UINT16)bi->fb_width && h == (UINT16)bi->fb_height) return;
    if (!gfx_apply_display(w, h)) return;
    slog("[gfx] display changed to ");
    slog_dec(w);
    slog("x");
    slog_dec(h);
    slog("\n");
    gfx_relayout();
}

/* ---------------- handlers ---------------- */

void kfault(UINT64 vector)
{
    slog("[kernel] exception vector ");
    slog_dec(vector);
    slog(" caught by our handler\n");

    fb_rect(0, bi->fb_height - 120, bi->fb_width, 120, fb_rgb(40, 0, 0));
    text_color = fb_rgb(255, 140, 140);
    cur_x = MARGIN;
    cur_y = bi->fb_height - 96;
    text_scale = 3;
    print("EXCEPTION ");
    print_dec(vector);
    print(" CAUGHT IN RING 0 - HALTED");

    for (;;) __asm__ __volatile__("hlt");
}

void timer_irq(void)
{
    outb(0x20, 0x20);                       /* EOI: the PIC has nothing left
                                             * to do once the APIC timer is up */
}

void lapic_timer_irq(void)
{
    lapic_write(0xB0, 0);                   /* EOI to the local APIC */
    ticks++;

    if (!timer_logged && ticks >= 50) {
        timer_logged = 1;
        slog("[kernel] lapic timer running\n");
    }
}

/* scancode set 1 */
static const char KBD_MAP[128] = {
    [0x02]='1',[0x03]='2',[0x04]='3',[0x05]='4',[0x06]='5',[0x07]='6',
    [0x08]='7',[0x09]='8',[0x0A]='9',[0x0B]='0',[0x0C]='-',[0x0D]='=',
    [0x10]='q',[0x11]='w',[0x12]='e',[0x13]='r',[0x14]='t',[0x15]='y',
    [0x16]='u',[0x17]='i',[0x18]='o',[0x19]='p',[0x1A]='[',[0x1B]=']',
    [0x1C]='\n',
    [0x1E]='a',[0x1F]='s',[0x20]='d',[0x21]='f',[0x22]='g',[0x23]='h',
    [0x24]='j',[0x25]='k',[0x26]='l',[0x27]=';',[0x28]='\'',[0x29]='`',
    [0x2B]='\\',
    [0x2C]='z',[0x2D]='x',[0x2E]='c',[0x2F]='v',[0x30]='b',[0x31]='n',
    [0x32]='m',[0x33]=',',[0x34]='.',[0x35]='/',
    [0x39]=' ',
};

static const char KBD_SHIFT[128] = {
    [0x02]='!',[0x03]='@',[0x04]='#',[0x05]='$',[0x06]='%',[0x07]='^',
    [0x08]='&',[0x09]='*',[0x0A]='(',[0x0B]=')',[0x0C]='_',[0x0D]='+',
    [0x1A]='{',[0x1B]='}',[0x27]=':',[0x28]='"',[0x29]='~',[0x2B]='|',
    [0x33]='<',[0x34]='>',[0x35]='?',
};

/* Hard shutdown: ACPI S5 through the PM1a control block the FADT names
 * (SLP_TYP 0 with SLP_EN set), so the machine really powers off instead of
 * resetting. Falls back to stopping the CPU if the firmware gave us no FADT. */
static void poweroff(void)
{
    const UINT8 *rsdp = (const UINT8 *)(UINTN)bi->rsdp;
    const UINT8 *fadt = 0;

    if (rsdp && rsdp[0] == 'R' && rsdp[1] == 'S' && rsdp[2] == 'D')
        fadt = acpi_find_table(rsdp, "FACP");

    if (fadt) {
        /* FADT: PM1a_CNT_BLK is at 0x40, PM1b_CNT_BLK at 0x44 (the 64-bit
         * FirmwareCtrl/Dsdt fields push them 0x0C further than ACPI 1.0) */
        UINT16 pm1a = (UINT16)(*(const UINT32 *)(fadt + 0x40) & 0xFFFF);
        UINT16 pm1b = (UINT16)(*(const UINT32 *)(fadt + 0x44) & 0xFFFF);

        slog("[acpi] pm1a_cnt "); slog_dec(pm1a);
        slog(", pm1b_cnt "); slog_dec(pm1b);
        slog("\n");
        if (pm1a) outw(pm1a, 0x2000);        /* SLP_TYP 0 | SLP_EN */
        if (pm1b) outw(pm1b, 0x2000);
    }
    if (!fadt) outw(0x604, 0x2000);          /* q35 default PM1a_CNT, as a last try */

    slog("[kernel] power off did not take - halting the CPU\n");
    for (;;) __asm__ __volatile__("cli; hlt");
}

#include "net.c"
#include "browser.c"
#include "wifi.c"
#include "settings.c"
#include "launcher.c"

/* Graceful shutdown/restart: close user-facing apps, stop background tasks,
 * run app cleanup hooks, sync the (read-only) VFS, then reset/power off. */
static void graceful_power(int reboot)
{
    static int active;

    if (active) return;
    active = 1;
    slog(reboot ? "[power] graceful restart\n" : "[power] graceful shutdown\n");
    __asm__ __volatile__("cli");

    if (launcher_open) launcher_close();
    int closed = 0;
    for (int a = 0; a < APP_N; a++) {
        if (!wins[a].open) continue;
        wins[a].open = 0;
        wins[a].min = 0;
        win_drag = 0;
        slog("[wm] ");
        slog(app_key(a));
        slog(" close (shutdown)\n");
        closed++;
    }
    if (closed) {
        focused = -1;
        wm_refocus();
        window_repaint();
    }
    browser_graceful_shutdown();
    wifi_graceful_shutdown();
    slog("[power] apps closed (");
    slog_dec((UINT64)closed);
    slog(")\n");

    /* There are no writable filesystems yet; make the sync step explicit. */
    slog("[power] syncing filesystems\n");
    slog("[vfs] read-only mounts, no dirty data\n");

    int stopped = nthreads > 0 ? nthreads - 1 : 0;
    nthreads = 1;
    threads[0].used = 1;
    for (int i = 1; i < MAX_THREADS; i++) threads[i].used = 0;
    slog("[power] background tasks stopped (");
    slog_dec((UINT64)stopped);
    slog(")\n");

    slog("[power] cleanup complete\n");
    if (reboot) {
        slog("[power] reset\n");
        outb(0x64, 0xFE);                   /* keyboard controller reset */
        for (;;) __asm__ __volatile__("hlt");
    }
    slog("[power] poweroff\n");
    poweroff();
}

static void input_wheel(int wheel)
{
    if (focused == APP_WIFI) wifi_scroll_by(wheel);
    else if (focused == APP_BROWSER) browser_scroll(wheel);
    else if (focused == APP_TERM && app_visible(APP_TERM)) console_scroll(wheel);
}

/* ---------------- kernel shell: the terminal's command interpreter ---------------- */

static char sh_cwd[96] = "/";
static char sh_hist[16][120];
static int sh_hist_n, sh_hist_next;
static int sh_hist_pos;              /* 0 = editing new line, 1 = newest ... */
static char sh_hist_saved[256];
static int sh_hist_saved_len;
static volatile int sh_ready;
static char sh_line[256];

static void sh_dec(UINT64 v)
{
    char buf[24];
    int i = 0;

    if (v == 0) { console_putc('0'); return; }
    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) console_putc(buf[i]);
}

static void sh_dec2(UINT64 v)
{
    if (v < 10) console_putc('0');
    sh_dec(v);
}

static void shell_prompt(void)
{
    UINT32 save = text_color;

    text_color = fb_rgb(0, 190, 255);
    console_print("plasma> ");
    text_color = save;
}

/* resolve cwd + arg to an absolute path */
static void sh_fullpath(const char *arg, char *out, int cap)
{
    int n = 0;

    if (arg[0] == '/') {
        while (arg[n] && n < cap - 1) { out[n] = arg[n]; n++; }
    } else if (arg[0] == 0) {
        for (int i = 0; sh_cwd[i] && n < cap - 1; i++) out[n++] = sh_cwd[i];
    } else if (sh_cwd[0] == '/' && sh_cwd[1] == 0) {
        out[n++] = '/';
        for (int i = 0; arg[i] && n < cap - 1; i++) out[n++] = arg[i];
    } else {
        for (int i = 0; sh_cwd[i] && n < cap - 1; i++) out[n++] = sh_cwd[i];
        if (n < cap - 1) out[n++] = '/';
        for (int i = 0; arg[i] && n < cap - 1; i++) out[n++] = arg[i];
    }
    out[n] = 0;
    while (n > 1 && out[n - 1] == '/') out[--n] = 0;
}

static int fat_dir_path(FAT32 *fs, const char *path, UINT32 *cluster_out)
{
    const char *p = path;
    UINT32 dir = fs->root_cluster;

    while (*p == '/') p++;
    if (!*p) { *cluster_out = dir; return 1; }

    for (;;) {
        char comp[13];
        int n = 0;
        UINT32 cluster = 0, size = 0;
        int is_dir = 0;

        while (p[n] && p[n] != '/' && n < 12) { comp[n] = p[n]; n++; }
        comp[n] = 0;
        p += n;
        while (*p == '/') p++;
        if (n == 0) { *cluster_out = dir; return 1; }
        if (!dir_find(fs, dir, comp, &cluster, &size, &is_dir)) return 0;
        if (!is_dir) return 0;
        dir = cluster;
    }
}

static int iso_dir_path(const char *path, UINT32 *lba_out, UINT32 *size_out)
{
    UINT32 dir_lba = iso_root_lba, dir_size = iso_root_size;
    const char *p = path;

    while (*p == '/') p++;
    for (;;) {
        char comp[32];
        int n = 0;
        UINT32 lba = 0, size = 0;
        int is_dir = 0;

        while (p[n] && p[n] != '/' && n < 31) { comp[n] = p[n]; n++; }
        comp[n] = 0;
        p += n;
        while (*p == '/') p++;
        if (n == 0) { *lba_out = dir_lba; *size_out = dir_size; return 1; }
        if (!iso_lookup(dir_lba, dir_size, comp, &lba, &size, &is_dir)) return 0;
        if (!is_dir) return 0;
        dir_lba = lba;
        dir_size = size;
    }
}

static void sh_ls_fat(FAT32 *fs, UINT32 cluster)
{
    UINT8 sec[512];
    int guard = 0;

    while (cluster >= 2 && cluster < 0x0FFFFFF8 && guard++ < 64) {
        UINT32 per = fs->cluster_bytes / 512;

        for (UINT32 s = 0; s < per; s++) {
            if (!disk_read(fs->data_lba + (cluster - 2) * per + s, sec, 1)) return;
            for (int off = 0; off < 512; off += 32) {
                UINT8 *e = sec + off;
                char name[16];
                int n = 0;
                UINT32 size;

                if (e[0] == 0x00) return;
                if (e[0] == 0xE5 || e[11] == 0x0F) continue;
                if (e[11] & 0x08) continue;
                for (int i = 0; i < 8 && e[i] != ' '; i++)
                    name[n++] = (char)((e[i] >= 'A' && e[i] <= 'Z') ? e[i] + 32 : e[i]);
                if (!(e[11] & 0x10)) {
                    name[n++] = '.';
                    for (int i = 8; i < 11 && e[i] != ' '; i++)
                        name[n++] = (char)((e[i] >= 'A' && e[i] <= 'Z') ? e[i] + 32 : e[i]);
                }
                name[n] = 0;
                console_print(name);
                if (e[11] & 0x10) {
                    console_print("/\n");
                } else {
                    size = (UINT32)e[28] | ((UINT32)e[29] << 8) |
                           ((UINT32)e[30] << 16) | ((UINT32)e[31] << 24);
                    console_print("  ");
                    sh_dec(size);
                    console_print(" bytes\n");
                }
            }
        }
        cluster = fat_next(fs, cluster);
    }
}

static void sh_ls_iso(UINT32 dir_lba, UINT32 dir_size)
{
    UINT32 nsec = (dir_size + 2047) / 2048;

    for (UINT32 s = 0; s < nsec && s < 128; s++) {
        if (!cd_read(dir_lba + s, iso_sec, 1)) return;
        for (UINT32 off = 0; off < 2048;) {
            UINT8 len = iso_sec[off];
            UINT8 *e;
            int nl;

            if (len == 0) break;
            if (off + len > 2048) break;
            e = iso_sec + off;
            off += len;
            if (e[32] == 1 && (e[33] == 0 || e[33] == 1)) continue;   /* . and .. */
            if (e[32] == 0) continue;
            nl = e[32];
            for (int i = 0; i < e[32]; i++) if (e[33 + i] == ';') { nl = i; break; }
            while (nl > 0 && e[33 + nl - 1] == '.') nl--;
            for (int i = 0; i < nl; i++) console_putc((char)e[33 + i]);
            if (e[25] & 0x02) {
                console_print("/\n");
            } else {
                console_print("  ");
                sh_dec(le32(e + 10));
                console_print(" bytes\n");
            }
        }
    }
}

static const char *sh_8ball(UINT32 idx)
{
    switch (idx & 7) {
    case 0: return "yes";
    case 1: return "no";
    case 2: return "ask again later";
    case 3: return "definitely";
    case 4: return "doubtful";
    case 5: return "without a doubt";
    case 6: return "very unlikely";
    default: return "signs point to yes";
    }
}

static void sh_help(void)
{
    console_print("commands:\n");
    console_print("  help            show this list\n");
    console_print("  clear           clear the terminal\n");
    console_print("  echo [text]     print text\n");
    console_print("  uname           system name\n");
    console_print("  whoami          current user\n");
    console_print("  date            RTC date and time\n");
    console_print("  uptime          time since boot\n");
    console_print("  free            heap usage\n");
    console_print("  pwd             print working directory\n");
    console_print("  ls [path]       list a directory\n");
    console_print("  cd [path]       change directory\n");
    console_print("  cat <file>      print a file\n");
    console_print("  history         command history\n");
    console_print("  8ball [q]       magic 8-ball\n");
    console_print("  browse [url]    open the web browser\n");
    console_print("  wifi            open the wi-fi app\n");
    console_print("  fetch <url>     download an http:// page and print it\n");
    console_print("  gtest           flash colours through the screen\n");
    console_print("  mode WxH        set the display mode\n");
    console_print("  poweroff        power the machine off\n");
    console_print("  reboot          cold reset\n");
}

static void sh_execute(const char *line)
{
    char cmd[32];
    const char *arg;
    int n = 0;

    while (line[n] == ' ') n++;
    arg = line + n;
    {
        int c = 0;
        while (arg[c] && arg[c] != ' ' && c < 31) { cmd[c] = arg[c]; c++; }
        cmd[c] = 0;
        arg += c;
        while (*arg == ' ') arg++;
    }
    if (!cmd[0]) return;

    slog("[shell] ");
    slog(line);
    slog("\n");

    /* history */
    {
        int i;

        for (i = 0; line[i] && i < 119; i++) sh_hist[sh_hist_next][i] = line[i];
        sh_hist[sh_hist_next][i] = 0;
        sh_hist_next = (sh_hist_next + 1) % 16;
        if (sh_hist_n < 16) sh_hist_n++;
    }

    if (gtest_same(cmd, "help") || gtest_same(cmd, "?")) {
        sh_help();
    } else if (gtest_same(cmd, "clear")) {
        console_clear();
    } else if (gtest_same(cmd, "echo")) {
        console_print(arg);
        console_putc('\n');
    } else if (gtest_same(cmd, "uname")) {
        console_print("PlasmaOS 1.0 x86_64\n");
    } else if (gtest_same(cmd, "whoami")) {
        console_print("root\n");
    } else if (gtest_same(cmd, "date")) {
        UINT32 yy, mo, dd, hh, mm, ss;

        rtc_read_date(&yy, &mo, &dd);
        rtc_read_time(&hh, &mm, &ss);
        sh_dec(yy); console_putc('-'); sh_dec2(mo); console_putc('-'); sh_dec2(dd);
        console_putc(' '); sh_dec2(hh); console_putc(':'); sh_dec2(mm);
        console_putc(':'); sh_dec2(ss); console_putc('\n');
    } else if (gtest_same(cmd, "uptime")) {
        console_print("up ");
        sh_dec(ticks / 100);
        console_putc('.');
        sh_dec2(ticks % 100);
        console_print("s\n");
    } else if (gtest_same(cmd, "free")) {
        UINT64 used = (heap_next - heap_base) / 4096;

        console_print("heap ");
        sh_dec(heap_pages_total / 256);
        console_print(" MB total, ");
        sh_dec(used);
        console_print(" pages used\n");
    } else if (gtest_same(cmd, "pwd")) {
        console_print(sh_cwd);
        console_putc('\n');
    } else if (gtest_same(cmd, "ls")) {
        char path[128];
        int ok = 0;

        sh_fullpath(arg, path, (int)sizeof path);
        if (g_fs_ok) {
            UINT32 cluster;

            if (fat_dir_path(&g_fs, path, &cluster)) {
                sh_ls_fat(&g_fs, cluster);
                ok = 1;
            }
        }
        if (!ok && g_iso_ok) {
            UINT32 lba, size;

            if (iso_dir_path(path, &lba, &size)) {
                sh_ls_iso(lba, size);
                ok = 1;
            }
        }
        if (!ok) {
            console_print("ls: cannot list ");
            console_print(path);
            console_putc('\n');
        }
    } else if (gtest_same(cmd, "cd")) {
        char path[128];

        if (!arg[0]) {
            sh_cwd[0] = '/';
            sh_cwd[1] = 0;
        } else {
            UINT32 c1 = 0, l = 0, s2 = 0;
            int ok = 0;

            sh_fullpath(arg, path, (int)sizeof path);
            if (g_fs_ok && fat_dir_path(&g_fs, path, &c1)) ok = 1;
            if (!ok && g_iso_ok && iso_dir_path(path, &l, &s2)) ok = 1;
            if (ok) {
                int i = 0;

                while (path[i] && i < (int)sizeof sh_cwd - 1) { sh_cwd[i] = path[i]; i++; }
                sh_cwd[i] = 0;
            } else {
                console_print("cd: no such directory: ");
                console_print(path);
                console_putc('\n');
            }
        }
    } else if (gtest_same(cmd, "cat")) {
        char path[128];
        KFILE f;
        UINT8 buf[256];
        UINT32 got;
        char last = '\n';

        if (!arg[0]) {
            console_print("usage: cat <file>\n");
            return;
        }
        sh_fullpath(arg, path, (int)sizeof path);
        if (!vfs_open(path, &f)) {
            console_print("cat: cannot open ");
            console_print(path);
            console_putc('\n');
            return;
        }
        while ((got = vfs_read(&f, buf, sizeof buf)) > 0) {
            for (UINT32 i = 0; i < got; i++) {
                char c = (char)buf[i];

                if (c == '\r') continue;
                if (c >= 32 || c == '\n' || c == '\t') { console_putc(c); last = c; }
            }
        }
        if (last != '\n') console_putc('\n');
    } else if (gtest_same(cmd, "history")) {
        int start = (sh_hist_next - sh_hist_n + 16) % 16;

        for (int i = 0; i < sh_hist_n; i++) {
            console_print(sh_hist[(start + i) % 16]);
            console_putc('\n');
        }
    } else if (gtest_same(cmd, "8ball") || gtest_same(cmd, "magic8")) {
        UINT32 h = (UINT32)ticks;

        for (int i = 0; arg[i]; i++) h = h * 31 + (UINT8)arg[i];
        console_print(sh_8ball(h));
        console_putc('\n');
    } else if (gtest_same(cmd, "wifi")) {
        console_dirty = 0;
        wm_launch_app(APP_WIFI);
        wifi_relayout();
    } else if (gtest_same(cmd, "settings")) {
        console_dirty = 0;
        wm_launch_app(APP_SETTINGS);
    } else if (gtest_same(cmd, "browse") || gtest_same(cmd, "browser")) {
        console_dirty = 0;
        wm_launch_app(APP_BROWSER);
        if (arg[0]) browser_navigate(arg);
        brow_repaint = 1;
    } else if (gtest_same(cmd, "gtest")) {
        gtest_requested = 1;
    } else if (gtest_same(cmd, "mode")) {
        if (!mode_parse(line)) console_print("usage: mode WxH\n");
        else mode_requested = 1;
    } else if (gtest_same(cmd, "fetch")) {
        static UINT8 *fetch_buf;
        UINT32 got = 0;
        int status = 0, rc;
        char final[256];

        if (!fetch_buf) fetch_buf = (UINT8 *)kmalloc_pages(20);
        if (!arg[0]) {
            console_print("usage: fetch <http://host/path>\n");
        } else if (!fetch_buf) {
            console_print("fetch: out of memory\n");
        } else {
            rc = net_http_fetch(arg, fetch_buf, 20 * 4096 - 2, &got, &status, final, (int)sizeof final);
            console_print("fetch rc=");
            sh_dec((UINT64)(rc < 0 ? -rc : 0));
            console_print(" status=");
            sh_dec((UINT64)status);
            console_print(" bytes=");
            sh_dec(got);
            console_putc('\n');
            if (rc == 0) {
                UINT32 n = got > 160 ? 160 : got;

                for (UINT32 i = 0; i < n; i++) {
                    char c = (char)fetch_buf[i];

                    console_putc((c == '\n' || c == '\r' || c == '\t') ? ' ' : c);
                }
                if (got) console_putc('\n');
            }
        }
    } else if (gtest_same(cmd, "poweroff")) {
        graceful_power(0);
    } else if (gtest_same(cmd, "reboot")) {
        graceful_power(1);
    } else {
        console_print("unknown command: ");
        console_print(cmd);
        console_print(" (type help)\n");
    }
}

static void sh_hist_show(void)
{
    while (typed_len > 0) { console_putc(8); typed_len--; }
    int n = 0;

    while (typed[n] && n < (int)sizeof typed - 1) {
        console_putc(typed[n]);
        n++;
    }
    typed_len = n;
    console_dirty = 1;
    fb_dirty = 1;
}

static void sh_hist_load(int pos)
{
    if (pos <= 0) {
        int n = sh_hist_saved_len;
        for (int i = 0; i < n; i++) typed[i] = sh_hist_saved[i];
        typed[n] = 0;
        sh_hist_pos = 0;
    } else {
        int idx = (sh_hist_next - pos + 16) % 16;
        int n = 0;
        while (sh_hist[idx][n] && n < (int)sizeof typed - 1) {
            typed[n] = sh_hist[idx][n];
            n++;
        }
        typed[n] = 0;
        sh_hist_pos = pos;
    }
    sh_hist_show();
}

static void sh_hist_step(int dir)
{
    if (sh_hist_n <= 0) return;
    if (dir < 0) {                   /* Up arrow */
        if (sh_hist_pos == 0) {
            int n = typed_len;
            for (int i = 0; i < n; i++) sh_hist_saved[i] = typed[i];
            sh_hist_saved[n] = 0;
            sh_hist_saved_len = n;
        }
        if (sh_hist_pos < sh_hist_n) sh_hist_load(sh_hist_pos + 1);
    } else {                         /* Down arrow */
        if (sh_hist_pos > 0) sh_hist_load(sh_hist_pos - 1);
    }
}

/* run a submitted line outside the keyboard IRQ, then show the prompt */
static void shell_poll(void)
{
    if (!sh_ready) return;
    sh_ready = 0;
    sh_execute(sh_line);
    shell_prompt();
    console_dirty = 1;
    fb_dirty = 1;
}

static void kbd_key(UINT8 sc)
{
    char c;

    if (sc == 0xE0) { gui_prefix = 1; return; }
    if (gui_prefix) {
        gui_prefix = 0;
        if (sc == 0x38) { alt_down = 1; gui_tap = 0; return; }    /* right alt */
        if (sc == 0xB8) { alt_down = 0; return; }
        if (sc == 0x5B || sc == 0x5C) {                          /* win keys */
            if (!gui_down) {
                if (!shift_down && !ctrl_down && !alt_down) gui_tap = 1;
                else gui_tap = 0;
            }
            gui_down = 1;
            return;
        }
        if (sc == 0xDB || sc == 0xDC) {                          /* win release */
            int tap = gui_tap;

            gui_tap = 0;
            gui_down = 0;
            if (tap) launcher_toggle();
            return;
        }
        gui_tap = 0;                 /* any other extended key breaks the tap */
        if (launcher_open) { (void)launcher_ext_key(sc); return; }
        if (focused == APP_TERM && !gui_down && !ctrl_down && !alt_down) {
            if (sc == 0x48) { sh_hist_step(-1); return; }      /* Up */
            if (sc == 0x50) { sh_hist_step(1); return; }       /* Down */
        }
        return;                                               /* other extended */
    }

    if (sc == 0x2A || sc == 0x36) { shift_down = 1; gui_tap = 0; return; }
    if (sc == 0xAA || sc == 0xB6) { shift_down = 0; return; }
    if (sc == 0x1D) { ctrl_down = 1; gui_tap = 0; return; }
    if (sc == 0x9D) { ctrl_down = 0; return; }
    if (sc == 0x38) { alt_down = 1; gui_tap = 0; return; }      /* left alt */
    if (sc == 0xB8) { alt_down = 0; return; }
    if (sc & 0x80) return;                  /* key release */

    if (sc == 0x01) {                       /* ESC closes launcher, else halts */
        if (launcher_open) { launcher_close(); return; }
        slog("[kernel] halted by ESC\n");
        fb_rect(0, bi->fb_height - 90, bi->fb_width, 90, fb_rgb(50, 40, 0));
        text_color = fb_rgb(255, 210, 130);
        cur_x = MARGIN;
        cur_y = bi->fb_height - 70;
        text_scale = 3;
        print("HALTED BY ESC - POWER CYCLE TO RESTART");
        for (;;) __asm__ __volatile__("hlt");
    }

    c = KBD_MAP[sc];
    if (shift_down) {
        if (KBD_SHIFT[sc]) c = KBD_SHIFT[sc];
        else if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    }
    gui_tap = 0;                    /* a real key press cancels a Win tap */

    /* CTRL+SHIFT+ALT+WIN+J: hard shutdown, not a reboot */
    if (sc == 0x24 && shift_down && ctrl_down && alt_down && gui_down) {
        slog("[kernel] ctrl+shift+alt+win+j -> power off\n");
        poweroff();
    }

    if (ctrl_down && (c == 'r' || c == 'R')) {
        slog("[kernel] ctrl+r graceful reboot\n");
        graceful_power(1);
    }

    if (sc == 0x20 && ctrl_down) {          /* ctrl+D: prove the IDT again */
        slog("[kernel] ctrl+d -> divide by zero\n");
        __asm__ __volatile__(
            "xor %%rcx, %%rcx\n"
            "mov $1, %%rax\n"
            "xor %%rdx, %%rdx\n"
            "div %%rcx\n"
            : : : "rax", "rcx", "rdx", "cc");
    }

    if (gui_down) {                         /* Win+key combo: don't type into apps */
        gui_tap = 0;
        return;
    }

    if (launcher_open) {                    /* typing searches the launcher */
        launcher_kbd(sc, c);
        return;
    }

    if (focused == APP_BROWSER) {           /* typing goes to the browser URL bar */
        browser_kbd(sc, c);
        return;
    }
    if (focused == APP_WIFI) {              /* wifi dialog fields */
        wifi_kbd(sc, c);
        return;
    }
    if (focused == APP_SETTINGS) return;    /* settings is mouse driven */
    if (focused != APP_TERM) return;        /* no focused app */

    if (sc == 0x0E) {                       /* backspace edits the line */
        if (typed_len > 0) {
            typed_len--;
            console_putc(8);
        }
        return;
    }

    if (!c) return;

    if (c == '\n') {
        int i;

        console_putc('\n');
        typed[typed_len] = 0;
        if (typed_len > 0) {
            slog("[typed] ");
            slog(typed);
            slog("\n");
        }
        for (i = 0; i <= typed_len && i < (int)sizeof sh_line - 1; i++) sh_line[i] = typed[i];
        sh_line[i] = 0;
        typed_len = 0;
        sh_hist_pos = 0;
        sh_hist_saved_len = 0;
        sh_ready = 1;
        return;
    }
    if (typed_len < (int)sizeof typed - 1) {
        typed[typed_len++] = c;
        console_putc(c);
    }
}

/* Drain every scancode the controller has queued before returning. The
 * controller holds IRQ1 high while its output buffer is non-empty; with an
 * edge-triggered IOAPIC entry a second byte that arrived before we finished
 * the first read would never raise a fresh edge, so a fast typist could lose
 * keys. Leave aux (mouse) bytes alone: mouse_poll owns those. */
void keyboard_irq(void)
{
    irq1_count++;
    lapic_write(0xB0, 0);                   /* EOI goes to the LAPIC now, not the PIC */

    for (int guard = 0; guard < 32; guard++) {
        UINT8 st = inb(0x64);

        if (!(st & 1)) break;               /* output buffer empty */
        if (st & 0x20) break;               /* mouse byte, leave it for mouse_poll */
        kbd_key(inb(0x60));
    }
}

/* ---------------- kernel main ---------------- */

void kmain(BOOT_INFO *info)
{
    {
        UINT64 cr0, cr4;
        __asm__ __volatile__("mov %%cr0, %0" : "=r"(cr0));
        cr0 &= ~(1ULL << 2);
        cr0 |= (1ULL << 1);
        __asm__ __volatile__("mov %0, %%cr0" : : "r"(cr0));
        __asm__ __volatile__("mov %%cr4, %0" : "=r"(cr4));
        cr4 |= (1ULL << 9) | (1ULL << 10);
        __asm__ __volatile__("mov %0, %%cr4" : : "r"(cr4));
    }
    UINT64 limit;
    void *probe;

    bi = info;

    serial_init();
    slog("[kernel] entry reached, monitor mode ");
    slog_dec(info->fb_width);
    slog("x");
    slog_dec(info->fb_height);
    slog("\n");

    /* take the display over: the monitor's own mode if we can set it */
    gfx_modeset_dynamic();
    fb_clear(fb_rgb(10, 10, 20));

    /* page tables */
    limit = 4ULL << 30;
    if (bi->fb_base + (UINT64)bi->fb_stride * bi->fb_height * 4 > limit)
        limit = bi->fb_base + (UINT64)bi->fb_stride * bi->fb_height * 4;
    if (bi->stack_top > limit) limit = bi->stack_top;
    if ((UINT64)(UINTN)bi > limit) limit = (UINT64)(UINTN)bi;
    if (bi->kernel_base + bi->kernel_size > limit) limit = bi->kernel_base + bi->kernel_size;
    limit = ALIGN_UP(limit, 1ULL << 30);

    paging_init(limit);
    slog("[kernel] cr3 switched\n");

    /* map the VGA EDID blob and adopt the monitor's preferred mode */
    gfx_edid_init();

    /* allocator over the firmware memory map */
    heap_init();

    /* pixels go to a backbuffer from here on: 4 s spinning-CD boot animation,
     * then the desktop is drawn once */
    gfx_init();
    boot_splash();
    slog("[gfx] font ");
    slog_dec((UINT64)GLYPH_COUNT);
    slog(" glyphs (uppercase + lowercase)\n");
    wins[APP_TERM].open = 1;
    wm_open_seq[APP_TERM] = ++wm_open_counter;
    focused = APP_TERM;
    desktop_draw();

    /* the firmware's storage stack is gone; drive the controller ourselves */
    disk_probe();
    vfs_demo();


    /* our own GDT + TSS must be live before the IDT refers to its selector */
    gdt_init(bi->stack_top);
    slog("[kernel] gdt + tss loaded, ring 3 segments ready\n");

    /* interrupts */
    idt_init();
    pic_init();
    pit_init();
    lapic_init();
    ioapic_init();
    acpi_cpus_init();

    /* bring the other cores up on our page tables */
    smp_start_aps();
    lapic_timer_calibrate();


    probe = kmalloc_pages(4);
    if (probe) {
        UINT8 *q = (UINT8 *)probe;
        int clean = 1;

        for (int i = 0; i < 16 * 1024; i++) if (q[i]) { clean = 0; break; }
        q[0] = 0xAB;
        slog("[kernel] allocated 4 pages, zeroed=");
        serial_putc(clean ? '1' : '0');
        slog("\n");
    }

    console_clear();
    text_color = fb_rgb(235, 235, 245);
    text_scale = 3;
    console_print("PlasmaOS 1.0 - type 'help' for commands\n");
    shell_prompt();

    /* this code is thread 0; three workers never yield, so any progress they
     * make is proof the timer preempted them */
    threads[0].used = 1;
    nthreads = 1;
    thread_create(&threads[1], worker_a); if (threads[1].used) nthreads = 2;
    thread_create(&threads[2], worker_b); if (threads[2].used) nthreads = 3;
    thread_create(&threads[3], worker_c); if (threads[3].used) nthreads = 4;
    thread_create(&threads[4], user_task_a); if (threads[4].used) nthreads = 5;
    thread_create(&threads[5], user_task_b); if (threads[5].used) nthreads = 6;
    threads[0].cr3 = (UINT64)(UINTN)pml4;        /* the kernel's own space */

    slog("[kernel] scheduler: ");
    slog_dec((UINT64)(nthreads - 1));
    slog(" threads\n");

    mouse_init();
    virtio_input_init();
    net_init();

    __asm__ __volatile__("sti");
    slog("[kernel] interrupts enabled\n");

    {
        UINT64 last_log = 0;

        for (;;) {
            __asm__ __volatile__("hlt");

            mouse_poll();
            virtio_input_poll();
            if (mode_requested) {
                mode_requested = 0;
                vbe_set_mode((UINT32)mode_w, (UINT32)mode_h);
                slog("[mode] dispi write ");
                slog_dec((UINT64)mode_w);
                slog("x");
                slog_dec((UINT64)mode_h);
                slog("\n");
            }
            gfx_check_display();
            gfx_poll_edid();
            shell_poll();
            window_mouse_update();
            browser_repaint_if_needed();
            wifi_poll();
            if (console_dirty) {
                console_dirty = 0;
                if (focused == APP_TERM && app_visible(APP_TERM)) {
                    cursor_restore();
                    console_redraw();
                    cursor_draw();
                    fb_dirty = 1;
                }
            }
            if (gtest_requested) {
                gtest_requested = 0;
                gtest_run();
            }
            if (mouse_moved) {
                int ox = cur_px, oy = cur_py, had = cur_drawn;

                mouse_moved = 0;
                cursor_draw();
                if (had) gfx_present_rect((UINT32)ox, (UINT32)oy, CUR_W, CUR_H);
                gfx_present_rect((UINT32)cur_px, (UINT32)cur_py, CUR_W, CUR_H);
                if (!mouse_logged) {
                    mouse_logged = 1;
                    slog("[mouse] moved after ");
                    slog_dec(mouse_packets);
                    slog(" packets, at ");
                    slog_dec((UINT64)mouse_x);
                    slog(",");
                    slog_dec((UINT64)mouse_y);
                    slog("\n");
                }
            }
            if (fb_dirty) gfx_present();

            if (ticks - last_log >= 100) {
                last_log = ticks;
                panel_repaint();
                slog("[threads] ");
                slog_dec(threads[1].counter);
                slog(" ");
                slog_dec(threads[2].counter);
                slog(" ");
                slog_dec(threads[3].counter);
                slog(" sw=");
                slog_dec(switches);
                slog("\n");
            }
        }
    }
}
