/* PlasmaOS Wi-Fi app - scan/manage networks (virtual radio backend).
 *
 * QEMU and VirtualBox emulate Ethernet NICs, not 802.11 radios, and a real
 * card would need a chipset driver plus a WPA2/WPA3 supplicant. So this app
 * ships with a virtual radio: ten built-in test networks covering 5 GHz /
 * 2.4 GHz and open / WPA2 / WPA3 / WPA2-Enterprise / WPA3-Enterprise. The UX
 * is the real thing: continuous scanning while open, 5 GHz listed first,
 * 2.4 GHz tagged with a warning, click to connect, open joins immediately,
 * WPA asks for a password (8+ chars), enterprise asks for username + password,
 * the connected network is pinned to the top in green, and the connection
 * survives closing the app. Logs go to serial as [wifi] lines.
 */

#define WIFI_MAX 16

typedef struct {
    char ssid[24];                              /* inline: kernel is PIE, no pointer tables */
    UINT8 band;                                 /* 5 or 24 */
    UINT8 sec;                                  /* 0 open, 1 wpa2, 2 wpa3, 3 wpa2e, 4 wpa3e */
    int base_signal;
    int signal;
} WIFI_AP;

static WIFI_AP wifi_aps[] = {
    { "PlasmaGuest",     5, 0, -46, -46 },
    { "HomeNet",         5, 1, -52, -52 },
    { "OfficeSecure",    5, 2, -55, -55 },
    { "CorpNet",         5, 3, -58, -58 },
    { "University",      5, 4, -61, -61 },
    { "CoffeeShop",     24, 0, -50, -50 },
    { "HomeNet 2.4",    24, 1, -54, -54 },
    { "OfficeSecure 2.4", 24, 2, -62, -62 },
    { "CorpNet 2.4",    24, 3, -67, -67 },
    { "PlazaWiFi",      24, 0, -70, -70 },
};

static int wifi_n = (int)(sizeof wifi_aps / sizeof wifi_aps[0]);
static int wifi_order[WIFI_MAX];
static int wifi_connected_ap = -1;
static int wifi_inited;
static int wifi_scroll;
static int wifi_list_top;
static int wifi_last_scan;
static volatile int wifi_dirty;

/* modal connect dialog */
static int wifi_dialog;
static int wifi_dlg_ap;
static int wifi_field;                          /* enterprise: 0 user, 1 pw; personal: 0 pw */
static char wifi_user[48];
static int wifi_user_len;
static char wifi_pw[64];
static int wifi_pw_len;
static char wifi_err[64];

static int wifi_sec_enterprise(UINT8 sec)
{
    return sec == 3 || sec == 4;
}

static const char *wifi_sec_name(UINT8 sec)
{
    switch (sec) {
    case 0: return "OPEN";
    case 1: return "WPA2";
    case 2: return "WPA3";
    case 3: return "WPA2 ENTERPRISE";
    default: return "WPA3 ENTERPRISE";
    }
}

static UINT32 wifi_tw(const char *s, UINT32 scale)
{
    UINT32 n = 0;

    while (s[n]) n++;
    if (!n) return 0;
    return n * 6 * scale - scale;
}

static void wifi_put(UINT32 x, UINT32 y, UINT32 scale, UINT32 color, const char *s)
{
    while (*s) {
        draw_glyph(*s, x, y, scale, color);
        x += 6 * scale;
        s++;
    }
}

static void wifi_cat(char *dst, int cap, int *len, const char *src)
{
    while (*src && *len < cap - 1) dst[(*len)++] = *src++;
    dst[*len] = 0;
}

static int wifi_is_connected(void)
{
    return wifi_connected_ap >= 0;
}

static const char *wifi_connected_ssid(void)
{
    return wifi_connected_ap >= 0 ? wifi_aps[wifi_connected_ap].ssid : "";
}

/* 5 GHz first, connected network pinned on top, then stronger signal first */
static int wifi_better(int a, int b)
{
    if (a == wifi_connected_ap && b != wifi_connected_ap) return 1;
    if (b == wifi_connected_ap && a != wifi_connected_ap) return 0;
    if (wifi_aps[a].band != wifi_aps[b].band) return wifi_aps[a].band == 5;
    if (wifi_aps[a].signal != wifi_aps[b].signal) return wifi_aps[a].signal > wifi_aps[b].signal;
    return a < b;
}

