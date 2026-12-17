/* ---- PlasmaOS app launcher (Windows key / taskbar logo) ---- */

static const int launcher_apps[APP_N] = { APP_TERM, APP_BROWSER, APP_WIFI, APP_SETTINGS };

static const char LAUNCH_STRBLOB[] = "terminal shell console command prompt\0browser web internet http html css js\0wifi wireless network internet\0settings preferences display resolution wallpaper system\0\0";

static const char *launcher_keywords(int app)
{
    int off = 164;

    if (app == APP_TERM) off = 0;
    else if (app == APP_BROWSER) off = 38;
    else if (app == APP_WIFI) off = 76;
    else if (app == APP_SETTINGS) off = 107;
    return LAUNCH_STRBLOB + off;
}

static char l_lower(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c + 32);
    return c;
}

static int l_contains_ci(const char *hay, const char *q, int qn)
{
    if (qn <= 0) return 1;
    for (int i = 0; hay && hay[i]; i++) {
        int k = 0;

        while (k < qn && hay[i + k] && l_lower(hay[i + k]) == l_lower(q[k])) k++;
        if (k == qn) return 1;
    }
    return 0;
}

static int launcher_matches(int app)
{
    if (launcher_query_len <= 0) return 1;
    if (l_contains_ci(app_title(app), launcher_query, launcher_query_len)) return 1;
    if (l_contains_ci(launcher_keywords(app), launcher_query, launcher_query_len)) return 1;
    return 0;
}

static int launcher_filter(int *ids)
{
    int n = 0;

    for (int i = 0; i < APP_N; i++) {
        if (launcher_matches(launcher_apps[i])) ids[n++] = launcher_apps[i];
    }
    return n;
}

static void launcher_geom(int *count, UINT32 *lx, UINT32 *ly, UINT32 *lw, UINT32 *lh)
{
    int ids[APP_N];
    int n = launcher_filter(ids);
    UINT32 sw = bi->fb_width, sh = bi->fb_height;
    UINT32 w = sw > 460 ? 420 : (sw > 300 ? sw - 40 : 260);
    int rows = n > 0 ? n : 1;
    UINT32 h = 56 + (UINT32)rows * 40 + 10;
    int y = (int)sh - (int)PANEL_H - (int)h - 10;

    if (y < 8) y = 8;
    if (launcher_sel >= n) launcher_sel = n > 0 ? n - 1 : 0;
    if (launcher_sel < 0) launcher_sel = 0;
    *count = n;
    *lx = 16;
    *ly = (UINT32)y;
    *lw = w;
    *lh = h;
}

static void launcher_launch(int app);

#define LAUNCHER_PWR_W 58
#define LAUNCHER_PWR_H 34

static void launcher_power_geom(UINT32 lx, UINT32 ly, UINT32 lw,
                                UINT32 *rx, UINT32 *sx, UINT32 *py)
{
    *py = ly + 12;
    *sx = lx + lw - 12 - LAUNCHER_PWR_W;
    *rx = *sx - 6 - LAUNCHER_PWR_W;
}

static void launcher_power_button(UINT32 x, UINT32 y, const char *label, UINT32 accent)
{
    fb_rect(x, y, LAUNCHER_PWR_W, LAUNCHER_PWR_H, fb_rgb(24, 28, 62));
    fb_rect(x, y, LAUNCHER_PWR_W, 2, accent);
    fb_rect(x, y + LAUNCHER_PWR_H - 2, LAUNCHER_PWR_W, 2, accent);
    fb_rect(x, y, 2, LAUNCHER_PWR_H, accent);
    fb_rect(x + LAUNCHER_PWR_W - 2, y, 2, LAUNCHER_PWR_H, accent);
    int tl = 0;
    while (label[tl]) tl++;
    UINT32 tx = x + (LAUNCHER_PWR_W > (UINT32)(tl * 6) ? (LAUNCHER_PWR_W - (UINT32)(tl * 6)) / 2 : 3);
    wm_title_text(tx, y + 13, label, 1, fb_rgb(235, 242, 255));
}

