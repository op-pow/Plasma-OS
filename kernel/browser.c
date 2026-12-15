/* PlasmaOS browser - a minimal HTML-over-HTTP windows app.
 *
 * Included by kernel.c after net.c. The browser is a second desktop app (the
 * taskbar switches between TERMINAL and BROWSER): a title bar, an editable URL
 * bar, and a text/html viewport. web pages are fetched with http_get()/DNS/TCP
 * from net.c (http:// only - there is no TLS), parsed to styled text lines
 * (headings, paragraphs, lists, <br>, entities; script/style/head skipped) and
 * rendered with the kernel's 5x7 font into the window. The mouse wheel scrolls
 * the page. No CSS, JavaScript, images or HTTPS.
 */

#define BROW_MAX_LINES 600
#define BROW_COLS 160
#define BROW_URL_MAX 160

typedef struct {
    char text[BROW_COLS];
    UINT8 len;
    UINT8 style;                /* 0 normal, 1 h1, 2 h2, 3 h3, 4 muted */
} BROW_LINE;

static UINT8 *brow_html;        /* raw response body, kept for reflow */
static UINT32 brow_html_len;
static UINT32 brow_html_cap;
static int brow_has_html;
static BROW_LINE *brow_lines;
static int brow_nlines;
static int brow_scroll;
static int brow_inited;
static char brow_url[BROW_URL_MAX];
static char brow_edit[BROW_URL_MAX];
static int brow_edit_len;
static int brow_fresh = 1;
static volatile int brow_repaint;
static volatile int brow_go;
static char brow_pending[BROW_URL_MAX];

static UINT32 brow_scale(UINT8 style)
{
    if (style == 1) return 4;
    if (style == 2) return 3;
    return 2;
}

static UINT32 brow_lh(UINT8 style)
{
    return 7 * brow_scale(style) + (style == 0 ? 8 : 10);
}

static UINT32 brow_color(UINT8 style)
{
    switch (style) {
    case 1: return fb_rgb(12, 44, 110);
    case 2: return fb_rgb(18, 62, 130);
    case 3: return fb_rgb(26, 84, 150);
    case 4: return fb_rgb(90, 96, 112);
    default: return fb_rgb(20, 24, 40);
    }
}

/* browser window geometry: same footprint as the terminal's normal window */
static void browser_rect(UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    UINT32 sw = bi->fb_width, sh = bi->fb_height;
    UINT32 mx = sw / 12, top = sh / 12, bot = PANEL_H + sh / 12;

    if (mx < 12) mx = 12;
    if (top < 12) top = 12;
    if (sh <= top + bot + 140) { top = 10; bot = PANEL_H + 10; }
    *x = mx;
    *y = top;
    *w = sw > 2 * mx ? sw - 2 * mx : sw;
    *h = sh > top + bot ? sh - top - bot : 100;
}

/* content viewport inside browser window */
static void browser_view(UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    UINT32 bx, by, bw, bh;

    browser_rect(&bx, &by, &bw, &bh);
    *x = bx + 12;
    *y = by + 74;
    *w = bw > 24 ? bw - 24 : 1;
    *h = bh > 82 ? bh - 82 : 1;
}

static int brow_cols(UINT8 style)
{
    UINT32 vw, vh;
    UINT32 x, y;
    int cols;

    browser_view(&x, &y, &vw, &vh);
    cols = (int)((vw - 14) / (6 * brow_scale(style)));
    if (cols < 4) cols = 4;
    if (cols > BROW_COLS - 1) cols = BROW_COLS - 1;
    return cols;
}

static void brow_add_line(const char *text, int len, UINT8 style)
{
    int n;

    if (!brow_lines || brow_nlines >= BROW_MAX_LINES) return;
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t')) len--;
    n = len;
    if (n > BROW_COLS - 1) n = BROW_COLS - 1;
    for (int i = 0; i < n; i++) brow_lines[brow_nlines].text[i] = text[i];
    brow_lines[brow_nlines].text[n] = 0;
    brow_lines[brow_nlines].len = (UINT8)n;
    brow_lines[brow_nlines].style = style;
    brow_nlines++;
}