static void wifi_sort(void)
{
    for (int i = 0; i < wifi_n; i++) wifi_order[i] = i;
    for (int i = 1; i < wifi_n; i++) {
        int k = wifi_order[i], j = i - 1;

        while (j >= 0 && wifi_better(k, wifi_order[j])) {
            wifi_order[j + 1] = wifi_order[j];
            j--;
        }
        wifi_order[j + 1] = k;
    }
}

static void wifi_scan(int verbose)
{
    for (int i = 0; i < wifi_n; i++) {
        int v = (int)(((ticks / 100) + (UINT64)i * 3) % 9) - 4;

        wifi_aps[i].signal = wifi_aps[i].base_signal + v;
    }
    wifi_sort();
    if (verbose) {
        slog("[wifi] scan ");
        slog_dec((UINT64)wifi_n);
        slog(" networks, 5ghz first");
        if (wifi_connected_ap >= 0) {
            slog(", connected \"");
            slog(wifi_connected_ssid());
            slog("\"");
        }
        slog("\n");
    }
}

/* window/viewport layout */
static void wifi_list_rect(UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    UINT32 bx, by, bw, bh;

    browser_rect(&bx, &by, &bw, &bh);
    *x = bx + 16;
    *y = by + 82;
    *w = bw > 32 ? bw - 32 : 1;
    *h = bh > 96 ? bh - 96 : 1;
}

#define WIFI_ROW_H 56
#define WIFI_ROW_BOX 48

static int wifi_visible_rows(void)
{
    UINT32 x, y, w, h;

    wifi_list_rect(&x, &y, &w, &h);
    return (int)(h / WIFI_ROW_H);
}

static int wifi_max_scroll(void)
{
    int m = wifi_n - wifi_visible_rows();

    return m > 0 ? m : 0;
}

static void wifi_scroll_by(int delta)
{
    int maxs, v;

    maxs = wifi_max_scroll();
    v = wifi_scroll - delta * 2;
    if (v < 0) v = 0;
    if (v > maxs) v = maxs;
    if (v != wifi_scroll) {
        wifi_scroll = v;
        wifi_dirty = 1;
        slog("[wifi] scroll -> ");
        slog_dec((UINT64)wifi_scroll);
        slog("/");
        slog_dec((UINT64)maxs);
        slog("\n");
    }
}

typedef struct {
    UINT32 dx, dy, dw, dh;
    UINT32 fx[2][4];                            /* [0] user/only pw, [1] pw */
    UINT32 ok[4];
    UINT32 can[4];
    int enterprise;
} WIFI_DLG_L;

static void wifi_dlg_layout(WIFI_DLG_L *L)
{
    UINT32 bx, by, bw, bh;
    UINT32 dw, dh;

    browser_rect(&bx, &by, &bw, &bh);
    L->enterprise = wifi_dlg_ap >= 0 && wifi_sec_enterprise(wifi_aps[wifi_dlg_ap].sec);
    dw = bw > 900 ? 700 : (bw > 460 ? bw - 80 : bw - 24);
    dh = L->enterprise ? 344 : 284;
    if (dh > bh - 20) dh = bh - 20;
    L->dw = dw;
    L->dh = dh;
    L->dx = bx + (bw > dw ? (bw - dw) / 2 : 0);
    L->dy = by + (bh > dh ? (bh - dh) / 2 : 0);

    if (L->enterprise) {
        L->fx[0][0] = L->dx + 26; L->fx[0][1] = L->dy + 102;
        L->fx[0][2] = L->dw - 52; L->fx[0][3] = 36;
        L->fx[1][0] = L->dx + 26; L->fx[1][1] = L->dy + 168;
        L->fx[1][2] = L->dw - 52; L->fx[1][3] = 36;
    } else {
        L->fx[0][0] = L->dx + 26; L->fx[0][1] = L->dy + 108;
        L->fx[0][2] = L->dw - 52; L->fx[0][3] = 36;
        L->fx[1][0] = 0; L->fx[1][1] = 0; L->fx[1][2] = 0; L->fx[1][3] = 0;
    }
    L->ok[0] = L->dx + L->dw - 26 - 112 - 14 - 92;
    L->ok[1] = L->dy + L->dh - 56;
    L->ok[2] = 112;
    L->ok[3] = 34;
    L->can[0] = L->dx + L->dw - 26 - 92;
    L->can[1] = L->ok[1];
    L->can[2] = 92;
    L->can[3] = 34;
}