static void launcher_activate(int item)
{
    if (item == 100 || item == 101) {
        int reboot = item == 100;
        slog(reboot ? "[launcher] reboot\n" : "[launcher] shutdown\n");
        if (launcher_open) launcher_close();
        if (reboot) {
            outb(0x64, 0xFE);               /* keyboard controller reset */
            for (;;) __asm__ __volatile__("hlt");
        } else {
            poweroff();
        }
        return;
    }
    launcher_launch(item);
}

static void launcher_draw(void)
{
    if (!launcher_open) return;
    int n;
    UINT32 lx, ly, lw, lh;
    int ids[APP_N];

    launcher_geom(&n, &lx, &ly, &lw, &lh);
    n = launcher_filter(ids);

    /* shadow + panel + border */
    fb_rect(lx + 5, ly + 5, lw, lh, fb_rgb(4, 6, 16));
    fb_rect(lx, ly, lw, 2, fb_rgb(0, 190, 255));
    fb_rect(lx, ly + lh - 2, lw, 2, fb_rgb(0, 190, 255));
    fb_rect(lx, ly, 2, lh, fb_rgb(0, 190, 255));
    fb_rect(lx + lw - 2, ly, 2, lh, fb_rgb(0, 190, 255));
    fb_rect(lx + 2, ly + 2, lw - 4, lh - 4, fb_rgb(18, 20, 46));

    /* search field + power buttons */
    UINT32 pwr_rx, pwr_sx, pwr_y;
    launcher_power_geom(lx, ly, lw, &pwr_rx, &pwr_sx, &pwr_y);
    UINT32 sw = pwr_rx - (lx + 12) - 8;
    if (sw < 80) sw = 80;
    fb_rect(lx + 12, ly + 12, sw, 34, fb_rgb(8, 10, 26));
    fb_rect(lx + 12, ly + 12, sw, 2, fb_rgb(60, 80, 140));
    fb_rect(lx + 12, ly + 44, sw, 2, fb_rgb(60, 80, 140));
    if (launcher_query_len == 0) {
        wm_title_text(lx + 22, ly + 20, "Search apps...", 2, fb_rgb(100, 112, 150));
    } else {
        char q[34];
        int qn = launcher_query_len > 31 ? 31 : launcher_query_len;

        for (int i = 0; i < qn; i++) q[i] = launcher_query[i];
        q[qn] = 0;
        wm_title_text(lx + 22, ly + 20, q, 2, fb_rgb(230, 238, 255));
        if ((ticks / 50) & 1) fb_rect(lx + 22 + (UINT32)qn * 12 + 2, ly + 20, 8, 14, fb_rgb(0, 190, 255));
    }
    launcher_power_button(pwr_rx, pwr_y, "REBOOT", fb_rgb(80, 180, 255));
    launcher_power_button(pwr_sx, pwr_y, "SHUTDOWN", fb_rgb(255, 120, 100));

    /* results */
    for (int i = 0; i < n || (n == 0 && i == 0); i++) {
        UINT32 ry = ly + 56 + (UINT32)i * 40;
        UINT32 rx = lx + 10;
        UINT32 rw = lw - 20;

        if (n == 0) {
            wm_title_text(rx + 12, ry + 12, "No matching apps", 2, fb_rgb(130, 144, 178));
            break;
        }
        int app = ids[i];
        int sel = (i == launcher_sel);

        if (sel) {
            fb_rect(rx, ry, rw, 2, fb_rgb(120, 225, 255));
            fb_rect(rx, ry + 38, rw, 2, fb_rgb(120, 225, 255));
            fb_rect(rx, ry, 2, 40, fb_rgb(120, 225, 255));
            fb_rect(rx + rw - 2, ry, 2, 40, fb_rgb(120, 225, 255));
            fb_rect(rx + 2, ry + 2, rw - 4, 36, fb_rgb(38, 54, 110));
        } else {
            fb_rect(rx + 2, ry + 2, rw - 4, 36, fb_rgb(24, 26, 56));
        }
        taskbar_app_icon(app, rx, ry + 2, sel ? fb_rgb(150, 230, 255) : fb_rgb(120, 160, 220),
                         sel ? fb_rgb(38, 54, 110) : fb_rgb(24, 26, 56), 1);
        wm_title_text(rx + 46, ry + 12, app_title(app), 2, fb_rgb(225, 236, 255));
        if (sel) wm_title_text(rx + rw - 28, ry + 12, ">", 2, fb_rgb(150, 230, 255));
    }
}