/* ---- text writer with word wrap + paragraph/list handling ---- */

typedef struct {
    char text[BROW_COLS];
    int len;
    UINT8 style;
    int maxcols;
    int last_space;
    int pending_bullet;
    int pending_space;
} BROW_WRTR;

static void bw_set_style(BROW_WRTR *w, UINT8 style)
{
    w->style = style;
    w->maxcols = brow_cols(style);
}

static void bw_flush(BROW_WRTR *w)
{
    if (w->len > 0) {
        brow_add_line(w->text, w->len, w->style);
        w->len = 0;
        w->last_space = -1;
    }
    w->pending_space = 0;
}

static void bw_empty_line(void)
{
    if (brow_nlines > 0 && brow_lines[brow_nlines - 1].len != 0)
        brow_add_line("", 0, 0);
}

static void bw_para(BROW_WRTR *w)
{
    bw_flush(w);
    bw_empty_line();
}

static void bw_wrap(BROW_WRTR *w)
{
    if (w->last_space >= 0) {
        int cut = w->last_space;                /* index of the space */
        int tail = w->len - cut - 1;
        char tmp[BROW_COLS];

        if (cut > w->len) cut = w->len;
        if (tail < 0) tail = 0;
        for (int i = 0; i < tail; i++) tmp[i] = w->text[cut + 1 + i];
        brow_add_line(w->text, cut, w->style);
        for (int i = 0; i < tail; i++) w->text[i] = tmp[i];
        w->len = tail;
        w->last_space = -1;
    } else {
        brow_add_line(w->text, w->len, w->style);
        w->len = 0;
        w->last_space = -1;
    }
}

static void bw_char(BROW_WRTR *w, char c)
{
    if (w->pending_bullet) {
        w->pending_bullet = 0;
        if (w->len == 0) {
            bw_char(w, '-');
            bw_char(w, ' ');
        }
    }
    if (w->pending_space) {
        w->pending_space = 0;
        if (w->len > 0 && w->text[w->len - 1] != ' ') {
            if (w->len >= w->maxcols) bw_wrap(w);
            if (w->len < BROW_COLS - 1) {
                w->last_space = w->len;
                w->text[w->len++] = ' ';
            }
        }
    }
    if (w->len >= w->maxcols) bw_wrap(w);
    if (w->len < BROW_COLS - 1) {
        if (c == ' ') w->last_space = w->len;
        w->text[w->len++] = c;
    }
}

static void bw_text(BROW_WRTR *w, const char *s)
{
    for (int i = 0; s[i]; i++) {
        char c = s[i];

        if (c == '\r') continue;
        if (c == '\n' || c == '\t' || c == ' ') { w->pending_space = 1; continue; }
        if (c < 32) continue;
        bw_char(w, c);
    }
}

static int brow_tag_is(const char *tag, const char *name)
{
    int i = 0;

    while (tag[i] && name[i]) {
        char a = tag[i], b = name[i];

        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (a != b) return 0;
        i++;
    }
    return tag[i] == 0 && name[i] == 0;
}

static int brow_find_ci(const char *hay, UINT32 len, UINT32 from, const char *needle)
{
    int nl = 0;

    while (needle[nl]) nl++;
    for (UINT32 i = from; i + (UINT32)nl <= len; i++) {
        int ok = 1;

        for (int j = 0; j < nl; j++) {
            char a = hay[i + (UINT32)j], b = needle[j];

            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (a != b) { ok = 0; break; }
        }
        if (ok) return (int)i;
    }
    return -1;
}