static void wifi_draw_field(const UINT32 r[4], const char *text, int len, int focused, int mask)
{
    char buf[64];
    int n = len > 63 ? 63 : len;

    for (int i = 0; i < n; i++) buf[i] = mask ? '*' : text[i];
    buf[n] = 0;

    fb_rect(r[0], r[1], r[2], r[3], fb_rgb(12, 14, 30));
    {
        UINT32 edge = focused ? fb_rgb(0, 200, 255) : fb_rgb(58, 66, 110);

        fb_rect(r[0], r[1], r[2], 2, edge);
        fb_rect(r[0], r[1] + r[3] - 2, r[2], 2, edge);
        fb_rect(r[0], r[1], 2, r[3], edge);
        fb_rect(r[0] + r[2] - 2, r[1], 2, r[3], edge);
    }
    {
        UINT32 tx = r[0] + 10, ty = r[1] + (r[3] - 14) / 2;
        UINT32 maxc = (r[2] - 24) / 12;
        int show = n;

        if ((UINT32)show > maxc) show = (int)maxc;
        for (int i = 0; i < show; i++)
            draw_glyph(buf[i], tx + (UINT32)i * 12, ty, 2, fb_rgb(230, 236, 255));
        if (focused && ((ticks / 50) & 1))
            fb_rect(tx + (UINT32)show * 12, ty, 8, 14, fb_rgb(0, 190, 255));
    }
}

static void wifi_draw_dialog(void)
{
    WIFI_DLG_L L;
    char title[96];
    int tl = 0;
    UINT32 bx, by, bw, bh;

    wifi_dlg_layout(&L);
    browser_rect(&bx, &by, &bw, &bh);

    /* dim the app behind the dialog with dark blocks */
    fb_rect(bx + 2, by + 36, bw - 4, bh - 38, fb_rgb(6, 8, 16));
    fb_rect(L.dx - 2, L.dy - 2, L.dw + 4, L.dh + 4, fb_rgb(0, 190, 255));
    fb_rect(L.dx, L.dy, L.dw, L.dh, fb_rgb(18, 20, 42));

    wifi_cat(title, (int)sizeof title, &tl, "CONNECT TO ");
    wifi_cat(title, (int)sizeof title, &tl, wifi_aps[wifi_dlg_ap].ssid);
    wifi_put(L.dx + 26, L.dy + 18, 3, fb_rgb(200, 220, 255), title);

    {
        const char *sub = L.enterprise
            ? (wifi_aps[wifi_dlg_ap].sec == 3 ? "WPA2 ENTERPRISE - USERNAME + PASSWORD"
                                              : "WPA3 ENTERPRISE - USERNAME + PASSWORD")
            : (wifi_aps[wifi_dlg_ap].sec == 1 ? "WPA2 PERSONAL - PASSWORD REQUIRED"
                                              : "WPA3 PERSONAL - PASSWORD REQUIRED");

        wifi_put(L.dx + 26, L.dy + 52, 2, fb_rgb(140, 160, 200), sub);
    }

    if (L.enterprise) {
        wifi_put(L.dx + 26, L.dy + 80, 2, fb_rgb(160, 180, 220), "USERNAME");
        wifi_draw_field(L.fx[0], wifi_user, wifi_user_len, wifi_field == 0, 0);
        wifi_put(L.dx + 26, L.dy + 146, 2, fb_rgb(160, 180, 220), "PASSWORD");
        wifi_draw_field(L.fx[1], wifi_pw, wifi_pw_len, wifi_field == 1, 1);
    } else {
        wifi_put(L.dx + 26, L.dy + 86, 2, fb_rgb(160, 180, 220), "PASSWORD");
        wifi_draw_field(L.fx[0], wifi_pw, wifi_pw_len, wifi_field == 0, 1);
    }
    if (wifi_err[0])
        wifi_put(L.dx + 26, L.dy + L.dh - 84, 2, fb_rgb(255, 120, 120), wifi_err);

    /* buttons */
    fb_rect(L.ok[0] - 2, L.ok[1] - 2, L.ok[2] + 4, L.ok[3] + 4, fb_rgb(70, 230, 140));
    fb_rect(L.ok[0], L.ok[1], L.ok[2], L.ok[3], fb_rgb(20, 52, 40));
    wifi_put(L.ok[0] + (L.ok[2] - wifi_tw("CONNECT", 2)) / 2,
             L.ok[1] + 10, 2, fb_rgb(200, 255, 220), "CONNECT");

    fb_rect(L.can[0] - 2, L.can[1] - 2, L.can[2] + 4, L.can[3] + 4, fb_rgb(230, 110, 110));
    fb_rect(L.can[0], L.can[1], L.can[2], L.can[3], fb_rgb(40, 20, 26));
    wifi_put(L.can[0] + (L.can[2] - wifi_tw("CANCEL", 2)) / 2,
             L.can[1] + 10, 2, fb_rgb(255, 190, 190), "CANCEL");
}

