/* ---- PlasmaOS browser: CSS parser, selector matching, computed style ---- */

typedef struct BCompound {
    char tag[24];
    char id[40];
    char classes[4][40];
    int nclasses;
    char attr_name[32];
    char attr_val[64];
    UINT8 attr_op;               /* 0 none, 1 '=' present */
} BCompound;

typedef struct BRule {
    BCompound comp[6];           /* left -> right */
    UINT8 comb[6];               /* relation before comp[k]: 0 descendant, 1 child */
    int ncomp;
    UINT16 spec;
    BDecl *decls;
    struct BRule *next;
    UINT32 order;
} BRule;

static BRule *css_rules;
static UINT32 css_rule_order;

enum {
    P_COLOR, P_BG, P_DISPLAY, P_SCALE, P_BOLD, P_ITALIC, P_UNDERLINE,
    P_ALIGN, P_MARGIN_TOP, P_MARGIN_BOTTOM, P_PAD_LEFT, P_PAD_RIGHT, P_PRE,
    P_POS, P_POS_X, P_POS_Y, P_WIDTH, P_HEIGHT,
    P_MARGIN_LEFT, P_MARGIN_RIGHT, P_PAD_TOP, P_PAD_BOTTOM,
    P_FLEX, P_FLEX_DIR, P_JUSTIFY, P_ALIGN_ITEMS, P_GAP, P_BORDER,
    P_COUNT
};

static void css_lower(char *dst, const char *src, int cap)
{
    int i = 0;

    while (src && src[i] && i < cap - 1) {
        char c = src[i];

        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        dst[i++] = c;
    }
    dst[i] = 0;
}

static int css_parse_color(const char *s, UINT32 *out)
{
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return 0;
    if (*s == '#') {
        s++;
        int n = 0;
        UINT32 v = 0;

        while (s[n] && s[n] != ' ' && s[n] != ';' && s[n] != ')') {
            char c = s[n];
            int d;

            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return 0;
            v = v * 16 + (UINT32)d;
            n++;
        }
        if (n == 3) {
            UINT32 r = (v >> 8) & 0xF, g = (v >> 4) & 0xF, b = v & 0xF;

            *out = fb_rgb((UINT8)(r * 17), (UINT8)(g * 17), (UINT8)(b * 17));
            return 1;
        }
        if (n == 6) {
            *out = fb_rgb((UINT8)((v >> 16) & 0xFF), (UINT8)((v >> 8) & 0xFF), (UINT8)(v & 0xFF));
            return 1;
        }
        return 0;
    }
    if (b_strieq_n(s, "rgb(", 4)) {
        int vals[3] = {0, 0, 0};
        int vi = 0;

        s += 4;
        while (*s && *s != ')' && vi < 3) {
            while (*s == ' ' || *s == ',') s++;
            int v = 0, got = 0;

            while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; got = 1; }
            if (got) { if (v > 255) v = 255; vals[vi++] = v; }
            if (*s == '%') s++;
            if (*s == ',') s++;
            else if (*s != ')' && *s != ' ') break;
        }
        if (vi >= 3) {
            *out = fb_rgb((UINT8)vals[0], (UINT8)vals[1], (UINT8)vals[2]);
            return 1;
        }
        return 0;
    }
    char nm[24];

    int i = 0;

    while (s[i] && s[i] != ' ' && s[i] != ';' && s[i] != '!' && i < 23) {
        char c = s[i];

        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        nm[i] = c;
        i++;
    }
    nm[i] = 0;
    if (b_streq(nm, "transparent") || b_streq(nm, "none") || b_streq(nm, "inherit") ||
        b_streq(nm, "initial") || b_streq(nm, "unset"))
        return 0;
    UINT32 rgb;
    int ok = 1;

    if (b_streq(nm, "black")) rgb = 0x000000;
    else if (b_streq(nm, "white")) rgb = 0xFFFFFF;
    else if (b_streq(nm, "red")) rgb = 0xFF0000;
    else if (b_streq(nm, "green")) rgb = 0x008000;
    else if (b_streq(nm, "blue")) rgb = 0x0000FF;
    else if (b_streq(nm, "yellow")) rgb = 0xFFFF00;
    else if (b_streq(nm, "cyan") || b_streq(nm, "aqua")) rgb = 0x00FFFF;
    else if (b_streq(nm, "magenta") || b_streq(nm, "fuchsia")) rgb = 0xFF00FF;
    else if (b_streq(nm, "gray") || b_streq(nm, "grey")) rgb = 0x808080;
    else if (b_streq(nm, "silver")) rgb = 0xC0C0C0;
    else if (b_streq(nm, "maroon")) rgb = 0x800000;
    else if (b_streq(nm, "olive")) rgb = 0x808000;
    else if (b_streq(nm, "lime")) rgb = 0x00FF00;
    else if (b_streq(nm, "navy")) rgb = 0x000080;
    else if (b_streq(nm, "purple")) rgb = 0x800080;
    else if (b_streq(nm, "teal")) rgb = 0x008080;
    else if (b_streq(nm, "orange")) rgb = 0xFFA500;
    else if (b_streq(nm, "pink")) rgb = 0xFFC0CB;
    else if (b_streq(nm, "brown")) rgb = 0xA52A2A;
    else if (b_streq(nm, "gold")) rgb = 0xFFD700;
    else if (b_streq(nm, "indigo")) rgb = 0x4B0082;
    else if (b_streq(nm, "violet")) rgb = 0xEE82EE;
    else if (b_streq(nm, "lightgray") || b_streq(nm, "lightgrey")) rgb = 0xD3D3D3;
    else if (b_streq(nm, "darkgray") || b_streq(nm, "darkgrey")) rgb = 0xA9A9A9;
    else if (b_streq(nm, "lightblue")) rgb = 0xADD8E6;
    else if (b_streq(nm, "lightgreen")) rgb = 0x90EE90;
    else if (b_streq(nm, "darkblue")) rgb = 0x00008B;
    else if (b_streq(nm, "darkgreen")) rgb = 0x006400;
    else if (b_streq(nm, "crimson")) rgb = 0xDC143C;
    else if (b_streq(nm, "coral")) rgb = 0xFF7F50;
    else if (b_streq(nm, "tomato")) rgb = 0xFF6347;
    else if (b_streq(nm, "orange")) rgb = 0xFFA500;
    else if (b_streq(nm, "beige")) rgb = 0xF5F5DC;
    else if (b_streq(nm, "ivory")) rgb = 0xFFFFF0;
    else if (b_streq(nm, "whitesmoke")) rgb = 0xF5F5F5;
    else if (b_streq(nm, "gainsboro")) rgb = 0xDCDCDC;
    else if (b_streq(nm, "slategray") || b_streq(nm, "slategrey")) rgb = 0x708090;
    else if (b_streq(nm, "steelblue")) rgb = 0x4682B4;
    else if (b_streq(nm, "royalblue")) rgb = 0x4169E1;
    else if (b_streq(nm, "skyblue")) rgb = 0x87CEEB;
    else if (b_streq(nm, "aliceblue")) rgb = 0xF0F8FF;
    else if (b_streq(nm, "rebeccapurple")) rgb = 0x663399;
    else if (b_streq(nm, "darkred")) rgb = 0x8B0000;
    else if (b_streq(nm, "darkorange")) rgb = 0xFF8C00;
    else { ok = 0; rgb = 0; }
    if (!ok) return 0;
    *out = fb_rgb((UINT8)(rgb >> 16), (UINT8)((rgb >> 8) & 0xFF), (UINT8)(rgb & 0xFF));
    return 1;
    return 0;
}