/* decode &entity; at s[0]=='&' ; returns chars written to out, advances *used */
static int brow_entity(const char *s, UINT32 len, UINT32 off, char *out, UINT32 *used)
{
    char name[12];
    int n = 0;
    UINT32 i = off + 1;

    while (i < len && n < 10 && s[i] != ';' && s[i] != '&' && s[i] != '<' && s[i] != ' ')
        name[n++] = s[i++];
    if (i < len && s[i] == ';') {
        name[n] = 0;
        if (brow_tag_is(name, "amp")) { out[(*used)++] = '&'; return (int)(i + 1 - off); }
        if (brow_tag_is(name, "lt")) { out[(*used)++] = '<'; return (int)(i + 1 - off); }
        if (brow_tag_is(name, "gt")) { out[(*used)++] = '>'; return (int)(i + 1 - off); }
        if (brow_tag_is(name, "quot")) { out[(*used)++] = '"'; return (int)(i + 1 - off); }
        if (brow_tag_is(name, "apos") || brow_tag_is(name, "nbsp")) {
            out[(*used)++] = ' ';
            return (int)(i + 1 - off);
        }
        if (name[0] == '#') {
            int v = 0, j = 1, base = 10;

            if (name[1] == 'x' || name[1] == 'X') { base = 16; j = 2; }
            for (; name[j]; j++) {
                char c = name[j];

                if (base == 16 && c >= 'a' && c <= 'f') c = (char)(c - 32);
                if (c >= '0' && c <= '9') v = v * base + (c - '0');
                else if (base == 16 && c >= 'A' && c <= 'F') v = v * base + (c - 'A' + 10);
                else { v = 0; break; }
                if (v > 126) { v = 0; break; }
            }
            if (v >= 32 && v < 127) out[(*used)++] = (char)v;
            return (int)(i + 1 - off);
        }
    }
    out[(*used)++] = '&';
    return 1;
}