static void wifi_draw_window(void)
{
    UINT32 bx, by, bw, bh, lx, ly, lw, lh;
    UINT32 minx, maxx, closex;
    UINT32 sx = cur_x, sy = cur_y, sc = text_color, ss = text_scale;
    int connected = wifi_connected_ap >= 0;

    browser_rect(&bx, &by, &bw, &bh);
    wifi_list_rect(&lx, &ly, &lw, &lh);

    fb_rect(bx - 4, by - 4, bw + 8, bh + 8, fb_rgb(18, 18, 44));
    fb_rect(bx, by, bw, bh, fb_rgb(10, 10, 20));
    fb_rect(bx, by, bw, 34, fb_rgb(28, 28, 62));
    fb_rect(bx, by + 34, bw, 2, connected ? fb_rgb(70, 230, 140) : fb_rgb(0, 190, 255));
    fb_rect(bx, by + 36, 2, bh - 36, fb_rgb(46, 46, 92));
    fb_rect(bx + bw - 2, by + 36, 2, bh - 36, fb_rgb(46, 46, 92));
    fb_rect(bx, by + bh - 2, bw, 2, fb_rgb(46, 46, 92));

    wifi_put(bx + 14, by + 10, 2, fb_rgb(200, 220, 255), "WIFI");
    {
        const char *scan = "SCANNING";
        UINT32 dots = (ticks / 25) % 4;
        char s[16];
        int n = 0;

        while (*scan) s[n++] = *scan++;
        for (UINT32 d = 0; d < dots && n < 14; d++) s[n++] = '.';
        s[n] = 0;
        wifi_put(bx + 90, by + 10, 2, fb_rgb(90, 190, 255), s);
    }

    title_btn_rects(bx, by, bw, &minx, &maxx, &closex);
    (void)minx; (void)maxx;
    draw_title_box(closex, by + 8, fb_rgb(28, 28, 62), fb_rgb(150, 170, 220));
    for (UINT32 i = 0; i < 10; i++) {
        fb_rect(closex + 5 + i, by + 12 + i, 2, 2, fb_rgb(255, 140, 140));
        fb_rect(closex + 14 - i, by + 12 + i, 2, 2, fb_rgb(255, 140, 140));
    }

    /* status bar */
    fb_rect(bx + 2, by + 38, bw - 4, 34, fb_rgb(14, 16, 36));
    if (connected) {
        char st[96];
        int sl = 0;

        wifi_cat(st, (int)sizeof st, &sl, "CONNECTED: ");
        wifi_cat(st, (int)sizeof st, &sl, wifi_connected_ssid());
        wifi_put(bx + 16, by + 48, 2, fb_rgb(80, 235, 150), st);
    } else {
        wifi_put(bx + 16, by + 48, 2, fb_rgb(130, 144, 178), "NOT CONNECTED - CLICK A NETWORK TO JOIN");
    }

    /* network rows */
    for (int vi = 0; vi < wifi_visible_rows(); vi++) {
        int idx = wifi_scroll + vi;
        int ap;
        UINT32 ry = ly + (UINT32)vi * WIFI_ROW_H;
        int is_conn;
        const WIFI_AP *A;
        UINT32 edge, body;

        if (idx >= wifi_n) break;
        ap = wifi_order[idx];
        A = &wifi_aps[ap];
        is_conn = ap == wifi_connected_ap;

        edge = is_conn ? fb_rgb(70, 230, 140) : fb_rgb(44, 52, 96);
        body = is_conn ? fb_rgb(14, 46, 34) : fb_rgb(20, 22, 48);
        fb_rect(lx, ry, lw - 16, WIFI_ROW_BOX, body);
        fb_rect(lx, ry, lw - 16, 2, edge);
        fb_rect(lx, ry + WIFI_ROW_BOX - 2, lw - 16, 2, edge);
        fb_rect(lx, ry, 2, WIFI_ROW_BOX, edge);
        fb_rect(lx + lw - 18, ry, 2, WIFI_ROW_BOX, edge);

        /* signal bars */
        {
            int bars = A->signal >= -52 ? 4 : (A->signal >= -60 ? 3 : (A->signal >= -68 ? 2 : 1));
            UINT32 bc = is_conn ? fb_rgb(80, 235, 150) : fb_rgb(150, 190, 240);

            for (int b = 0; b < 4; b++) {
                UINT32 bh2 = 6 + (UINT32)b * 4;
                UINT32 bxx = lx + 14 + (UINT32)b * 6;

                fb_rect(bxx, ry + WIFI_ROW_BOX - 10 - bh2, 4, bh2,
                        b < bars ? bc : fb_rgb(58, 64, 96));
            }
        }

        wifi_put(lx + 46, ry + 7, 3, fb_rgb(232, 238, 255), A->ssid);
        wifi_put(lx + 46, ry + 30, 2, fb_rgb(150, 165, 205), wifi_sec_name(A->sec));

        if (is_conn) {
            const char *ct = "CONNECTED";
            UINT32 cw = wifi_tw(ct, 2);

            wifi_put(lx + lw - 30 - cw, ry + 8, 2, fb_rgb(80, 235, 150), ct);
            if (A->band == 5)
                wifi_put(lx + lw - 30 - wifi_tw("5GHZ", 2), ry + 30, 2, fb_rgb(90, 210, 255), "5GHZ");
            else
                wifi_put(lx + lw - 30 - wifi_tw("! 2.4GHZ - WARNING", 2), ry + 30, 2,
                         fb_rgb(255, 190, 80), "! 2.4GHZ - WARNING");
        } else if (A->band == 5) {
            const char *bt = "5GHZ";
            UINT32 tw = wifi_tw(bt, 2);

            wifi_put(lx + lw - 30 - tw, ry + 16, 2, fb_rgb(90, 210, 255), bt);
        } else {
            const char *bt = "! 2.4GHZ - WARNING: SLOWER";
            UINT32 tw = wifi_tw(bt, 2);

            wifi_put(lx + lw - 30 - tw, ry + 16, 2, fb_rgb(255, 190, 80), bt);
        }
    }

    /* scrollbar */
    {
        int maxs = wifi_max_scroll();

        if (maxs > 0) {
            UINT32 tx = lx + lw - 8;
            UINT32 th = lh;
            UINT32 thumb = th * (UINT32)wifi_visible_rows() / (UINT32)wifi_n;

            if (thumb < 24) thumb = 24;
            fb_rect(tx, ly, 6, th, fb_rgb(30, 34, 66));
            fb_rect(tx, ly + (UINT32)((UINT64)wifi_scroll * (th - thumb) / (UINT64)maxs),
                    6, thumb, fb_rgb(90, 190, 255));
        }
    }

    if (wifi_dialog) wifi_draw_dialog();

    cur_x = sx; cur_y = sy; text_color = sc; text_scale = ss;
}