static int css_parse_len(const char *s, int current_scale)
{
    while (*s == ' ' || *s == '\t') s++;
    int neg = 0;

    if (*s == '-') { neg = 1; s++; }
    int v = 0, got = 0;

    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; got = 1; }
    if (*s == '.') {
        s++;
        int frac = 0, div = 1;

        while (*s >= '0' && *s <= '9' && frac < 2) { frac = frac * 10 + (*s - '0'); div *= 10; s++; got = 1; }
        v = v + frac / (div > 0 ? div : 1);
    }
    if (!got) return 0;
    int unit = 0; /* 0 px, 1 em/rem, 2 % */

    if (b_strieq_n(s, "em", 2)) { unit = 1; s += 2; }
    else if (b_strieq_n(s, "rem", 3)) { unit = 1; s += 3; }
    else if (b_strieq_n(s, "px", 2)) { unit = 0; s += 2; }
    else if (b_strieq_n(s, "pt", 2)) { unit = 0; s += 2; v = v * 4 / 3; }
    else if (*s == '%') { unit = 2; s++; }
    if (unit == 1) v = v * 16;
    else if (unit == 2) v = v * 14 / 100;
    if (neg) v = -v;
    (void)current_scale;
    return v;
}

static int css_scale_from_len(const char *s, int parent_scale)
{
    while (*s == ' ' || *s == '\t') s++;
    int v = 0, got = 0;
    int em = 0, pct = 0;

    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; got = 1; }
    if (b_strieq_n(s, "em", 2) || b_strieq_n(s, "rem", 3)) em = 1;
    else if (*s == '%') pct = 1;
    if (!got) {
        char nm[16];
        int i = 0;

        while (*s && *s != ' ' && *s != ';' && i < 15) {
            char c = *s++;

            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            nm[i++] = c;
        }
        nm[i] = 0;
        if (b_streq(nm, "small")) return 1;
        if (b_streq(nm, "medium")) return 2;
        if (b_streq(nm, "large")) return 3;
        if (b_streq(nm, "larger")) return parent_scale < 4 ? parent_scale + 1 : 4;
        if (b_streq(nm, "smaller")) return parent_scale > 1 ? parent_scale - 1 : 1;
        if (b_streq(nm, "x-large") || b_streq(nm, "xx-large")) return 4;
        return parent_scale;
    }
    if (em) {
        int sc = v * 2;

        if (sc < 1) sc = 1;
        if (sc > 4) sc = 4;
        return sc;
    }
    if (pct) {
        int sc = (parent_scale * v + 50) / 100;

        if (sc < 1) sc = 1;
        if (sc > 4) sc = 4;
        return sc;
    }
    if (v <= 9) return 1;
    if (v <= 18) return 2;
    if (v <= 28) return 3;
    return 4;
}

static int css_has_word(const char *s, const char *w)
{
    char low[96];
    int n = 0;

    while (s && *s && n < 95) {
        char c = *s++;

        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        low[n++] = c;
    }
    low[n] = 0;
    UINT32 wl = b_strlen(w);

    for (int i = 0; i + (int)wl <= n; i++) {
        if (b_strncmp(low + i, w, wl) == 0) return 1;
    }
    return 0;
}

static int css_box4(const char *v, int out[4])
{
    int n = 0;
    while (*v && n < 4) {
        while (*v == ' ' || *v == '\t') v++;
        if (!*v) break;
        const char *st = v;
        while (*v && *v != ' ' && *v != '\t' && *v != ';' && *v != '!') v++;
        int len = (int)(v - st);
        if (len <= 0) break;
        const char *q = st;
        int isauto = 0;
        while (q < v && (*q == ' ' || *q == '\t')) q++;
        if (v - q == 4 && b_strieq_n(q, "auto", 4)) isauto = 1;
        out[n++] = isauto ? -1 : css_parse_len(st, 0);
    }
    return n;
}

