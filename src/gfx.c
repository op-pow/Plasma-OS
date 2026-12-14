/* PlasmaOS - our own graphics stack.
 *
 * No Wayland, no X11, no compositor protocol: we talk to GOP, get a linear
 * 32-bit framebuffer from firmware, and write pixels. Everything below is
 * just arithmetic on that buffer. Text comes from the firmware's console font,
 * stamped at cell coordinates, until we ship our own font.
 */
#include "plasma.h"

gfx_surface gfx;

static EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
static UINT32 saved_mode = 0;
static int    have_saved = 0;

/* channel placement, derived from the reported pixel format */
static UINT32 r_shift, g_shift, b_shift, r_max, g_max, b_max;

static UINT32 isqrt32(UINT32 v)
{
    UINT32 r = 0, bit = 1u << 30;

    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

static UINT32 mask_shift(UINT32 mask)
{
    UINT32 shift = 0;

    if (!mask) return 0;
    while ((mask & 1u) == 0) {
        mask >>= 1;
        shift++;
    }
    return shift;
}

static void gfx_configure(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info, UINT32 *base)
{
    gfx.base = base;
    gfx.width = info->HorizontalResolution;
    gfx.height = info->VerticalResolution;
    gfx.stride = info->PixelsPerScanLine ? info->PixelsPerScanLine : info->HorizontalResolution;
    gfx.bgr = (info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor);

    if (info->PixelFormat == PixelBitMask) {
        r_shift = mask_shift(info->PixelInformation.RedMask);
        g_shift = mask_shift(info->PixelInformation.GreenMask);
        b_shift = mask_shift(info->PixelInformation.BlueMask);
        r_max = info->PixelInformation.RedMask >> r_shift;
        g_max = info->PixelInformation.GreenMask >> g_shift;
        b_max = info->PixelInformation.BlueMask >> b_shift;
    } else {
        r_shift = gfx.bgr ? 16 : 0;
        g_shift = 8;
        b_shift = gfx.bgr ? 0 : 16;
        r_max = g_max = b_max = 255;
    }

    gfx.ready = (info->PixelFormat != PixelBltOnly && base != NULL) ? 1 : 0;
}

int gfx_init(void)
{
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    EFI_STATUS status;

    if (gfx.ready) return 1;

    status = g.bs->LocateHandleBuffer(ByProtocol, (EFI_GUID *)&gEfiGraphicsOutputGuid,
                                      NULL, &count, &handles);
    if (EFI_ERROR(status) || count == 0) {
        if (handles) g.bs->FreePool(handles);
        return 0;
    }

    status = g.bs->HandleProtocol(handles[0], (EFI_GUID *)&gEfiGraphicsOutputGuid,
                                  (void **)&gop);
    g.bs->FreePool(handles);
    if (EFI_ERROR(status) || !gop || !gop->Mode || !gop->Mode->Info) return 0;

    if (!have_saved) {
        saved_mode = gop->Mode->Mode;
        have_saved = 1;
    }

    gfx_configure(gop->Mode->Info, (UINT32 *)gop->Mode->FrameBufferBase);
    return gfx.ready;
}

static const char *format_name(EFI_GRAPHICS_PIXEL_FORMAT f)
{
    switch (f) {
    case PixelRedGreenBlueReserved8BitPerColor:  return "RGBA8888";
    case PixelBlueGreenRedReserved8BitPerColor:  return "BGRA8888";
    case PixelBitMask:                           return "bitmask ";
    case PixelBltOnly:                           return "blt-only";
    default:                                     return "unknown ";
    }
}

void gfx_list_modes(void)
{
    if (!gfx_init()) {
        con_set_color(EFI_LIGHTRED, EFI_BLACK);
        kprintf("no Graphics Output Protocol on this machine\n");
        con_reset_color();
        return;
    }

    kprintf("mode  resolution   format    scanline\n");
    for (UINT32 i = 0; i < gop->Mode->MaxMode; i++) {
        UINTN size = 0;
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = NULL;

        if (EFI_ERROR(gop->QueryMode(gop, i, &size, &info)) || !info) continue;

        if (i == gop->Mode->Mode) {
            con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
            kprintf("%-4llu* ", (UINT64)i);
        } else {
            con_set_color(EFI_LIGHTGRAY, EFI_BLACK);
            kprintf("%-5llu ", (UINT64)i);
        }
        kprintf("%4llux%-5llu %s  %llu px\n",
                (UINT64)info->HorizontalResolution, (UINT64)info->VerticalResolution,
                format_name(info->PixelFormat), (UINT64)info->PixelsPerScanLine);
        con_reset_color();

        if ((UINT64)info->HorizontalResolution == 1920 &&
            (UINT64)info->VerticalResolution == 1080) {
            con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
            kprintf("      ^ 1080p available\n");
            con_reset_color();
        }
    }
}

/* Exact match wins; otherwise the largest mode that fits at least w x h. */
int gfx_set_mode(UINT32 w, UINT32 h)
{
    UINT32 exact = (UINT32)-1, fallback = (UINT32)-1;
    UINT64 best_area = 0;

    if (!gfx_init()) return 0;

    for (UINT32 i = 0; i < gop->Mode->MaxMode; i++) {
        UINTN size = 0;
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = NULL;

        if (EFI_ERROR(gop->QueryMode(gop, i, &size, &info)) || !info) continue;

        if (info->HorizontalResolution == w && info->VerticalResolution == h) {
            exact = i;
            break;
        }
        if (info->HorizontalResolution >= w && info->VerticalResolution >= h) {
            UINT64 area = (UINT64)info->HorizontalResolution * info->VerticalResolution;
            if (fallback == (UINT32)-1 || area < best_area) {
                fallback = i;
                best_area = area;
            }
        }
    }

    if (exact == (UINT32)-1) exact = fallback;
    if (exact == (UINT32)-1) return 0;

    if (EFI_ERROR(gop->SetMode(gop, exact))) return 0;

    gfx_configure(gop->Mode->Info, (UINT32 *)gop->Mode->FrameBufferBase);
    con_clear();
    return gfx.ready;
}

void gfx_restore_mode(void)
{
    if (!gop || !have_saved) return;
    gop->SetMode(gop, saved_mode);
    gfx_configure(gop->Mode->Info, (UINT32 *)gop->Mode->FrameBufferBase);
    con_clear();
}

/* ---------------- primitives ---------------- */

UINT32 gfx_rgb(UINT8 r, UINT8 g, UINT8 b)
{
    UINT32 pr = ((UINT32)r * r_max) / 255;
    UINT32 pg = ((UINT32)g * g_max) / 255;
    UINT32 pb = ((UINT32)b * b_max) / 255;

    return (pr << r_shift) | (pg << g_shift) | (pb << b_shift);
}

void gfx_pixel(UINT32 x, UINT32 y, UINT32 color)
{
    if (!gfx.ready || x >= gfx.width || y >= gfx.height) return;
    gfx.base[(UINTN)y * gfx.stride + x] = color;
}

void gfx_clear(UINT32 color)
{
    if (!gfx.ready) return;
    for (UINT32 y = 0; y < gfx.height; y++) {
        UINT32 *row = gfx.base + (UINTN)y * gfx.stride;
        for (UINT32 x = 0; x < gfx.width; x++) row[x] = color;
    }
}

void gfx_rect(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 color)
{
    if (!gfx.ready) return;

    for (UINT32 row = 0; row < h; row++) {
        UINT32 py = y + row;
        if (py >= gfx.height) break;
        UINT32 *line = gfx.base + (UINTN)py * gfx.stride;
        for (UINT32 col = 0; col < w; col++) {
            UINT32 px = x + col;
            if (px >= gfx.width) break;
            line[px] = color;
        }
    }
}

void gfx_frame(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 color)
{
    gfx_rect(x, y, w, 1, color);
    gfx_rect(x, y + h - 1, w, 1, color);
    gfx_rect(x, y, 1, h, color);
    gfx_rect(x + w - 1, y, 1, h, color);
}

void gfx_gradient_v(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 top, UINT32 bottom)
{
    if (!gfx.ready || h == 0) return;

    /* interpolate in unshifted 8-bit space, then pack once per row */
    UINT32 tr = (top >> r_shift) & r_max, tg = (top >> g_shift) & g_max, tb = (top >> b_shift) & b_max;
    UINT32 br = (bottom >> r_shift) & r_max, bg = (bottom >> g_shift) & g_max, bb = (bottom >> b_shift) & b_max;

    for (UINT32 row = 0; row < h; row++) {
        UINT32 py = y + row;
        if (py >= gfx.height) break;

        UINT32 r = tr + ((br > tr ? br - tr : 0) * row) / h - ((tr > br ? tr - br : 0) * row) / h;
        UINT32 gg = tg + ((bg > tg ? bg - tg : 0) * row) / h - ((tg > bg ? tg - bg : 0) * row) / h;
        UINT32 b = tb + ((bb > tb ? bb - tb : 0) * row) / h - ((tb > bb ? tb - bb : 0) * row) / h;
        UINT32 color = (r << r_shift) | (gg << g_shift) | (b << b_shift);

        UINT32 *line = gfx.base + (UINTN)py * gfx.stride;
        for (UINT32 col = 0; col < w; col++) {
            UINT32 px = x + col;
            if (px >= gfx.width) break;
            line[px] = color;
        }
    }
}

/* Additive radial falloff: cheap fake bloom, no floats. */
void gfx_glow(UINT32 cx, UINT32 cy, UINT32 radius, UINT32 color, UINT32 strength)
{
    if (!gfx.ready || radius == 0) return;

    INT32 r2 = (INT32)radius * (INT32)radius;
    UINT32 sr = (color >> r_shift) & r_max;
    UINT32 sg = (color >> g_shift) & g_max;
    UINT32 sb = (color >> b_shift) & b_max;

    for (INT32 dy = -(INT32)radius; dy <= (INT32)radius; dy++) {
        INT32 py = (INT32)cy + dy;
        if (py < 0 || (UINT32)py >= gfx.height) continue;

        UINT32 *line = gfx.base + (UINTN)py * gfx.stride;
        for (INT32 dx = -(INT32)radius; dx <= (INT32)radius; dx++) {
            INT32 px = (INT32)cx + dx;
            INT32 d2;
            UINT32 k, dst, dr, dg, db;

            if (px < 0 || (UINT32)px >= gfx.width) continue;
            d2 = dx * dx + dy * dy;
            if (d2 >= r2) continue;

            k = (UINT32)(((UINT64)(r2 - d2) * strength) / (UINT64)r2);
            dst = line[px];
            dr = ((dst >> r_shift) & r_max) + (sr * k) / 255;
            dg = ((dst >> g_shift) & g_max) + (sg * k) / 255;
            db = ((dst >> b_shift) & b_max) + (sb * k) / 255;
            if (dr > r_max) dr = r_max;
            if (dg > g_max) dg = g_max;
            if (db > b_max) db = b_max;

            line[px] = (dr << r_shift) | (dg << g_shift) | (db << b_shift);
        }
    }
}

void gfx_round_rect(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 r, UINT32 color)
{
    UINT32 r2 = r * r;

    if (!gfx.ready || w < 2 || h < 2) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    r2 = r * r;

    for (UINT32 row = 0; row < h; row++) {
        UINT32 inset = 0;

        if (row < r) {
            UINT32 dy = r - row;
            inset = r - isqrt32(r2 > dy * dy ? r2 - dy * dy : 0);
        } else if (row >= h - r) {
            UINT32 dy = row - (h - r - 1);
            inset = r - isqrt32(r2 > dy * dy ? r2 - dy * dy : 0);
        }
        gfx_rect(x + inset, y + row, w - inset * 2, 1, color);
    }
}

/* Text uses the firmware console font: position by cell, then let ConOut draw
 * into the same framebuffer we are painting. */
void gfx_text(UINT32 col, UINT32 row, const char *text, UINTN fg, UINTN bg)
{
    CHAR16 buf[160];
    UINTN i = 0;

    if (!g.out) return;
    con_flush();
    g.out->SetCursorPosition(g.out, col, row);
    g.out->SetAttribute(g.out, ATTR(fg, bg));

    while (text[i] && i + 1 < sizeof buf / sizeof buf[0]) {
        buf[i] = (CHAR16)(UINT8)text[i];
        i++;
    }
    buf[i] = 0;
    g.out->OutputString(g.out, buf);
}

/* 64-bit store variant: two pixels per write, the usual way to speed up a
 * write-combining framebuffer without any GPU involvement. */
static void fill64(UINT32 color)
{
    UINT64 pair = ((UINT64)color << 32) | color;

    for (UINT32 y = 0; y < gfx.height; y++) {
        UINT64 *row = (UINT64 *)(gfx.base + (UINTN)y * gfx.stride);
        for (UINT32 x = 0; x < gfx.width / 2; x++) row[x] = pair;
    }
}

/* Firmware's monotonic counter is far too coarse for this (it reported 1 us for
 * eight 1080p fills), so time with the CPU cycle counter and calibrate it
 * against BootServices->Stall. */
static UINT64 rdtsc_now(void)
{
    UINT32 lo, hi;

    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((UINT64)hi << 32) | (UINT64)lo;
}

void gfx_bench(void)
{
    const int frames = 8;
    UINT64 bytes = (UINT64)gfx.stride * gfx.height * 4ULL;
    UINT64 c0, c1, hz, s0, s1, cyc, mbps, fps;

    if (!gfx.ready) return;

    kprintf("framebuffer: %llux%llu, %llu MB, stride %llu px\n",
            (UINT64)gfx.width, (UINT64)gfx.height,
            bytes / (1024ULL * 1024ULL), (UINT64)gfx.stride);
    kprintf("format: %s, base %p\n", gfx.bgr ? "BGRA8888" : "RGBA8888", (void *)gfx.base);

    /* 200 ms of Stall, scaled to cycles per second */
    c0 = rdtsc_now();
    g.bs->Stall(200000);
    c1 = rdtsc_now();
    hz = (c1 > c0) ? (c1 - c0) * 5ULL : 0;
    if (!hz) {
        kprintf("cannot calibrate the cycle counter\n");
        return;
    }
    kprintf("cpu: %llu MHz\n", hz / 1000000ULL);

    gfx_clear(gfx_rgb(8, 8, 16));               /* warm the mapping */

    s0 = rdtsc_now();
    for (int i = 0; i < frames; i++) gfx_clear(gfx_rgb((UINT8)(20 + i * 8), 10, 40));
    s1 = rdtsc_now();

    cyc = (s1 > s0) ? s1 - s0 : 1;
    mbps = (bytes * (UINT64)frames * hz) / (cyc * 1048576ULL);
    fps = ((UINT64)frames * hz) / cyc;
    kprintf("32-bit pixel stores: %llu MB/s, %llu fps  (%llu ns per frame)\n",
            mbps, fps, (cyc * 1000000000ULL) / ((UINT64)frames * hz));

    s0 = rdtsc_now();
    for (int i = 0; i < frames; i++) fill64(gfx_rgb((UINT8)(20 + i * 8), 10, 40));
    s1 = rdtsc_now();

    cyc = (s1 > s0) ? s1 - s0 : 1;
    mbps = (bytes * (UINT64)frames * hz) / (cyc * 1048576ULL);
    fps = ((UINT64)frames * hz) / cyc;
    kprintf("64-bit stores:       %llu MB/s, %llu fps  (%llu ns per frame)\n",
            mbps, fps, (cyc * 1000000000ULL) / ((UINT64)frames * hz));

    kprintf("60 fps full redraw would need %llu MB/s\n", (bytes * 60ULL) / (1024ULL * 1024ULL));
    kprintf("note: under QEMU this buffer is ordinary cached RAM, so treat\n");
    kprintf("      these numbers as an upper bound, not what a real VRAM BAR does\n");
}

/* ---------------- the desktop ---------------- */
int gfx_desktop(void)
{
    UINT32 W, H;
    UINTN cols = 80, rows = 25;
    UINT32 wx, wy, ww, wh;

    if (!gfx.ready) return 1;

    W = gfx.width;
    H = gfx.height;

    /* wallpaper: vertical gradient + two additive glows */
    gfx_gradient_v(0, 0, W, H, gfx_rgb(16, 14, 28), gfx_rgb(44, 18, 58));
    gfx_glow(W / 2, H / 8, H * 3 / 4, gfx_rgb(96, 32, 150), 110);
    gfx_glow(W / 8, H - H / 10, H / 2, gfx_rgb(30, 70, 140), 80);

    /* panel */
    gfx_rect(0, 0, W, 36, gfx_rgb(22, 20, 34));
    gfx_rect(0, 36, W, 1, gfx_rgb(70, 58, 110));

    /* window with shadow, title bar and controls */
    wx = W / 8;
    wy = H / 5;
    ww = W * 9 / 16;
    wh = H * 3 / 5;

    gfx_round_rect(wx + 12, wy + 14, ww, wh, 16, gfx_rgb(8, 6, 16));
    gfx_round_rect(wx, wy, ww, wh, 16, gfx_rgb(32, 30, 46));
    gfx_frame(wx, wy, ww, wh, gfx_rgb(74, 62, 120));
    gfx_rect(wx + 1, wy + 1, ww - 2, 42, gfx_rgb(44, 40, 64));

    gfx_round_rect(wx + 18, wy + 13, 16, 16, 8, gfx_rgb(240, 96, 96));
    gfx_round_rect(wx + 40, wy + 13, 16, 16, 8, gfx_rgb(240, 200, 90));
    gfx_round_rect(wx + 62, wy + 13, 16, 16, 8, gfx_rgb(120, 210, 120));

    /* fake content: sidebar + text lines */
    gfx_rect(wx + 1, wy + 44, ww / 4, wh - 46, gfx_rgb(28, 26, 40));
    for (UINT32 i = 0; i < 6; i++) {
        gfx_round_rect(wx + 16, wy + 66 + i * 34, ww / 4 - 32, 10, 5, gfx_rgb(60, 54, 92));
    }
    for (UINT32 i = 0; i < 9; i++) {
        UINT32 len = (ww * 4 / 9) - (i % 3) * 60;
        gfx_round_rect(wx + ww / 4 + 26, wy + 74 + i * 32, len, 10, 5, gfx_rgb(52, 48, 76));
    }

    /* dock */
    {
        UINT32 dw = W / 3, dh = 74, dx = W / 2 - dw / 2, dy = H - dh - 24;

        gfx_round_rect(dx, dy, dw, dh, 20, gfx_rgb(26, 24, 40));
        gfx_frame(dx, dy, dw, dh, gfx_rgb(72, 60, 116));
        for (UINT32 i = 0; i < 6; i++) {
            UINT32 s = 46, x = dx + 22 + i * (s + 22);
            gfx_round_rect(x, dy + (dh - s) / 2, s, s, 12,
                           i == 2 ? gfx_rgb(150, 90, 220) : gfx_rgb(58, 54, 84));
        }
    }

    /* text, stamped through the console font */
    if (!EFI_ERROR(g.out->QueryMode(g.out, g.out->Mode->Mode, &cols, &rows))) {
        gfx_text(1, 1, "PLASMA DESKTOP", EFI_LIGHTCYAN, EFI_BLACK);
        gfx_text(cols > 30 ? cols - 28 : 2, 1, "no wayland  no x11  no gpu driver",
                 EFI_LIGHTGRAY, EFI_BLACK);
        gfx_text(wx / 8 + 1, wy / (rows ? 19 : 19) + 1, "files", EFI_WHITE, EFI_BLACK);
        gfx_text(1, rows - 2, "gfx: gop framebuffer - press any key to return to the shell",
                 EFI_YELLOW, EFI_BLACK);
    }

    return 0;
}