static void wifi_start_connect(int ap)
{
    const WIFI_AP *A = &wifi_aps[ap];

    if (ap == wifi_connected_ap) return;
    if (A->sec == 0) {
        wifi_connected_ap = ap;
        wifi_scroll = 0;
        wifi_sort();
        wifi_dirty = 1;
        slog("[wifi] connect \"");
        slog(A->ssid);
        slog("\" (open) -> connected\n");
        return;
    }
    wifi_dialog = 1;
    wifi_dlg_ap = ap;
    wifi_field = 0;
    wifi_user_len = 0;
    wifi_user[0] = 0;
    wifi_pw_len = 0;
    wifi_pw[0] = 0;
    wifi_err[0] = 0;
    wifi_dirty = 1;
    slog("[wifi] prompt ");
    slog(wifi_sec_enterprise(A->sec) ? "enterprise" : (A->sec == 1 ? "wpa2" : "wpa3"));
    slog(" \"");
    slog(A->ssid);
    slog("\"\n");
}

static void wifi_dialog_close(void)
{
    wifi_dialog = 0;
    wifi_pw_len = 0;
    wifi_pw[0] = 0;
    wifi_user_len = 0;
    wifi_user[0] = 0;
    wifi_err[0] = 0;
    wifi_dirty = 1;
}

