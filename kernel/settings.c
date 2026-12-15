/* ---- PlasmaOS Settings app (included by kernel.c) ---- */

static const char SETTINGS_STRBLOB[] = "Midnight\0Ocean\0Sunset\0Forest\0";

static const char *settings_wallpaper_name(int i)
{
    int off = 0;

    if (i == 1) off = 9;
    else if (i == 2) off = 15;
    else if (i == 3) off = 22;
    return SETTINGS_STRBLOB + off;
}

static void settings_row_rect(int idx, UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    UINT32 bx, by, bw, bh;

    app_rect(APP_SETTINGS, &bx, &by, &bw, &bh);
    *x = bx + 24;
    *y = by + 122 + (UINT32)idx * 76;
    *w = bw > 48 ? bw - 48 : 100;
    *h = 64;
}

static UINT32 settings_text_w(const char *s, UINT32 scale)
{
    UINT32 n = 0;

    while (s && s[n]) n++;
    return n * 6 * scale;
}

static void settings_open(void)
{
    /* state is static; window geometry lives in the WM */
}

static void settings_relayout(void)
{
    /* rows are computed from app_rect on every draw/click */
}

static void settings_draw_window(void)
{
    UINT32 bx, by, bw, bh;

    app_rect(APP_SETTINGS, &bx, &by, &bw, &bh);
    wm_draw_frame(APP_SETTINGS, "Settings", fb_rgb(170, 120, 255));
    fb_rect(bx + 2, by + 38, bw - 4, bh - 40, fb_rgb(16, 18, 40));

    wm_title_text(bx + 24, by + 58, "Settings", 3, fb_rgb(220, 230, 255));
    wm_title_text(bx + 24, by + 92, "Click a row to change it", 2, fb_rgb(120, 140, 180));

    for (int i = 0; i < 3; i++) {
        UINT32 rx, ry, rw, rh;

        settings_row_rect(i, &rx, &ry, &rw, &rh);
        UINT32 bg = (i < 2) ? fb_rgb(28, 32, 68) : fb_rgb(22, 24, 50);
        UINT32 edge = (i < 2) ? fb_rgb(80, 110, 190) : fb_rgb(48, 56, 96);

        fb_rect(rx, ry, rw, 2, edge);
        fb_rect(rx, ry + rh - 2, rw, 2, edge);
        fb_rect(rx, ry, 2, rh, edge);
        fb_rect(rx + rw - 2, ry, 2, rh, edge);
        fb_rect(rx + 2, ry + 2, rw - 4, rh - 4, bg);
        if (i == 0) {
            wm_title_text(rx + 18, ry + 12, "Display resolution", 2, fb_rgb(210, 225, 255));
            char val[32];
            int n = 0;
            UINT32 w = bi->fb_width, h = bi->fb_height;

            char tmp[12];
            int t = 0;

            { UINT32 v = w; char b[12]; int k = 0; if (!v) b[k++] = '0'; while (v) { b[k++] = (char)('0' + v % 10); v /= 10; } while (k) tmp[t++] = b[--k]; }
            for (int k = 0; k < t; k++) val[n++] = tmp[k];
            val[n++] = 'x'; val[n++] = ' ';
            t = 0;
            { UINT32 v = h; char b[12]; int k = 0; if (!v) b[k++] = '0'; while (v) { b[k++] = (char)('0' + v % 10); v /= 10; } while (k) tmp[t++] = b[--k]; }
            for (int k = 0; k < t; k++) val[n++] = tmp[k];
            val[n] = 0;
            UINT32 tw = settings_text_w(val, 2);

            wm_title_text(rx + rw - tw - 20, ry + 12, val, 2, fb_rgb(150, 230, 255));
            wm_title_text(rx + 18, ry + 36, "Click to switch between 1920x1080 and 1280x800", 2, fb_rgb(130, 150, 190));
        } else if (i == 1) {
            wm_title_text(rx + 18, ry + 12, "Wallpaper", 2, fb_rgb(210, 225, 255));
            const char *wn = settings_wallpaper_name(wallpaper_theme & 3);
            UINT32 tw = settings_text_w(wn, 2);

            wm_title_text(rx + rw - tw - 20, ry + 12, wn, 2, fb_rgb(150, 230, 255));
            wm_title_text(rx + 18, ry + 36, "Click to cycle the desktop wallpaper theme", 2, fb_rgb(130, 150, 190));
        } else {
            wm_title_text(rx + 18, ry + 12, "PlasmaOS 1.0", 2, fb_rgb(210, 225, 255));
            wm_title_text(rx + 18, ry + 36, "x86_64 kernel, own graphics, HTML/CSS/JS browser", 2, fb_rgb(130, 150, 190));
        }
    }
}

static void settings_click(int mx, int my)
{
    for (int i = 0; i < 2; i++) {
        UINT32 rx, ry, rw, rh;

        settings_row_rect(i, &rx, &ry, &rw, &rh);
        if (mx >= (int)rx && mx < (int)(rx + rw) && my >= (int)ry && my < (int)(ry + rh)) {
            if (i == 0) {
                if (bi->fb_width == 1920 && bi->fb_height == 1080) {
                    mode_w = 1280;
                    mode_h = 800;
                } else {
                    mode_w = 1920;
                    mode_h = 1080;
                }
                mode_requested = 1;
                slog("[settings] resolution -> ");
                slog_dec((UINT64)mode_w);
                slog("x");
                slog_dec((UINT64)mode_h);
                slog("\n");
            } else {
                wallpaper_theme = (wallpaper_theme + 1) & 3;
                slog("[settings] wallpaper -> ");
                slog(settings_wallpaper_name(wallpaper_theme));
                slog("\n");
                window_repaint();
            }
            return;
        }
    }
}