static void browser_parse_html(const char *s, UINT32 len)
{
    BROW_WRTR w;
    UINT32 i = 0;
    int skip_depth = 0;

    if (!brow_lines) return;
    brow_nlines = 0;
    brow_scroll = 0;
    for (int k = 0; k < (int)sizeof w; k++) ((char *)&w)[k] = 0;
    w.style = 0;
    w.maxcols = brow_cols(0);
    w.last_space = -1;

    while (i < len && brow_nlines < BROW_MAX_LINES - 4) {
        char c = s[i];

        if (c == '<') {
            /* comment */
            if (i + 3 < len && s[i + 1] == '!' && s[i + 2] == '-' && s[i + 3] == '-') {
                int e = brow_find_ci(s, len, i + 4, "-->");

                i = e < 0 ? len : (UINT32)e + 3;
                continue;
            }
            if (i + 1 < len && (s[i + 1] == '!' || s[i + 1] == '?')) {
                while (i < len && s[i] != '>') i++;
                if (i < len) i++;
                continue;
            }
            {
                int closing = (i + 1 < len && s[i + 1] == '/') ? 1 : 0;
                UINT32 t = i + (UINT32)(closing ? 2 : 1);
                char tag[16];
                int tn = 0;
                UINT32 j = t;

                while (j < len && tn < 15 &&
                       ((s[j] >= 'a' && s[j] <= 'z') || (s[j] >= 'A' && s[j] <= 'Z') ||
                        (s[j] >= '0' && s[j] <= '9'))) {
                    char ch = s[j];

                    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
                    tag[tn++] = ch;
                    j++;
                }
                tag[tn] = 0;
                /* skip to the closing '>' honouring quotes */
                {
                    int quote = 0;

                    while (j < len) {
                        if (quote) {
                            if (s[j] == quote) quote = 0;
                        } else if (s[j] == '"' || s[j] == '\'') {
                            quote = s[j];
                        } else if (s[j] == '>') {
                            j++;
                            break;
                        }
                        j++;
                    }
                }

                if (brow_tag_is(tag, "head")) {
                    if (!closing) {
                        int e = brow_find_ci(s, len, j, "</head>");

                        j = e < 0 ? len : (UINT32)e + 7;
                    }
                    i = j;
                    continue;
                }
                if (brow_tag_is(tag, "script") || brow_tag_is(tag, "style")) {
                    if (!closing) {
                        char close_tag[12];
                        int cn = 0, e;

                        close_tag[cn++] = '<';
                        close_tag[cn++] = '/';
                        for (int k = 0; tag[k] && cn < 10; k++) close_tag[cn++] = tag[k];
                        close_tag[cn++] = '>';
                        close_tag[cn] = 0;
                        e = brow_find_ci(s, len, j, close_tag);
                        j = e < 0 ? len : (UINT32)e + (UINT32)cn;
                    }
                    i = j;
                    continue;
                }
                (void)skip_depth;

                if (!closing) {
                    if (brow_tag_is(tag, "br")) {
                        bw_flush(&w);
                    } else if (brow_tag_is(tag, "p") || brow_tag_is(tag, "div") ||
                               brow_tag_is(tag, "section") || brow_tag_is(tag, "article") ||
                               brow_tag_is(tag, "header") || brow_tag_is(tag, "footer") ||
                               brow_tag_is(tag, "ul") || brow_tag_is(tag, "ol") ||
                               brow_tag_is(tag, "table") || brow_tag_is(tag, "blockquote")) {
                        bw_para(&w);
                    } else if (brow_tag_is(tag, "li")) {
                        bw_flush(&w);
                        w.pending_bullet = 1;
                        bw_set_style(&w, 0);
                    } else if (brow_tag_is(tag, "hr")) {
                        bw_para(&w);
                        {
                            char dash[BROW_COLS];
                            int dn = brow_cols(0) / 2;

                            if (dn > BROW_COLS - 1) dn = BROW_COLS - 1;
                            for (int k = 0; k < dn; k++) dash[k] = '-';
                            brow_add_line(dash, dn, 4);
                        }
                        bw_empty_line();
                    } else if (brow_tag_is(tag, "h1")) {
                        bw_para(&w); bw_set_style(&w, 1);
                    } else if (brow_tag_is(tag, "h2")) {
                        bw_para(&w); bw_set_style(&w, 2);
                    } else if (brow_tag_is(tag, "h3") || brow_tag_is(tag, "h4") ||
                               brow_tag_is(tag, "h5") || brow_tag_is(tag, "h6")) {
                        bw_para(&w); bw_set_style(&w, 3);
                    } else if (brow_tag_is(tag, "tr")) {
                        bw_flush(&w);
                    } else if (brow_tag_is(tag, "td") || brow_tag_is(tag, "th")) {
                        if (w.len > 0) bw_char(&w, ' ');
                    }
                } else {
                    if (brow_tag_is(tag, "p") || brow_tag_is(tag, "div") ||
                        brow_tag_is(tag, "section") || brow_tag_is(tag, "article") ||
                        brow_tag_is(tag, "header") || brow_tag_is(tag, "footer") ||
                        brow_tag_is(tag, "ul") || brow_tag_is(tag, "ol") ||
                        brow_tag_is(tag, "table") || brow_tag_is(tag, "blockquote")) {
                        bw_para(&w);
                    } else if (brow_tag_is(tag, "li")) {
                        bw_flush(&w);
                    } else if (brow_tag_is(tag, "tr")) {
                        bw_flush(&w);
                    } else if (brow_tag_is(tag, "h1") || brow_tag_is(tag, "h2") ||
                               brow_tag_is(tag, "h3") || brow_tag_is(tag, "h4") ||
                               brow_tag_is(tag, "h5") || brow_tag_is(tag, "h6")) {
                        bw_flush(&w);
                        bw_set_style(&w, 0);
                        bw_empty_line();
                    }
                }
                i = j;
                continue;
            }
        }
        if (c == '&') {
            char ent[2];
            UINT32 used = 0;
            int adv = brow_entity(s, len, i, ent, &used);

            if (adv < 1) adv = 1;
            for (UINT32 k = 0; k < used; k++) {
                if (ent[k] == ' ') w.pending_space = 1;
                else bw_char(&w, ent[k]);
            }
            i += (UINT32)adv;
            continue;
        }
        {
            /* plain text run up to next tag/entity */
            UINT32 j = i;

            while (j < len && s[j] != '<' && s[j] != '&') j++;
            {
                char run[BROW_COLS];
                int rn = 0;

                for (UINT32 k = i; k < j; k++) {
                    char ch = s[k];

                    if (ch == '\r') continue;
                    if (ch == '\n' || ch == '\t' || ch == ' ') {
                        if (rn > 0 && run[rn - 1] != ' ') run[rn++] = ' ';
                    } else if (ch >= 32 && rn < (int)sizeof run - 1) {
                        run[rn++] = ch;
                    }
                    if (rn >= (int)sizeof run - 1) {
                        run[rn] = 0;
                        bw_text(&w, run);
                        rn = 0;
                    }
                }
                run[rn] = 0;
                bw_text(&w, run);
            }
            i = j;
        }
    }
    bw_flush(&w);
    while (brow_nlines > 0 && brow_lines[brow_nlines - 1].len == 0) brow_nlines--;
    if (brow_nlines == 0) brow_add_line("(EMPTY PAGE)", 12, 4);
}