static void css_apply_decl(BStyle *st, const char *prop, const char *val, UINT32 pri, UINT32 *prio)
{
    char p[24];

    css_lower(p, prop, 24);
    while (*val == ' ' || *val == '\t') val++;
    if (b_streq(p, "color")) {
        UINT32 c;

        if (css_parse_color(val, &c) && pri >= prio[P_COLOR]) {
            st->color = c; st->has_color = 1; prio[P_COLOR] = pri;
        }
    } else if (b_streq(p, "background-color") || b_streq(p, "background")) {
        UINT32 c;
        const char *v = val;

        if (b_streq(p, "background")) {
            /* skip url(...)/gradient/position tokens: look for a color token */
            char tok[40];
            int ti = 0;
            int found = 0;

            while (*v && !found) {
                while (*v == ' ' || *v == '\t') v++;
                if (!*v) break;
                ti = 0;
                while (*v && *v != ' ' && *v != '\t' && ti < 39) tok[ti++] = *v++;
                tok[ti] = 0;
                if (tok[0] == '#' || b_strieq_n(tok, "rgb(", 4)) {
                    if (css_parse_color(tok, &c)) found = 1;
                } else {
                    char nm[24];
                    int k = 0;

                    while (tok[k] && k < 23) { nm[k] = tok[k]; k++; }
                    nm[k] = 0;
                    /* direct named color check via css_parse_color */
                    if (css_parse_color(nm, &c)) found = 1;
                }
            }
            if (found && pri >= prio[P_BG]) {
                st->bg = c; st->has_bg = 1; prio[P_BG] = pri;
            }
        } else if (b_strieq_n(v, "transparent", 11) || b_strieq_n(v, "none", 4)) {
            if (pri >= prio[P_BG]) { st->has_bg = 0; prio[P_BG] = pri; }
        } else if (css_parse_color(v, &c) && pri >= prio[P_BG]) {
            st->bg = c; st->has_bg = 1; prio[P_BG] = pri;
        }
    } else if (b_streq(p, "display")) {
        if (pri >= prio[P_DISPLAY]) {
            prio[P_DISPLAY] = pri;
            if (b_strieq_n(val, "none", 4)) st->display = 2;
            else if ((b_strieq_n(val, "inline-flex", 11) || b_strieq_n(val, "flex", 4)) &&
                     (b_strieq_n(val, "flex", 4) || b_strieq_n(val, "inline-flex", 11))) {
                st->display = 1; st->flex = 1;
            } else if (b_strieq_n(val, "inline-block", 12)) {
                st->display = 0; st->inline_block = 1;
            } else if (b_strieq_n(val, "inline", 6) || b_strieq_n(val, "inline-table", 12))
                st->display = 0;
            else if (b_strieq_n(val, "contents", 8)) st->display = st->display;
            else st->display = 1;
        }
    } else if (b_streq(p, "font-size")) {
        if (pri >= prio[P_SCALE]) {
            int sc = css_scale_from_len(val, st->scale);

            st->scale = (UINT8)(sc < 1 ? 1 : sc > 4 ? 4 : sc);
            prio[P_SCALE] = pri;
        }
    } else if (b_streq(p, "font-weight")) {
        if (pri >= prio[P_BOLD]) {
            int b = 0;

            if (css_has_word(val, "bold")) b = 1;
            else if (css_has_word(val, "normal") || css_has_word(val, "lighter")) b = 0;
            else {
                int v = 0, d = 0;

                for (const char *q = val; *q >= '0' && *q <= '9'; q++) { v = v * 10 + (*q - '0'); d++; }
                b = (d && v >= 600);
            }
            st->bold = (UINT8)b;
            prio[P_BOLD] = pri;
        }
    } else if (b_streq(p, "font-style")) {
        if (pri >= prio[P_ITALIC]) {
            st->italic = (UINT8)(css_has_word(val, "italic") || css_has_word(val, "oblique"));
            prio[P_ITALIC] = pri;
        }
    } else if (b_streq(p, "text-decoration") || b_streq(p, "text-decoration-line")) {
        if (pri >= prio[P_UNDERLINE]) {
            if (css_has_word(val, "underline")) st->underline = 1;
            else if (css_has_word(val, "none")) st->underline = 0;
            prio[P_UNDERLINE] = pri;
        }
    } else if (b_streq(p, "text-align")) {
        if (pri >= prio[P_ALIGN]) {
            if (css_has_word(val, "center")) st->align = 1;
            else if (css_has_word(val, "right") || css_has_word(val, "end")) st->align = 2;
            else st->align = 0;
            prio[P_ALIGN] = pri;
        }
    } else if (b_streq(p, "margin-top") || b_streq(p, "margin-bottom") || b_streq(p, "margin") ||
               b_streq(p, "margin-left") || b_streq(p, "margin-right")) {
        if (b_streq(p, "margin")) {
            if (css_has_word(val, "auto")) st->mx_auto = 1;
            int b[4]; int n = css_box4(val, b);
            if (n > 0) {
                int top = b[0], right = n > 1 ? b[1] : b[0], bottom = n > 2 ? b[2] : b[0], left = n > 3 ? b[3] : right;
                if (right < 0 || left < 0) { st->mx_auto = 1; if (right < 0) right = 0; if (left < 0) left = 0; }
                if (left < 0) left = 0; if (right < 0) right = 0;
                if (top < 0) top = 0; if (bottom < 0) bottom = 0;
                if (top > 400) top = 400; if (bottom > 400) bottom = 400;
                if (left > 400) left = 400; if (right > 400) right = 400;
                if (pri >= prio[P_MARGIN_TOP]) { st->margin_top = (UINT16)top; prio[P_MARGIN_TOP] = pri; }
                if (pri >= prio[P_MARGIN_BOTTOM]) { st->margin_bottom = (UINT16)bottom; prio[P_MARGIN_BOTTOM] = pri; }
                if (pri >= prio[P_MARGIN_LEFT]) { st->margin_left = (UINT16)left; prio[P_MARGIN_LEFT] = pri; }
                if (pri >= prio[P_MARGIN_RIGHT]) { st->margin_right = (UINT16)right; prio[P_MARGIN_RIGHT] = pri; }
            }
        } else {
            int is_auto = css_has_word(val, "auto");
            int v = css_parse_len(val, 0);
            if (is_auto) { st->mx_auto = 1; v = 0; }
            if (v < 0) v = 0;
            if (v > 400) v = 400;
            if (b_streq(p, "margin-top") && pri >= prio[P_MARGIN_TOP]) { st->margin_top = (UINT16)v; prio[P_MARGIN_TOP] = pri; }
            if (b_streq(p, "margin-bottom") && pri >= prio[P_MARGIN_BOTTOM]) { st->margin_bottom = (UINT16)v; prio[P_MARGIN_BOTTOM] = pri; }
            if (b_streq(p, "margin-left") && pri >= prio[P_MARGIN_LEFT]) { st->margin_left = (UINT16)v; prio[P_MARGIN_LEFT] = pri; }
            if (b_streq(p, "margin-right") && pri >= prio[P_MARGIN_RIGHT]) { st->margin_right = (UINT16)v; prio[P_MARGIN_RIGHT] = pri; }
        }
    } else if (b_streq(p, "justify-content") || b_streq(p, "align-items") || b_streq(p, "place-items")) {
        if (pri >= prio[P_JUSTIFY]) {
            if (b_streq(p, "justify-content")) {
                if (css_has_word(val, "center")) st->justify = 1;
                else if (css_has_word(val, "end") || css_has_word(val, "right")) st->justify = 2;
                else if (css_has_word(val, "between")) st->justify = 3;
                else if (css_has_word(val, "around")) st->justify = 4;
                else st->justify = 0;
                if (!st->flex && css_has_word(val, "center")) st->align = 1;
                prio[P_JUSTIFY] = pri;
            } else {
                if (css_has_word(val, "center")) st->align_items = 1;
                else if (css_has_word(val, "end") || css_has_word(val, "flex-end")) st->align_items = 2;
                else st->align_items = 0;
                if (!st->flex && css_has_word(val, "center")) st->align = 1;
                prio[P_ALIGN_ITEMS] = pri;
            }
        }
    } else if (b_streq(p, "flex-direction")) {
        if (pri >= prio[P_FLEX_DIR]) {
            st->flex_col = (UINT8)(css_has_word(val, "column"));
            prio[P_FLEX_DIR] = pri;
        }
    } else if (b_streq(p, "gap") || b_streq(p, "column-gap") || b_streq(p, "row-gap")) {
        if (pri >= prio[P_GAP]) {
            int v = css_parse_len(val, 0);
            if (v < 0) v = 0; if (v > 200) v = 200;
            st->gap = (UINT16)v;
            prio[P_GAP] = pri;
        }
    } else if (b_streq(p, "border") || b_streq(p, "border-color") || b_streq(p, "border-width")) {
        if (pri >= prio[P_BORDER]) {
            if (css_has_word(val, "none") || (val[0] == '0' && (val[1] == 0 || val[1] == ' ' || val[1] == ';'))) {
                st->has_border = 0;
            } else {
                UINT32 c;
                st->has_border = 1;
                st->border_w = 1;
                if (b_streq(p, "border-width")) {
                    int v = css_parse_len(val, 0);
                    if (v > 0 && v < 16) st->border_w = (UINT16)v;
                }
                if (css_parse_color(val, &c)) st->border_color = c;
                else if (st->border_color == 0) st->border_color = fb_rgb(120, 130, 150);
            }
            prio[P_BORDER] = pri;
        }
    } else if (b_streq(p, "padding-left") || b_streq(p, "padding-right") || b_streq(p, "padding") ||
               b_streq(p, "padding-top") || b_streq(p, "padding-bottom")) {
        if (b_streq(p, "padding")) {
            int b[4]; int n = css_box4(val, b);
            if (n > 0) {
                int top = b[0], right = n > 1 ? b[1] : b[0], bottom = n > 2 ? b[2] : b[0], left = n > 3 ? b[3] : right;
                if (top < 0) top = 0; if (bottom < 0) bottom = 0; if (left < 0) left = 0; if (right < 0) right = 0;
                if (top > 400) top = 400; if (bottom > 400) bottom = 400; if (left > 400) left = 400; if (right > 400) right = 400;
                if (pri >= prio[P_PAD_LEFT]) { st->pad_left = (UINT16)left; prio[P_PAD_LEFT] = pri; }
                if (pri >= prio[P_PAD_RIGHT]) { st->pad_right = (UINT16)right; prio[P_PAD_RIGHT] = pri; }
                if (pri >= prio[P_PAD_TOP]) { st->pad_top = (UINT16)top; prio[P_PAD_TOP] = pri; }
                if (pri >= prio[P_PAD_BOTTOM]) { st->pad_bottom = (UINT16)bottom; prio[P_PAD_BOTTOM] = pri; }
            }
        } else {
            int v = css_parse_len(val, 0);
            if (v < 0) v = 0; if (v > 400) v = 400;
            if (b_streq(p, "padding-left") && pri >= prio[P_PAD_LEFT]) { st->pad_left = (UINT16)v; prio[P_PAD_LEFT] = pri; }
            if (b_streq(p, "padding-right") && pri >= prio[P_PAD_RIGHT]) { st->pad_right = (UINT16)v; prio[P_PAD_RIGHT] = pri; }
            if (b_streq(p, "padding-top") && pri >= prio[P_PAD_TOP]) { st->pad_top = (UINT16)v; prio[P_PAD_TOP] = pri; }
            if (b_streq(p, "padding-bottom") && pri >= prio[P_PAD_BOTTOM]) { st->pad_bottom = (UINT16)v; prio[P_PAD_BOTTOM] = pri; }
        }
    } else if (b_streq(p, "transform")) {
        if (css_has_word(val, "translate")) {
            /* common centring: left:50%; transform:translateX(-50%) */
            const char *q = val;
            while (*q && !(q[0] == 'x' && q[1] == '(')) q++;
            if (*q) {
                q += 2;
                if (*q == '-') st->x_center = 1;
                else st->x_center = 1;   /* translateX(-50%) or 0-ish: centre */
            }
        }
    } else if (b_streq(p, "position")) {
        if (pri >= prio[P_POS]) {
            if (b_strieq_n(val, "absolute", 8)) st->pos = 2;
            else if (b_strieq_n(val, "fixed", 5)) st->pos = 3;
            else if (b_strieq_n(val, "relative", 8)) st->pos = 1;
            else st->pos = 0;
            prio[P_POS] = pri;
        }
    } else if (b_streq(p, "left") || b_streq(p, "right") || b_streq(p, "top") || b_streq(p, "bottom")) {
        int pct = 0, v = 0, neg = 0;
        const char *q = val;
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '-') { neg = 1; q++; }
        else if (*q == '+') q++;
        while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; }
        if (*q == '%') { pct = 1; }
        else { v = css_parse_len(neg ? val + 1 : val, st->scale); if (v < 0) v = -v; }
        if (v < 0) v = 0;
        if (v > 2000) v = 2000;
        int sv = neg ? -v : v;
        if (b_streq(p, "left") || b_streq(p, "right")) {
            if (pri >= prio[P_POS_X]) {
                st->has_x = 1; st->x_right = (UINT8)b_streq(p, "right");
                st->x_pct = (UINT8)pct; st->pos_x = (UINT16)(neg ? 0 : v);
                st->rel_x = (INT16)(b_streq(p, "right") ? -sv : sv);
                prio[P_POS_X] = pri;
            }
        } else {
            if (pri >= prio[P_POS_Y]) {
                st->has_y = 1; st->y_bottom = (UINT8)b_streq(p, "bottom");
                st->y_pct = (UINT8)pct; st->pos_y = (UINT16)(neg ? 0 : v);
                st->rel_y = (INT16)(b_streq(p, "bottom") ? -sv : sv);
                prio[P_POS_Y] = pri;
            }
        }
    } else if (b_streq(p, "text-transform")) {
        if (pri >= prio[P_ALIGN]) {
            if (css_has_word(val, "uppercase")) st->text_transform = 1;
            else if (css_has_word(val, "lowercase")) st->text_transform = 2;
            else if (css_has_word(val, "capitalize")) st->text_transform = 3;
            else st->text_transform = 0;
            prio[P_ALIGN] = pri;
        }
    } else if (b_streq(p, "width") || b_streq(p, "height") || b_streq(p, "max-width")) {
        int pct = 0, v = 0;
        const char *q = val;
        while (*q == ' ' || *q == '\t') q++;
        while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; }
        if (*q == '%') pct = 1;
        else v = css_parse_len(val, st->scale);
        if (v < 0) v = 0;
        if (v > 2000) v = 2000;
        if (b_streq(p, "width") || b_streq(p, "max-width")) {
            if (pri >= prio[P_WIDTH] && v > 0) {
                st->has_w = 1; st->w_pct = (UINT8)pct; st->box_w = (UINT16)v; prio[P_WIDTH] = pri;
            }
        } else {
            if (pri >= prio[P_HEIGHT] && v > 0) {
                st->has_h = 1; st->h_pct = (UINT8)pct; st->box_h = (UINT16)v; prio[P_HEIGHT] = pri;
            }
        }
    } else if (b_streq(p, "white-space")) {
        if (pri >= prio[P_PRE]) {
            st->pre = (UINT8)(css_has_word(val, "pre") || css_has_word(val, "break-spaces"));
            prio[P_PRE] = pri;
        }
    } else if (b_streq(p, "visibility")) {
        if (pri >= prio[P_DISPLAY] && css_has_word(val, "hidden")) {
            st->display = 2;
            prio[P_DISPLAY] = pri;
        }
    } else if (b_streq(p, "opacity")) {
        if (pri >= prio[P_DISPLAY] && val[0] == '0' && (val[1] == 0 || val[1] == '.' || val[1] == ';' || val[1] == 0)) {
            st->display = 2;
            prio[P_DISPLAY] = pri;
        }
    }
}