static void launcher_launch(int app)
{
    slog("[launcher] launch ");
    slog(app_title(app));
    slog("\n");
    launcher_open = 0;
    launcher_query_len = 0;
    launcher_query[0] = 0;
    launcher_sel = 0;
    slog("[launcher] close\n");
    wm_launch_app(app);
}

static void launcher_close(void)
{
    if (!launcher_open) return;
    launcher_open = 0;
    launcher_query_len = 0;
    launcher_query[0] = 0;
    launcher_sel = 0;
    slog("[launcher] close\n");
    window_repaint();
}

static void launcher_show(void)
{
    launcher_open = 1;
    launcher_query_len = 0;
    launcher_query[0] = 0;
    launcher_sel = 0;
    slog("[launcher] open\n");
    window_repaint();
}

static void launcher_toggle(void)
{
    if (launcher_open) launcher_close();
    else launcher_show();
}

static void launcher_kbd(UINT8 sc, char c)
{
    int ids[APP_N];
    int n = launcher_filter(ids);

    if (sc == 0x0E) {                    /* backspace */
        if (launcher_query_len > 0) {
            launcher_query_len--;
            launcher_query[launcher_query_len] = 0;
            launcher_sel = 0;
            window_repaint();
        }
        return;
    }
    if (c == '\n') {
        if (n > 0 && launcher_sel >= 0 && launcher_sel < n) launcher_activate(ids[launcher_sel]);
        return;
    }
    if (sc == 0x0F) {                    /* Tab cycles forward */
        if (n > 0) {
            launcher_sel = (launcher_sel + 1) % n;
            window_repaint();
        }
        return;
    }
    if (!c || (UINT8)c < 32 || (UINT8)c >= 127) return;
    if (launcher_query_len < (int)sizeof launcher_query - 1) {
        launcher_query[launcher_query_len++] = c;
        launcher_query[launcher_query_len] = 0;
        launcher_sel = 0;
        window_repaint();
    }
}

static int launcher_ext_key(UINT8 sc)
{
    int ids[APP_N];
    int n;

    if (!launcher_open) return 0;
    n = launcher_filter(ids);
    if (n <= 0) return 1;
    if (sc == 0x48) {                    /* up arrow */
        launcher_sel = (launcher_sel + n - 1) % n;
        window_repaint();
        return 1;
    }
    if (sc == 0x50) {                    /* down arrow */
        launcher_sel = (launcher_sel + 1) % n;
        window_repaint();
        return 1;
    }
    if (sc == 0x1C) {                    /* keypad enter */
        if (launcher_sel >= 0 && launcher_sel < n) launcher_activate(ids[launcher_sel]);
        return 1;
    }
    return 1;
}

static int launcher_mouse_press(int mx, int my)
{
    if (!launcher_open) return 0;
    int n;
    UINT32 lx, ly, lw, lh;

    launcher_geom(&n, &lx, &ly, &lw, &lh);
    int ids[APP_N];

    n = launcher_filter(ids);
    if (mx >= (int)lx && mx < (int)(lx + lw) && my >= (int)ly && my < (int)(ly + lh)) {
        UINT32 pwr_rx, pwr_sx, pwr_y;
        launcher_power_geom(lx, ly, lw, &pwr_rx, &pwr_sx, &pwr_y);
        if (my >= (int)pwr_y && my < (int)(pwr_y + LAUNCHER_PWR_H)) {
            if (mx >= (int)pwr_rx && mx < (int)(pwr_rx + LAUNCHER_PWR_W)) {
                launcher_activate(100);
                return 1;
            }
            if (mx >= (int)pwr_sx && mx < (int)(pwr_sx + LAUNCHER_PWR_W)) {
                launcher_activate(101);
                return 1;
            }
        }
        if (my >= (int)(ly + 56)) {
            int idx = (my - (int)(ly + 56)) / 40;

            if (idx >= 0 && idx < n) launcher_activate(ids[idx]);
        }
        return 1;
    }
    launcher_close();
    return 1;
}