/* replace the page with a few status lines, wrapping as needed */
static void browser_show_message(const char *title, const char *body)
{
    BROW_WRTR w;

    if (!brow_lines) return;
    brow_nlines = 0;
    brow_scroll = 0;
    for (int k = 0; k < (int)sizeof w; k++) ((char *)&w)[k] = 0;
    w.last_space = -1;
    w.style = 0;
    w.maxcols = brow_cols(0);

    bw_set_style(&w, 1);
    bw_text(&w, title);
    bw_flush(&w);
    bw_empty_line();
    bw_set_style(&w, 0);
    if (body) bw_text(&w, body);
    bw_flush(&w);
    bw_set_style(&w, 4);
    bw_text(&w, "TYPE A URL IN THE BAR AND PRESS ENTER - HTTP:// ONLY (NO HTTPS)");
    bw_flush(&w);
    brow_has_html = 0;
}

static int browser_max_scroll(void)
{
    UINT32 vw, vh, x, y, acc = 0;
    int i;

    browser_view(&x, &y, &vw, &vh);
    for (i = brow_nlines - 1; i >= 0; i--) {
        UINT32 lh = brow_lh(brow_lines[i].style);

        if (acc + lh > vh) break;
        acc += lh;
    }
    return i + 1;
}

static void browser_scroll(int delta)
{
    int maxs, v;

    if (!brow_lines) return;
    maxs = browser_max_scroll();
    v = brow_scroll - delta * 3;                 /* wheel up = older/up */
    if (v < 0) v = 0;
    if (v > maxs) v = maxs;
    if (v != brow_scroll) {
        brow_scroll = v;
        brow_repaint = 1;
        slog("[browser] scroll -> ");
        slog_dec((UINT64)brow_scroll);
        slog("/");
        slog_dec((UINT64)maxs);
        slog("\n");
    }
}