static void css_parse_decl_block(const char *s, UINT32 len, BDecl **out)
{
    UINT32 i = 0;
    BDecl *head = 0, **tail = &head;

    while (i < len) {
        while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == ';')) i++;
        if (i >= len) break;
        UINT32 ps = i;

        while (i < len && s[i] != ':' && s[i] != '}') i++;
        if (i >= len || s[i] != ':') {
            while (i < len && s[i] != ';' && s[i] != '}') i++;
            continue;
        }
        UINT32 pe = i++;
        UINT32 vs = i;
        int par = 0, quote = 0;

        while (i < len) {
            char c = s[i];

            if (quote) { if (c == quote) quote = 0; }
            else if (c == '"' || c == '\'') quote = c;
            else if (c == '(') par++;
            else if (c == ')') { if (par > 0) par--; }
            else if (c == ';' && par == 0) break;
            i++;
        }
        UINT32 ve = i;
        if (i < len && s[i] == ';') i++;
        while (ps < pe && (s[ps] == ' ' || s[ps] == '\t' || s[ps] == '\n' || s[ps] == '\r')) ps++;
        while (pe > ps && (s[pe - 1] == ' ' || s[pe - 1] == '\t' || s[pe - 1] == '\n' || s[pe - 1] == '\r')) pe--;
        while (vs < ve && (s[vs] == ' ' || s[vs] == '\t' || s[vs] == '\n' || s[vs] == '\r')) vs++;
        while (ve > vs && (s[ve - 1] == ' ' || s[ve - 1] == '\t' || s[ve - 1] == '\n' || s[ve - 1] == '\r')) ve--;
        if (pe <= ps || ve <= vs) continue;
        char prop[32];

        if ((UINT32)(pe - ps) >= sizeof prop) continue;
        for (UINT32 k = 0; k < pe - ps; k++) {
            char pc = s[ps + k];

            if (pc >= 'A' && pc <= 'Z') pc = (char)(pc + 32);
            prop[k] = pc;
        }
        prop[pe - ps] = 0;
        /* skip !important text in value end */
        UINT32 vl = ve - vs;

        for (UINT32 k = 0; k + 9 < vl; k++) {
            if (s[vs + k] == '!' && b_strieq_n(s + vs + k + 1, "important", 9)) { vl = k; break; }
        }
        BDecl *d = (BDecl *)b_arena_alloc(sizeof(BDecl));

        if (!d) break;
        d->prop = b_strdup(prop);
        d->val = b_strndup(s + vs, vl);
        d->next = 0;
        *tail = d;
        tail = &d->next;
    }
    *out = head;
}