static void wifi_dialog_submit(void)
{
    WIFI_DLG_L L;
    const WIFI_AP *A = &wifi_aps[wifi_dlg_ap];

    wifi_dlg_layout(&L);
    if (L.enterprise && wifi_user_len == 0) {
        wifi_err[0] = 'U'; wifi_err[1] = 'S'; wifi_err[2] = 'E'; wifi_err[3] = 'R';
        wifi_err[4] = 'N'; wifi_err[5] = 'A'; wifi_err[6] = 'M'; wifi_err[7] = 'E';
        wifi_err[8] = ' '; wifi_err[9] = 'R'; wifi_err[10] = 'E'; wifi_err[11] = 'Q';
        wifi_err[12] = 'U'; wifi_err[13] = 'I'; wifi_err[14] = 'R'; wifi_err[15] = 'E';
        wifi_err[16] = 'D'; wifi_err[17] = 0;
        slog("[wifi] username required\n");
        wifi_dirty = 1;
        return;
    }
    if (wifi_pw_len < 8) {
        wifi_err[0] = 'P'; wifi_err[1] = 'A'; wifi_err[2] = 'S'; wifi_err[3] = 'S';
        wifi_err[4] = 'W'; wifi_err[5] = 'O'; wifi_err[6] = 'R'; wifi_err[7] = 'D';
        wifi_err[8] = ' '; wifi_err[9] = 'M'; wifi_err[10] = 'U'; wifi_err[11] = 'S';
        wifi_err[12] = 'T'; wifi_err[13] = ' '; wifi_err[14] = 'B'; wifi_err[15] = 'E';
        wifi_err[16] = ' '; wifi_err[17] = '8'; wifi_err[18] = '+'; wifi_err[19] = ' ';
        wifi_err[20] = 'C'; wifi_err[21] = 'H'; wifi_err[22] = 'A'; wifi_err[23] = 'R';
        wifi_err[24] = 'S'; wifi_err[25] = 0;
        slog("[wifi] password too short (min 8)\n");
        wifi_dirty = 1;
        return;
    }
    wifi_connected_ap = wifi_dlg_ap;
    wifi_scroll = 0;
    wifi_sort();
    slog("[wifi] connect \"");
    slog(A->ssid);
    slog("\" (");
    slog(wifi_sec_enterprise(A->sec) ? "enterprise" : (A->sec == 1 ? "wpa2" : "wpa3"));
    slog(") -> connected\n");
    wifi_dialog_close();
}

static int wifi_hit(const UINT32 r[4], int mx, int my)
{
    return mx >= (int)r[0] && mx < (int)(r[0] + r[2]) &&
           my >= (int)r[1] && my < (int)(r[1] + r[3]);
}