static void browser_draw_window(void)
{
    UINT32 bx, by, bw, bh, vx, vy, vw, vh;
    UINT32 minx, maxx, closex;
    UINT32 sx = cur_x, sy = cur_y, sc = text_color, ss = text_scale;

    browser_rect(&bx, &by, &bw, &bh);
    browser_view(&vx, &vy, &vw, &vh);

    /* frame + title bar */
    fb_rect(bx - 4, by - 4, bw + 8, bh + 8, fb_rgb(18, 18, 44));
    fb_rect(bx, by, bw, bh, fb_rgb(10, 10, 20));
    fb_rect(bx, by, bw, 34, fb_rgb(28, 28, 62));
    fb_rect(bx, by + 34, bw, 2, fb_rgb(0, 190, 255));
    fb_rect(bx, by + 36, 2, bh - 36, fb_rgb(46, 46, 92));
    fb_rect(bx + bw - 2, by + 36, 2, bh - 36, fb_rgb(46, 46, 92));
    fb_rect(bx, by + bh - 2, bw, 2, fb_rgb(46, 46, 92));

    cur_x = bx + 14;
    cur_y = by + 10;
    text_scale = 2;
    text_color = fb_rgb(200, 220, 255);
    print("BROWSER");

    title_btn_rects(bx, by, bw, &minx, &maxx, &closex);
    (void)minx; (void)maxx;
    draw_title_box(closex, by + 8, fb_rgb(28, 28, 62), fb_rgb(150, 170, 220));
    for (UINT32 i = 0; i < 10; i++) {
        fb_rect(closex + 5 + i, by + 12 + i, 2, 2, fb_rgb(255, 140, 140));
        fb_rect(closex + 14 - i, by + 12 + i, 2, 2, fb_rgb(255, 140, 140));
    }

    /* address bar */
    fb_rect(bx + 12, by + 44, bw - 24, 26, fb_rgb(14, 16, 34));
    fb_rect(bx + 12, by + 44, bw - 24, 2, fb_rgb(60, 70, 120));
    fb_rect(bx + 12, by + 68, bw - 24, 2, fb_rgb(60, 70, 120));
    {
        UINT32 ax = bx + 22, ay = by + 51;
        UINT32 maxc = (bw - 44) / 12;
        int n = brow_edit_len;

        if ((UINT32)n > maxc) n = (int)maxc;
        if (n == 0 && !brow_fresh) {
            /* nothing typed yet */
        }
        if (brow_edit[0] == 0) {
            const char *hint = "TYPE URL AND PRESS ENTER";
            UINT32 sc2 = text_color;

            text_color = fb_rgb(90, 100, 140);
            cur_x = ax;
            cur_y = ay;
            text_scale = 2;
            print(hint);
            text_color = sc2;
        } else {
            for (int i = 0; i < n; i++) {
                draw_glyph(brow_edit[i], ax + (UINT32)i * 12, ay, 2, fb_rgb(230, 236, 255));
            }
            if (n < (int)maxc && ((ticks / 50) & 1))
                fb_rect(ax + (UINT32)n * 12, ay, 8, 14, fb_rgb(0, 190, 255));
        }
    }

    /* page viewport */
    fb_rect(vx, vy, vw, vh, fb_rgb(240, 242, 248));
    {
        UINT32 y = vy + 4;
        UINT32 left = vx + 6;

        for (int i = brow_scroll; i < brow_nlines; i++) {
            UINT8 style = brow_lines[i].style;
            UINT32 scale = brow_scale(style);
            UINT32 lh = brow_lh(style);
            UINT32 color = brow_color(style);

            if (y + 7 * scale > vy + vh) break;
            if (y >= vy) {
                int n = brow_lines[i].len;

                for (int k = 0; k < n; k++) {
                    UINT32 gx = left + (UINT32)k * 6 * scale;

                    if (gx + 5 * scale > vx + vw - 10) break;
                    draw_glyph(brow_lines[i].text[k], gx, y, scale, color);
                }
            }
            y += lh;
        }
    }

    /* scrollbar */
    {
        int maxs = browser_max_scroll();

        if (maxs > 0) {
            UINT32 track_x = vx + vw - 8;
            UINT32 track_h = vh - 8;
            UINT32 thumb_h = track_h / 4;
            UINT32 thumb_y;

            if (thumb_h < 20) thumb_h = 20;
            thumb_y = vy + 4 + (UINT32)((UINT64)brow_scroll * (track_h - thumb_h) / (UINT64)maxs);
            fb_rect(track_x, vy + 4, 6, track_h, fb_rgb(214, 220, 232));
            fb_rect(track_x, thumb_y, 6, thumb_h, fb_rgb(110, 130, 170));
        }
    }

    cur_x = sx; cur_y = sy; text_color = sc; text_scale = ss;
}