/* parse one compound selector token (no spaces) */
static int css_parse_compound(const char *s, UINT32 len, BCompound *c)
{
    UINT32 i = 0;

    b_zero(c, sizeof *c);
    while (i < len) {
        char ch = s[i];

        if (ch == '*') { i++; }
        else if (ch == '.') {
            i++;
            UINT32 st = i;

            while (i < len && s[i] != '.' && s[i] != '#' && s[i] != '[' && s[i] != ':') i++;
            if (c->nclasses < 4 && i > st) {
                UINT32 n = i - st;

                if (n > 39) n = 39;
                for (UINT32 k = 0; k < n; k++) c->classes[c->nclasses][k] = s[st + k];
                c->classes[c->nclasses][n] = 0;
                c->nclasses++;
            }
        } else if (ch == '#') {
            i++;
            UINT32 st = i;

            while (i < len && s[i] != '.' && s[i] != '#' && s[i] != '[' && s[i] != ':') i++;
            UINT32 n = i - st;

            if (n > 39) n = 39;
            for (UINT32 k = 0; k < n; k++) c->id[k] = s[st + k];
            c->id[n] = 0;
        } else if (ch == '[') {
            i++;
            UINT32 st = i;

            while (i < len && s[i] != ']') i++;
            UINT32 en = i;
            if (i < len) i++;
            UINT32 eq = st;

            while (eq < en && s[eq] != '=') eq++;
            UINT32 an = eq - st;

            if (an > 31) an = 31;
            for (UINT32 k = 0; k < an; k++) {
                char x = s[st + k];

                if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
                c->attr_name[k] = x;
            }
            c->attr_name[an] = 0;
            if (eq < en) {
                c->attr_op = 1;
                UINT32 vs = eq + 1;
                UINT32 q = 0;

                if (vs < en && (s[vs] == '"' || s[vs] == '\'')) { q = s[vs]; vs++; en--; }
                UINT32 vn = en > vs ? en - vs : 0;

                if (vn > 63) vn = 63;
                for (UINT32 k = 0; k < vn; k++) c->attr_val[k] = s[vs + k];
                c->attr_val[vn] = 0;
                (void)q;
            }
        } else if (ch == ':') {
            return 0;            /* pseudo classes unsupported */
        } else if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) {
            UINT32 st = i;

            while (i < len && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
                               (s[i] >= '0' && s[i] <= '9') || s[i] == '-')) i++;
            UINT32 n = i - st;

            if (n > 23) n = 23;
            for (UINT32 k = 0; k < n; k++) {
                char x = s[st + k];

                if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
                c->tag[k] = x;
            }
            c->tag[n] = 0;
        } else {
            return 0;
        }
    }
    return 1;
}