static void wifi_click(int mx, int my)
{
    UINT32 lx, ly, lw, lh;

    if (!wifi_inited) wifi_open();
    if (wifi_dialog) {
        WIFI_DLG_L L;

        wifi_dlg_layout(&L);
        if (wifi_hit(L.ok, mx, my)) {
            wifi_dialog_submit();
            return;
        }
        if (wifi_hit(L.can, mx, my)) {
            slog("[wifi] cancel\n");
            wifi_dialog_close();
            return;
        }
        if (L.enterprise && wifi_hit(L.fx[0], mx, my)) {
            wifi_field = 0;
            wifi_dirty = 1;
            return;
        }
        if (wifi_hit(L.fx[L.enterprise ? 1 : 0], mx, my)) {
            wifi_field = L.enterprise ? 1 : 0;
            wifi_dirty = 1;
            return;
        }
        return;
    }

    wifi_list_rect(&lx, &ly, &lw, &lh);
    if (mx < (int)lx || mx >= (int)(lx + lw - 16) || my < (int)ly || my >= (int)(ly + lh))
        return;
    {
        int vi = (my - (int)ly) / WIFI_ROW_H;
        int in_box = (my - (int)ly) % WIFI_ROW_H;
        int idx = wifi_scroll + vi;

        if (in_box >= WIFI_ROW_BOX || idx < 0 || idx >= wifi_n) return;
        wifi_start_connect(wifi_order[idx]);
    }
}

static void wifi_kbd(UINT8 sc, char c)
{
    if (!wifi_inited) wifi_open();
    if (!wifi_dialog) return;
    {
        WIFI_DLG_L L;

        wifi_dlg_layout(&L);
        if (sc == 0x0F && L.enterprise) {        /* Tab switches fields */
            wifi_field ^= 1;
            wifi_dirty = 1;
            return;
        }
        if (sc == 0x0E) {                        /* backspace */
            if (L.enterprise && wifi_field == 0) {
                if (wifi_user_len > 0) wifi_user[--wifi_user_len] = 0;
            } else if (wifi_pw_len > 0) {
                wifi_pw[--wifi_pw_len] = 0;
            }
            wifi_dirty = 1;
            return;
        }
        if (c == '\n') {
            wifi_dialog_submit();
            return;
        }
        if (!c || (UINT8)c < 32) return;
        if (L.enterprise && wifi_field == 0) {
            if (wifi_user_len < (int)sizeof wifi_user - 1) {
                wifi_user[wifi_user_len++] = c;
                wifi_user[wifi_user_len] = 0;
            }
        } else {
            if (wifi_pw_len < (int)sizeof wifi_pw - 1) {
                wifi_pw[wifi_pw_len++] = c;
                wifi_pw[wifi_pw_len] = 0;
            }
        }
        wifi_dirty = 1;
    }
}

static void wifi_open(void)
{
    if (!wifi_inited) {
        wifi_inited = 1;
        slog("[wifi] virtual radio: ");
        slog_dec((UINT64)wifi_n);
        slog(" test networks (QEMU/VBox emulate Ethernet, not 802.11)\n");
    }
    wifi_scroll = 0;
    wifi_dialog = 0;
    wifi_scan(1);
    wifi_last_scan = (int)ticks;
    wifi_dirty = 1;
    if (wifi_connected_ap >= 0) {
        slog("[wifi] open, connected to \"");
        slog(wifi_connected_ssid());
        slog("\"\n");
    } else {
        slog("[wifi] open, not connected\n");
    }
}

static void wifi_poll(void)
{
    if (active_app == 2) {
        if ((int)ticks - wifi_last_scan >= 200) {   /* constantly scan while open */
            wifi_last_scan = (int)ticks;
            wifi_scan(1);
            wifi_dirty = 1;
        }
    }
    if (wifi_dirty) {
        wifi_dirty = 0;
        if (active_app == 2) window_repaint();
    }
}

static void wifi_relayout(void)
{
    int maxs;

    wifi_list_top = 0;
    maxs = wifi_max_scroll();
    if (wifi_scroll > maxs) wifi_scroll = maxs;
    wifi_dirty = 1;
}