static void browser_open(void)
{
    if (brow_inited) return;
    brow_inited = 1;
    brow_html_cap = 64 * 1024 - 2;
    brow_html = (UINT8 *)kmalloc_pages((brow_html_cap + 2 + 4095) / 4096);
    brow_lines = (BROW_LINE *)kmalloc_pages((sizeof(BROW_LINE) * BROW_MAX_LINES + 4095) / 4096);
    if (!brow_html || !brow_lines) {
        brow_html = 0;
        brow_lines = 0;
        slog("[browser] no memory\n");
        return;
    }
    brow_edit[0] = 0;
    brow_edit_len = 0;
    brow_fresh = 1;
    brow_has_html = 0;
    browser_show_message("PLASMA BROWSER",
        "A MINIMAL TEXT WEB BROWSER OVER E1000 + ARP/IPV4/DNS/TCP/HTTP. "
        "NO CSS, JS, IMAGES OR HTTPS YET. TRY HTTP://INFO.CERN.CH/ OR "
        "HTTP://10.0.2.2:8000/");
    slog("[browser] ready, buffer ");
    slog_dec(brow_html_cap);
    slog(" bytes, ");
    slog_dec(BROW_MAX_LINES);
    slog(" lines\n");
}

static void browser_navigate(const char *url)
{
    char norm[BROW_URL_MAX];
    char final[BROW_URL_MAX];
    int n = 0, rc, status = 0;
    UINT32 got = 0;

    if (!brow_inited) browser_open();
    if (!brow_html || !brow_lines) return;

    /* default scheme: bare host/path means http:// */
    {
        int has_scheme = 0;
        char c0 = url[0], c1 = url[1], c2 = url[2], c3 = url[3];

        if (c0 >= 'A' && c0 <= 'Z') c0 = (char)(c0 + 32);
        if (c1 >= 'A' && c1 <= 'Z') c1 = (char)(c1 + 32);
        if (c2 >= 'A' && c2 <= 'Z') c2 = (char)(c2 + 32);
        if (c3 >= 'A' && c3 <= 'Z') c3 = (char)(c3 + 32);
        if (c0 == 'h' && c1 == 't' && c2 == 't' && c3 == 'p' &&
            (url[4] == ':' || (url[4] == 's' && url[5] == ':') ||
             (url[4] == 'S' && url[5] == ':')))
            has_scheme = 1;
        if (has_scheme) {
            for (int i = 0; url[i] && n < (int)sizeof norm - 1; i++) norm[n++] = url[i];
            norm[n] = 0;
        } else {
            const char *pre = "http://";
            int p = 0;

            while (*pre && p < (int)sizeof norm - 1) norm[p++] = *pre++;
            for (int i = 0; url[i] && p < (int)sizeof norm - 1; i++) norm[p++] = url[i];
            norm[p] = 0;
        }
    }

    slog("[browser] GET ");
    slog(norm);
    slog("\n");

    {
        char body[220];

        n = 0;
        {
            const char *pre = "FETCHING ";

            while (*pre && n < (int)sizeof body - 1) body[n++] = *pre++;
        }
        for (int i = 0; norm[i] && n < (int)sizeof body - 1; i++) body[n++] = norm[i];
        body[n] = 0;
        browser_show_message("LOADING...", body);
        brow_repaint = 1;
        if (active_app == 1) window_repaint();
    }

    rc = net_http_fetch(norm, brow_html, brow_html_cap, &got, &status, final, (int)sizeof final);
    if (rc == 0) {
        brow_html_len = got;
        brow_has_html = 1;
        {
            int i = 0;

            while (final[i] && i < BROW_URL_MAX - 1) { brow_url[i] = final[i]; i++; }
            brow_url[i] = 0;
            brow_edit_len = i;
            for (int k = 0; k <= i; k++) brow_edit[k] = brow_url[k];
            brow_fresh = 1;
        }
        browser_parse_html((const char *)brow_html, brow_html_len);
        slog("[browser] GET ");
        slog(brow_url);
        slog(" -> ");
        slog_dec((UINT64)status);
        slog(", ");
        slog_dec(brow_html_len);
        slog(" bytes, ");
        slog_dec((UINT64)brow_nlines);
        slog(" lines\n");
    } else {
        const char *why;

        switch (rc) {
        case -1:  why = "MALFORMED URL (TRY HTTP://HOST/PATH)"; break;
        case -2:  why = "HTTPS IS NOT SUPPORTED - THIS BROWSER HAS NO TLS"; break;
        case -10: why = "NO NETWORK ADAPTER (NEED AN E1000 NIC)"; break;
        case -11: why = "DNS LOOKUP FAILED - CANNOT RESOLVE THAT HOST"; break;
        case -12: why = "ARP FAILED - GATEWAY DID NOT ANSWER"; break;
        case -13: why = "TCP CONNECTION FAILED (SYN TIMEOUT)"; break;
        case -14: why = "SERVER CLOSED WITHOUT SENDING DATA"; break;
        case -15: why = "RESPONSE HAD NO HTTP HEADER"; break;
        default:  why = "NETWORK ERROR"; break;
        }
        browser_show_message("ERROR", why);
        {
            int k = 0;

            while (norm[k] && k < BROW_URL_MAX - 1) { brow_edit[k] = norm[k]; k++; }
            brow_edit[k] = 0;
            brow_edit_len = k;
            brow_fresh = 1;
        }
        slog("[browser] GET ");
        slog(norm);
        slog(" -> error ");
        slog_dec((UINT64)(-rc));
        slog("\n");
    }
    brow_repaint = 1;
    if (active_app == 1) window_repaint();
}