static int css_parse_selector(const char *s, UINT32 len, BRule *r)
{
    r->ncomp = 0;
    r->spec = 0;
    UINT32 i = 0;
    int next_comb = 0;

    while (i < len) {
        while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
        if (i >= len) break;
        if (s[i] == '>') { next_comb = 1; i++; continue; }
        if (s[i] == '+' || s[i] == '~') return 0;
        UINT32 st = i;

        while (i < len && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r' && s[i] != '>') i++;
        if (r->ncomp >= 6) return 0;
        if (!css_parse_compound(s + st, i - st, &r->comp[r->ncomp])) return 0;
        if (r->ncomp == 0) r->comb[0] = 0;
        else r->comb[r->ncomp] = (UINT8)next_comb;
        BCompound *c = &r->comp[r->ncomp];

        if (c->id[0]) r->spec = (UINT16)(r->spec + 100);
        r->spec = (UINT16)(r->spec + c->nclasses * 10);
        if (c->tag[0]) r->spec = (UINT16)(r->spec + 1);
        if (c->attr_name[0]) r->spec = (UINT16)(r->spec + 10);
        r->ncomp++;
        next_comb = 0;
    }
    return r->ncomp > 0;
}

static void css_parse_sheet(const char *s, UINT32 len)
{
    UINT32 i = 0;

    while (i < len) {
        /* skip whitespace and comments */
        for (;;) {
            while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
            if (i + 1 < len && s[i] == '/' && s[i + 1] == '*') {
                i += 2;
                while (i + 1 < len && !(s[i] == '*' && s[i + 1] == '/')) i++;
                i = i + 1 < len ? i + 2 : len;
                continue;
            }
            break;
        }
        if (i >= len) break;
        /* selector prelude up to { */
        UINT32 ps = i;

        while (i < len && s[i] != '{' && s[i] != '}') i++;
        if (i >= len) break;
        if (s[i] == '}') { i++; continue; }
        UINT32 pe = i++;
        if (ps < len && s[ps] == '@') {
            /* skip at-rule block (or statement up to ;) */
            int depth = 1;

            while (i < len && depth > 0) {
                if (s[i] == '{') depth++;
                else if (s[i] == '}') depth--;
                i++;
            }
            continue;
        }
        UINT32 bs = i;
        int depth = 1;

        while (i < len && depth > 0) {
            if (s[i] == '{') depth++;
            else if (s[i] == '}') { depth--; if (depth == 0) break; }
            i++;
        }
        UINT32 be = i;
        if (i < len) i++;
        BDecl *decls = 0;

        css_parse_decl_block(s + bs, be - bs, &decls);
        if (!decls) continue;
        /* split selector list by commas at top level */
        UINT32 a = ps;

        for (UINT32 b = ps; b <= pe; b++) {
            if (b != pe && s[b] != ',') continue;
            UINT32 ss = a, se = b;

            while (ss < se && (s[ss] == ' ' || s[ss] == '\t' || s[ss] == '\n' || s[ss] == '\r')) ss++;
            while (se > ss && (s[se - 1] == ' ' || s[se - 1] == '\t' || s[se - 1] == '\n' || s[se - 1] == '\r')) se--;
            if (se > ss) {
                BRule *r = (BRule *)b_arena_alloc(sizeof(BRule));

                if (r) {
                    b_zero(r, sizeof *r);
                    if (css_parse_selector(s + ss, se - ss, r)) {
                        r->decls = decls;
                        r->order = css_rule_order++;
                        r->next = 0;
                        /* append to preserve order */
                        if (!css_rules) css_rules = r;
                        else {
                            BRule *q = css_rules;

                            while (q->next) q = q->next;
                            q->next = r;
                        }
                    }
                }
            }
            a = b + 1;
        }
    }
}

static int css_class_has(BNode *n, const char *cls)
{
    const char *v = dom_attr_val(n, "class");

    if (!v) return 0;
    UINT32 cl = b_strlen(cls);
    UINT32 i = 0;

    while (v[i]) {
        while (v[i] == ' ' || v[i] == '\t' || v[i] == '\n' || v[i] == '\r') i++;
        UINT32 st = i;

        while (v[i] && v[i] != ' ' && v[i] != '\t' && v[i] != '\n' && v[i] != '\r') i++;
        if (i - st == cl && b_strieq_n(v + st, cls, cl)) return 1;
    }
    return 0;
}

static int css_match_compound(BNode *n, const BCompound *c)
{
    if (!n || n->type != NODE_ELEM) return 0;
    if (c->tag[0] && !b_streq(n->tag, c->tag)) return 0;
    if (c->id[0]) {
        const char *id = dom_attr_val(n, "id");

        if (!id || !b_streq(id, c->id)) return 0;
    }
    for (int k = 0; k < c->nclasses; k++) {
        if (!css_class_has(n, c->classes[k])) return 0;
    }
    if (c->attr_name[0]) {
        const char *v = dom_attr_val(n, c->attr_name);

        if (!v) return 0;
        if (c->attr_op && !b_streq(v, c->attr_val)) return 0;
    }
    return 1;
}

static int css_match_rule(BNode *n, BRule *r)
{
    if (r->ncomp <= 0) return 0;
    if (!css_match_compound(n, &r->comp[r->ncomp - 1])) return 0;
    BNode *cur = n;

    for (int k = r->ncomp - 2; k >= 0; k--) {
        if (r->comb[k + 1] == 1) {
            cur = cur->parent;
            if (!cur || !css_match_compound(cur, &r->comp[k])) return 0;
        } else {
            BNode *p = cur->parent;

            while (p && p->type == NODE_ELEM && !css_match_compound(p, &r->comp[k])) p = p->parent;
            if (!p || p->type != NODE_ELEM) return 0;
            cur = p;
        }
    }
    return 1;
}

static void css_ua_defaults(BNode *n, BStyle *st)
{
    const char *t = n->tag;

    st->display = 0;
    st->bg = 0;
    st->has_bg = 0;
    st->margin_top = 0;
    st->margin_bottom = 0;
    st->pad_left = 0;
    st->pad_right = 0;
    st->pre = 0;
    /* position/box fields are NOT inherited */
    st->pos = 0;
    st->has_x = st->has_y = st->x_right = st->y_bottom = 0;
    st->has_w = st->has_h = 0;
    st->x_pct = st->y_pct = st->w_pct = st->h_pct = 0;
    st->x_center = 0;
    st->mx_auto = 0;
    st->pos_x = st->pos_y = st->box_w = st->box_h = 0;
    st->margin_left = st->margin_right = 0;
    st->pad_top = st->pad_bottom = 0;
    st->flex = st->flex_col = 0;
    st->justify = st->align_items = 0;
    st->gap = 0;
    st->has_border = 0;
    st->border_w = 0;
    st->border_color = 0;
    st->rel_x = st->rel_y = 0;
    st->text_transform = 0;
    st->inline_block = 0;
    if (dom_is_skip_render(n)) { st->display = 2; return; }
    if (dom_attr(n, "hidden")) st->display = 2;
    if (b_streq(t, "div") || b_streq(t, "p") || b_streq(t, "section") || b_streq(t, "article") ||
        b_streq(t, "header") || b_streq(t, "footer") || b_streq(t, "nav") || b_streq(t, "main") ||
        b_streq(t, "aside") || b_streq(t, "ul") || b_streq(t, "ol") || b_streq(t, "li") ||
        b_streq(t, "table") || b_streq(t, "tr") || b_streq(t, "form") || b_streq(t, "fieldset") || 
        b_streq(t, "figure") || b_streq(t, "figcaption") || b_streq(t, "dl") || b_streq(t, "dt") ||
        b_streq(t, "dd") || b_streq(t, "address") || b_streq(t, "html") || b_streq(t, "body"))
        st->display = 1;
    if (b_streq(t, "p")) { st->margin_top = 8; st->margin_bottom = 8; }
    if (b_streq(t, "h1")) { st->scale = 4; st->bold = 1; st->margin_top = 12; st->margin_bottom = 10; st->color = fb_rgb(12, 44, 110); }
    else if (b_streq(t, "h2")) { st->scale = 3; st->bold = 1; st->margin_top = 10; st->margin_bottom = 8; st->color = fb_rgb(18, 62, 130); }
    else if (b_streq(t, "h3") || b_streq(t, "h4") || b_streq(t, "h5") || b_streq(t, "h6")) {
        st->scale = 3; st->bold = 1; st->margin_top = 8; st->margin_bottom = 6; st->color = fb_rgb(26, 84, 150);
    }
    if (b_streq(t, "ul") || b_streq(t, "ol")) { st->pad_left = 20; st->margin_top = 6; st->margin_bottom = 6; }
    if (b_streq(t, "li")) { st->margin_top = 2; st->margin_bottom = 2; }
    if (b_streq(t, "blockquote")) { st->pad_left = 24; st->italic = 1; st->margin_top = 8; st->margin_bottom = 8; }
    if (b_streq(t, "a")) { st->color = fb_rgb(0, 0, 200); st->underline = 1; }
    if (b_streq(t, "b") || b_streq(t, "strong") || b_streq(t, "th")) st->bold = 1;
    if (b_streq(t, "i") || b_streq(t, "em") || b_streq(t, "cite") || b_streq(t, "var")) st->italic = 1;
    if (b_streq(t, "u") || b_streq(t, "ins")) st->underline = 1;
    if (b_streq(t, "strike") || b_streq(t, "s") || b_streq(t, "del")) st->underline = 1;
    if (b_streq(t, "small")) st->scale = 1;
    if (b_streq(t, "big")) st->scale = 3;
    if (b_streq(t, "pre") || b_streq(t, "code")) {
        if (b_streq(t, "pre")) { st->pre = 1; st->display = 1; st->margin_top = 8; st->margin_bottom = 8; }
    }
    if (b_streq(t, "mark")) { st->bg = fb_rgb(255, 240, 120); st->has_bg = 1; }
    if (b_streq(t, "button") || b_streq(t, "input") || b_streq(t, "textarea")) {
        st->bg = fb_rgb(220, 224, 235); st->has_bg = 1; st->pad_left = 4; st->pad_right = 4;
    }
    if (b_streq(t, "hr")) { st->display = 1; st->margin_top = 8; st->margin_bottom = 8; }
    if (b_streq(t, "center")) { st->display = 1; st->align = 1; }
    const char *halign = dom_attr_val(n, "align");
    if (halign) {
        if (b_strieq_n(halign, "center", 6)) st->align = 1;
        else if (b_strieq_n(halign, "right", 5)) st->align = 2;
        else if (b_strieq_n(halign, "left", 4)) st->align = 0;
    }
}

static void css_apply_inline_text(BNode *n, BStyle *st, UINT32 pri, UINT32 *prio)
{
    const char *style = dom_attr_val(n, "style");

    if (!style) return;
    /* stream declarations without allocating */
    const char *p = style;

    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';') p++;
        if (!*p) break;
        const char *ps = p;

        while (*p && *p != ':' && *p != ';') p++;
        if (*p != ':') { while (*p && *p != ';') p++; continue; }
        const char *pe = p++;
        const char *vs = p;

        while (*p && *p != ';') p++;
        const char *ve = p;
        if (*p == ';') p++;
        char prop[32], val[96];
        int pn = (int)(pe - ps), vn = (int)(ve - vs);

        while (ps < pe && (*ps == ' ' || *ps == '\t')) { ps++; pn--; }
        while (pe > ps && (pe[-1] == ' ' || pe[-1] == '\t')) { pe--; pn--; }
        while (vs < ve && (*vs == ' ' || *vs == '\t')) { vs++; vn--; }
        while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) { ve--; vn--; }
        if (pn <= 0 || vn <= 0 || pn > 31 || vn > 95) continue;
        for (int k = 0; k < pn; k++) prop[k] = ps[k];
        prop[pn] = 0;
        for (int k = 0; k < vn; k++) val[k] = vs[k];
        val[vn] = 0;
        css_apply_decl(st, prop, val, pri, prio);
    }
}