static void browser_reflow(void)
{
    if (!brow_inited || !brow_lines) return;
    if (brow_has_html && brow_html) {
        int keep = brow_nlines > 0 ? brow_scroll : 0;

        browser_parse_html((const char *)brow_html, brow_html_len);
        brow_scroll = keep;
        {
            int maxs = browser_max_scroll();

            if (brow_scroll > maxs) brow_scroll = maxs;
        }
    }
    brow_repaint = 1;
}

static void browser_kbd(UINT8 sc, char c)
{
    if (!brow_inited) browser_open();
    if (sc == 0x0E) {                            /* backspace */
        if (brow_fresh) {
            brow_edit_len = 0;
            brow_edit[0] = 0;
            brow_fresh = 0;
        } else if (brow_edit_len > 0) {
            brow_edit_len--;
            brow_edit[brow_edit_len] = 0;
        }
        brow_repaint = 1;
        return;
    }
    if (c == '\n') {
        brow_edit[brow_edit_len] = 0;
        if (brow_edit_len > 0) {
            for (int i = 0; i <= brow_edit_len; i++) brow_pending[i] = brow_edit[i];
            slog("[browser] enter ");
            slog(brow_pending);
            slog("\n");
            brow_go = 1;                         /* main loop does the blocking fetch */
        }
        return;
    }
    if (!c || (UINT8)c < 32) return;
    if (brow_fresh) {
        brow_edit_len = 0;
        brow_edit[0] = 0;
        brow_fresh = 0;
    }
    if (brow_edit_len < BROW_URL_MAX - 1) {
        brow_edit[brow_edit_len++] = c;
        brow_edit[brow_edit_len] = 0;
        brow_repaint = 1;
    }
}

static void browser_repaint_if_needed(void)
{
    if (brow_go) {
        char url[BROW_URL_MAX];

        brow_go = 0;
        for (int i = 0; i < BROW_URL_MAX; i++) url[i] = brow_pending[i];
        browser_navigate(url);
        brow_repaint = 1;
    }
    if (brow_repaint && active_app == 1) {
        brow_repaint = 0;
        window_repaint();
    } else if (brow_repaint && active_app != 1) {
        brow_repaint = 0;
    }
}