static void css_compute_node(BNode *n, BStyle *parent, int has_parent)
{
    if (!n) return;
    if (n->type == NODE_TEXT) {
        if (has_parent) n->st = *parent;
        return;
    }
    if (n->type != NODE_ELEM) {
        for (BNode *c = n->first; c; c = c->next) css_compute_node(c, parent, has_parent);
        return;
    }
    BStyle inherited;
    BStyle *src = has_parent ? parent : 0;

    /* start with inherited properties from parent */
    if (src) {
        inherited = *src;
    } else {
        b_zero(&inherited, sizeof inherited);
        inherited.color = fb_rgb(20, 24, 40);
        inherited.has_color = 1;
        inherited.scale = 2;
        inherited.display = 1;
    }
    css_ua_defaults(n, &inherited);
    UINT32 prio[P_COUNT];

    for (int k = 0; k < P_COUNT; k++) prio[k] = 0;
    /* rules */
    for (BRule *r = css_rules; r; r = r->next) {
        if (!css_match_rule(n, r)) continue;
        UINT32 pri = 1u + (UINT32)r->spec * 100000u + r->order;

        for (BDecl *d = r->decls; d; d = d->next) css_apply_decl(&inherited, d->prop, d->val, pri, prio);
    }
    css_apply_inline_text(n, &inherited, 0x30000000u, prio);
    /* JS style overrides */
    for (BDecl *d = n->js_style; d; d = d->next) {
        css_apply_decl(&inherited, d->prop, d->val, 0x38000000u, prio);
    }
    n->st = inherited;
    for (BNode *c = n->first; c; c = c->next) css_compute_node(c, &n->st, 1);
}

static void css_compute_all(BNode *root)
{
    css_rule_order = 0;
    for (BNode *c = root ? root->first : 0; c; c = c->next) css_compute_node(c, 0, 0);
}
