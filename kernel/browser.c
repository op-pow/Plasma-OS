/* PlasmaOS web browser: HTML + CSS + JavaScript subset over HTTP.
 * Included by kernel.c after net.c. DOM/CSS/JS live in brow_dom.c,
 * brow_css.c and brow_js.c (all included here). The renderer lays the DOM
 * out into styled, word-wrapped text cells and paints them with the kernel's
 * 5x7 font (bold/italic/underline/colors/backgrounds/CSS font sizes).
 * HTTP/1.0 and HTTPS (TLS 1.3); PNG images decode and draw; JS numbers are integers.
 */

#define BROW_MAX_LINES 650
#define BROW_COLS 256
#define BROW_URL_MAX 768
#define BROW_ARENA_SIZE (24 * 1024 * 1024)
#define BROW_HTML_CAP (256 * 1024 - 2)
#define NODE_DOC 0
#define NODE_ELEM 1
#define NODE_TEXT 2

typedef struct BDecl {
    char *prop;
    char *val;
    struct BDecl *next;
} BDecl;

typedef struct BAttr {
    char *name;
    char *value;
    struct BAttr *next;
} BAttr;

typedef struct BStyle {
    UINT32 color;
    UINT8 has_color;
    UINT32 bg;
    UINT8 has_bg;
    UINT8 display;               /* 0 inline, 1 block, 2 none */
    UINT8 scale;                 /* 1..4 */
    UINT8 bold, italic, underline;
    UINT8 align;                 /* 0 left, 1 center, 2 right */
    UINT16 margin_top, margin_bottom, pad_left, pad_right;
    UINT8 pre;
    UINT8 pos;                   /* 0 static, 1 relative, 2 absolute, 3 fixed */
    UINT8 has_x, has_y, x_right, y_bottom, has_w, has_h;
    UINT8 x_pct, y_pct, w_pct, h_pct, x_center;
    UINT8 mx_auto;
    UINT16 pos_x, pos_y, box_w, box_h;
    UINT16 margin_left, margin_right, pad_top, pad_bottom;
    UINT8 flex, flex_col, justify, align_items;
    UINT16 gap;
    UINT8 has_border;
    UINT16 border_w;
    UINT32 border_color;
    INT16 rel_x, rel_y;
    UINT8 text_transform;
    UINT8 inline_block;
} BStyle;

typedef struct BNode {
    UINT8 type;
    char *tag;
    BAttr *attrs;
    struct BNode *parent, *first, *last, *next;
    char *text;
    UINT32 text_len;
    BStyle st;
    BDecl *js_style;
    char input_val[128];
    UINT8 has_input_val;
    UINT8 checked;
    void *js_wrapper;
    void *js_style_obj;
    void *js_classlist_obj;
    int lay_line;
    UINT32 lay_box_x;
    UINT8 lay_valid;
} BNode;

/* freestanding mem* symbols clang may emit for struct/array copies */
void *memcpy(void *dst, const void *src, unsigned long n)
{
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;

    for (unsigned long i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *memset(void *dst, int c, unsigned long n)
{
    UINT8 *d = (UINT8 *)dst;

    for (unsigned long i = 0; i < n; i++) d[i] = (UINT8)c;
    return dst;
}

void *memmove(void *dst, const void *src, unsigned long n)
{
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;

    if (d < s) for (unsigned long i = 0; i < n; i++) d[i] = s[i];
    else for (unsigned long i = n; i > 0; i--) d[i - 1] = s[i - 1];
    return dst;
}

/* ---- browser arena (persistent memory, reset on every navigation) ---- */
static UINT8 *b_arena;
static UINT32 b_arena_cap, b_arena_used;

static void *b_arena_alloc(UINT32 n)
{
    n = (n + 7u) & ~7u;
    if (b_arena_used + n > b_arena_cap) return 0;
    UINT8 *p = b_arena + b_arena_used;

    b_arena_used += n;
    for (UINT32 i = 0; i < n; i++) p[i] = 0;
    return p;
}

#include "brow_dom.c"
#include "brow_css.c"
static void url_resolve(const char *base, const char *href, char *out, UINT32 cap);
#pragma clang attribute push (__attribute__((target("sse2"))), apply_to = function)
#include "brow_js.c"
#pragma clang attribute pop

typedef struct {
    char ch[BROW_COLS];
    UINT16 cx[BROW_COLS];        /* per-char x offset from line content start */
    UINT32 fg[BROW_COLS];
    UINT32 bg[BROW_COLS];
    UINT8 flags[BROW_COLS];      /* bit0 bold, bit1 italic, bit2 underline, bit3 bg */
    UINT8 scale[BROW_COLS];
    BNode *src[BROW_COLS];
    UINT16 len;
    UINT16 last_space;
    UINT8 align;
    UINT8 has_line_bg;
    UINT32 line_bg;
    UINT32 box_x, box_w;
    UINT8 has_border;
    UINT32 border_color;
    UINT16 border_w;
    UINT16 pre_px;
    UINT16 lh;
    UINT16 forced_h;
    UINT16 text_yoff;
    UINT16 maxscale;
    UINT16 pad_left;
    UINT16 pad_right;
    UINT32 w;
} BR_LINE;

typedef struct {
    UINT8 align;
    UINT8 has_bg;
    UINT32 bg;
    UINT32 pad_left, pad_right;
    UINT32 box_x, box_w;
    UINT8 pre;
    UINT8 has_border;
    UINT32 border_color;
    UINT16 border_w;
} BCTX;

typedef struct {
    BR_LINE *lines;
    int n, cap;
    UINT32 maxw;
    UINT32 pending_margin;
    int cur;
    int pending_space;
    UINT32 line_w;
} LAY;

static UINT8 *brow_html;
static UINT32 brow_html_len, brow_html_cap;
static UINT8 *brow_css_buf;
static UINT8 *brow_js_buf;
static BR_LINE *brow_lines;
static int brow_nlines;
static int brow_scroll;
static int brow_inited;
static int brow_has_html;
static char brow_url[BROW_URL_MAX];
static char brow_edit[BROW_URL_MAX];
static int brow_edit_len;
static int brow_fresh = 1;
static volatile int brow_repaint;
static volatile int brow_go;
static char brow_pending[BROW_URL_MAX];
static BNode *brow_doc;
static BNode *brow_focus_input;
static UINT32 brow_page_bg;
static char brow_msg_title[96], brow_msg_body[220];
static LAY brow_lw;
static int brow_ext_css_count, brow_ext_js_count;

#include "brow_img.c"

typedef struct {
    int line;
    BNode *node;
    BImage *img;
    UINT32 w, h;
    UINT8 align;
} BROW_IMGDRAW;
#define BROW_MAX_IMGDRAW 24
static BROW_IMGDRAW brow_img_draws[BROW_MAX_IMGDRAW];
static int brow_img_draw_n;

typedef struct {
    int line;
    int start, end;              /* char range in the line (spaces included) */
    BNode *node;
} BROW_BTN;
#define BROW_MAX_BTNS 64
static BROW_BTN brow_btns[BROW_MAX_BTNS];
static int brow_btn_n;

typedef struct {
    int line;
    BNode *node;
    UINT32 x, yoff, w, h;
    UINT32 bg;
    UINT8 has_bg;
    UINT32 border;
    UINT8 has_border;
} BROW_BOX;
#define BROW_MAX_BOXES 128
static BROW_BOX brow_boxes[BROW_MAX_BOXES];
static int brow_box_n;

typedef struct {
    BNode *node;
    UINT32 base_x;
    int base_line;
    UINT8 has_base;
} BROW_ABS;
#define BROW_MAX_ABS 32
static BROW_ABS brow_abs[BROW_MAX_ABS];
static int brow_abs_n;

static void url_resolve(const char *base, const char *href, char *out, UINT32 cap);
static void browser_navigate(const char *url);
static void brow_rerender_dom(void);
static int browser_max_scroll(void);
static void layout_doc(void);
static void browser_show_message(const char *title, const char *body);

static void browser_rect(UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    app_rect(APP_BROWSER, x, y, w, h);
}

static void browser_view(UINT32 *x, UINT32 *y, UINT32 *w, UINT32 *h)
{
    UINT32 bx, by, bw, bh;

    browser_rect(&bx, &by, &bw, &bh);
    *x = bx + 12;
    *y = by + 74;
    *w = bw > 24 ? bw - 24 : 1;
    *h = bh > 82 ? bh - 82 : 1;
}

/* ---- styled text layout ---- */

static void lay_reset(LAY *lw, UINT32 maxw)
{
    lw->lines = brow_lines;
    lw->n = 0;
    lw->cap = BROW_MAX_LINES;
    lw->maxw = maxw > 16 ? maxw : 16;
    lw->pending_margin = 0;
    lw->cur = -1;
    lw->pending_space = 0;
    lw->line_w = 0;
}

static UINT16 lay_line_height(UINT16 maxscale)
{
    if (!maxscale) maxscale = 2;
    return (UINT16)(7 * maxscale + (maxscale >= 4 ? 10 : 8));
}

static void lay_recalc_line(BR_LINE *L)
{
    UINT32 w = 0;
    UINT16 ms = 0, ls = 0xFFFF;

    for (int i = 0; i < L->len; i++) {
        UINT32 end = (UINT32)L->cx[i] + 6u * L->scale[i];
        if (end > w) w = end;
        if (L->scale[i] > ms) ms = L->scale[i];
        if (L->ch[i] == ' ') ls = (UINT16)i;
    }
    L->w = w;
    L->maxscale = ms ? ms : 2;
    L->lh = lay_line_height(L->maxscale);
    if (L->forced_h > L->lh) L->lh = L->forced_h;
    L->last_space = ls;
}

static void lay_open_line(LAY *lw, BCTX *c, BStyle *st)
{
    if (lw->cur >= 0 && lw->cur < lw->n) return;
    if (lw->n >= lw->cap) { lw->cur = lw->cap - 1; return; }
    BR_LINE *L = &lw->lines[lw->n];

    b_zero(L, sizeof *L);
    L->pre_px = (UINT16)(lw->pending_margin > 300 ? 300 : lw->pending_margin);
    lw->pending_margin = 0;
    L->align = c->align;
    L->has_line_bg = c->has_bg;
    L->line_bg = c->bg;
    L->pad_left = (UINT16)c->pad_left;
    L->pad_right = (UINT16)c->pad_right;
    L->box_x = c->box_x;
    L->box_w = c->box_w ? c->box_w : lw->maxw;
    L->has_border = c->has_border;
    L->border_color = c->border_color;
    L->border_w = c->border_w;
    L->maxscale = st ? st->scale : 2;
    L->lh = lay_line_height(L->maxscale);
    lw->cur = lw->n;
    lw->line_w = 0;
    lw->n++;
}

static void lay_flush(LAY *lw)
{
    if (lw->cur >= 0 && lw->cur < lw->n) lay_recalc_line(&lw->lines[lw->cur]);
    lw->cur = -1;
    lw->pending_space = 0;
    lw->line_w = 0;
}

static void lay_raw_char(LAY *lw, BCTX *c, BStyle *st, BNode *src, char ch)
{
    lay_open_line(lw, c, st);
    if (lw->cur < 0 || lw->cur >= lw->n) return;
    BR_LINE *L = &lw->lines[lw->cur];
    UINT32 cw = 6u * st->scale;

    UINT32 wrap_w = lw->maxw;
    if (c && wrap_w > c->pad_left + c->pad_right + 32)
        wrap_w -= c->pad_left + c->pad_right;
    if (L->len > 0 && lw->line_w + cw > wrap_w) {
        int cut = L->last_space != 0xFFFF ? L->last_space : -1;

        if (cut > 0 && cut < L->len - 1) {
            char tch[BROW_COLS];
            UINT16 tcx[BROW_COLS];
            UINT32 tfg[BROW_COLS], tbg[BROW_COLS];
            UINT8 tfl[BROW_COLS], tsc[BROW_COLS];
            BNode *tsrc[BROW_COLS];
            int tail = 0;

            for (int i = cut + 1; i < L->len; i++) {
                tch[tail] = L->ch[i]; tcx[tail] = L->cx[i]; tfg[tail] = L->fg[i]; tbg[tail] = L->bg[i];
                tfl[tail] = L->flags[i]; tsc[tail] = L->scale[i]; tsrc[tail] = L->src[i];
                tail++;
            }
            L->len = (UINT16)cut;
            lay_recalc_line(L);
            lw->pending_margin = 0;
            lw->cur = -1;
            lay_open_line(lw, c, st);
            if (lw->cur < 0) return;
            L = &lw->lines[lw->cur];
            L->pre_px = 0;
            for (int i = 0; i < tail && i < BROW_COLS - 1; i++) {
                L->ch[i] = tch[i]; L->cx[i] = (UINT16)(tcx[i] - tcx[0]);
                L->fg[i] = tfg[i]; L->bg[i] = tbg[i];
                L->flags[i] = tfl[i]; L->scale[i] = tsc[i]; L->src[i] = tsrc[i];
            }
            L->len = (UINT16)tail;
            lay_recalc_line(L);
            lw->line_w = L->w;
        } else {
            lay_flush(lw);
            lw->pending_margin = 0;
            lay_open_line(lw, c, st);
            if (lw->cur < 0) return;
            L = &lw->lines[lw->cur];
            L->pre_px = 0;
        }
    }
    if (L->len >= BROW_COLS - 1) return;
    int i = L->len;

    if (st->text_transform == 1 && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    else if (st->text_transform == 2 && ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
    L->ch[i] = ch;
    L->cx[i] = (UINT16)lw->line_w;
    L->fg[i] = st->has_color ? st->color : fb_rgb(20, 24, 40);
    L->bg[i] = st->bg;
    L->flags[i] = (UINT8)((st->bold ? 1 : 0) | (st->italic ? 2 : 0) | (st->underline ? 4 : 0) | (st->has_bg ? 8 : 0));
    L->scale[i] = st->scale < 1 ? 1 : st->scale > 4 ? 4 : st->scale;
    L->src[i] = src;
    L->len++;
    lw->line_w += 6u * L->scale[i];
    if (ch == ' ') L->last_space = (UINT16)i;
    if (L->scale[i] > L->maxscale) L->maxscale = L->scale[i];
    L->lh = lay_line_height(L->maxscale);
    L->w = lw->line_w;
}

static void lay_emit_char(LAY *lw, BCTX *c, BStyle *st, BNode *src, char ch)
{
    if (c->pre) {
        if (ch == '\r') return;
        if (ch == '\n') { lay_flush(lw); return; }
        if (ch == '\t') {
            for (int k = 0; k < 4; k++) lay_raw_char(lw, c, st, src, ' ');
            return;
        }
        lay_raw_char(lw, c, st, src, ch);
        return;
    }
    if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        if (lw->cur >= 0 && lw->cur < lw->n && lw->lines[lw->cur].len > 0) lw->pending_space = 1;
        return;
    }
    if (lw->pending_space && lw->cur >= 0 && lw->cur < lw->n && lw->lines[lw->cur].len > 0) {
        lw->pending_space = 0;
        lay_raw_char(lw, c, st, src, ' ');
    } else lw->pending_space = 0;
    lay_raw_char(lw, c, st, src, ch);
}

static void lay_emit_str(LAY *lw, BCTX *c, BStyle *st, BNode *src, const char *s)
{
    for (int i = 0; s && s[i]; i++) lay_emit_char(lw, c, st, src, s[i]);
}

static void lay_blank_line(LAY *lw, BCTX *c)
{
    lay_flush(lw);
    BStyle st;

    b_zero(&st, sizeof st);
    st.scale = 2;
    st.color = fb_rgb(20, 24, 40);
    st.has_color = 1;
    lay_open_line(lw, c, &st);
    lw->pending_margin = 0;
    lay_flush(lw);
}

static void layout_children(LAY *lw, BCTX *ctx, BNode *parent);

static int btn_add(int line, int start, int end, BNode *n)
{
    if (end <= start || brow_btn_n >= BROW_MAX_BTNS) return 0;
    BROW_BTN *b = &brow_btns[brow_btn_n++];

    b->line = line; b->start = start; b->end = end; b->node = n;
    return 1;
}

static void layout_emit_button(LAY *lw, BCTX *ctx, BStyle *st, BNode *n, const char *label)
{
    lay_open_line(lw, ctx, st);
    if (lw->cur < 0) return;
    int line = lw->cur;
    int start = lw->lines[line].len;

    lay_emit_char(lw, ctx, st, n, ' ');
    lay_emit_str(lw, ctx, st, n, label && *label ? label : "Button");
    lay_emit_char(lw, ctx, st, n, ' ');
    if (lw->cur == line) {
        int end = lw->lines[line].len;
        btn_add(line, start, end, n);
    }
}

static UINT32 img_dim_attr(BNode *n, const char *name)
{
    const char *v = dom_attr_val(n, name);
    UINT32 val = 0;

    if (!v) return 0;
    while (*v == ' ' || *v == '\t') v++;
    while (*v >= '0' && *v <= '9') { val = val * 10 + (UINT32)(*v - '0'); v++; }
    return val;
}

static int layout_img_node(LAY *lw, BCTX *ctx, BNode *n, BStyle *st)
{
    const char *src = dom_attr_val(n, "src");

    if (!src || !*src) return 0;
    char rurl[BROW_URL_MAX + 64];

    url_resolve(brow_url, src, rurl, sizeof rurl);
    BImage *im = brow_img_get(rurl);
    if (!im) return 0;

    UINT32 dw = img_dim_attr(n, "width");
    UINT32 dh = img_dim_attr(n, "height");
    if (!dw && st->has_w && !st->w_pct) dw = st->box_w;
    if (!dh && st->has_h && !st->h_pct) dh = st->box_h;
    if (dw && !dh) dh = (UINT32)((UINT64)im->h * dw / im->w);
    else if (dh && !dw) dw = (UINT32)((UINT64)im->w * dh / im->h);
    else if (!dw) { dw = im->w; dh = im->h; }
    if (!dw || !dh) { dw = im->w; dh = im->h; }

    UINT32 maxw = lw->maxw > ctx->pad_left + ctx->pad_right + 16
                  ? lw->maxw - ctx->pad_left - ctx->pad_right - 8 : 64;
    if (dw > maxw) {
        dh = (UINT32)((UINT64)dh * maxw / dw);
        dw = maxw;
    }
    if (dh > 720) { dw = (UINT32)((UINT64)dw * 720 / dh); dh = 720; }
    if (!dw || !dh) return 0;

    lay_flush(lw);
    if (st->margin_top > lw->pending_margin) lw->pending_margin = st->margin_top;
    BCTX cc = *ctx;
    cc.align = st->align;
    if (st->mx_auto) cc.align = 1;
    lay_open_line(lw, &cc, st);
    if (lw->cur < 0) return 1;
    BR_LINE *L = &lw->lines[lw->cur];
    L->lh = (UINT16)(dh + 6);
    L->w = dw;
    L->len = 0;
    if (brow_img_draw_n < BROW_MAX_IMGDRAW) {
        BROW_IMGDRAW *d = &brow_img_draws[brow_img_draw_n++];
        d->line = lw->cur;
        d->node = n;
        d->img = im;
        d->w = dw;
        d->h = dh;
        d->align = st->align;
    }
    lw->cur = -1;
    lw->pending_space = 0;
    lw->line_w = 0;
    if (st->margin_bottom > lw->pending_margin) lw->pending_margin = st->margin_bottom;
    return 1;
}

static UINT32 flex_text_width(BNode *n)
{
    if (!n) return 0;
    if (n->type == NODE_TEXT) {
        UINT32 sc = n->st.scale ? n->st.scale : 2;
        if (sc > 4) sc = 4;
        return n->text_len * 6u * sc;
    }
    if (n->type != NODE_ELEM || dom_is_skip_render(n) || n->st.display == 2) return 0;
    UINT32 w = 0;
    for (BNode *c = n->first; c; c = c->next) w += flex_text_width(c);
    return w;
}

static void flex_add_char(LAY *lw, BStyle *st, BNode *src, char ch, UINT32 maxx)
{
    if (lw->cur < 0) return;
    BR_LINE *L = &lw->lines[lw->cur];
    if (L->len >= BROW_COLS - 1) return;
    UINT32 sc = st ? st->scale : 2;
    if (!sc) sc = 2;
    if (sc > 4) sc = 4;
    UINT32 cw = 6u * sc;
    if (lw->line_w + cw > maxx) return;
    int i = L->len;
    if (st && st->text_transform == 1 && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    else if (st && st->text_transform == 2 && ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
    L->ch[i] = ch;
    L->cx[i] = (UINT16)lw->line_w;
    L->fg[i] = (st && st->has_color) ? st->color : fb_rgb(20, 24, 40);
    L->bg[i] = 0;
    L->flags[i] = (UINT8)((st && st->bold ? 1 : 0) | (st && st->italic ? 2 : 0) | (st && st->underline ? 4 : 0));
    L->scale[i] = (UINT8)sc;
    L->src[i] = src;
    L->len++;
    lw->line_w += cw;
    if (sc > L->maxscale) L->maxscale = (UINT16)sc;
    L->lh = lay_line_height(L->maxscale);
    if (L->forced_h > L->lh) L->lh = L->forced_h;
    L->w = lw->line_w;
}

static void flex_emit_str(LAY *lw, BStyle *st, BNode *src, const char *s, UINT32 maxx)
{
    if (!s) return;
    for (int i = 0; s[i]; i++) {
        char c = s[i];
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        flex_add_char(lw, st, src, c, maxx);
    }
}

static void flex_emit_node(LAY *lw, BNode *n, UINT32 maxx)
{
    if (!n || lw->cur < 0) return;
    if (n->type == NODE_TEXT) {
        BStyle *st = &n->st;
        if (!st->scale) { st->scale = 2; st->has_color = 1; st->color = fb_rgb(20, 24, 40); }
        for (UINT32 i = 0; i < n->text_len; i++) {
            char c = n->text[i];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            flex_add_char(lw, st, n->parent ? n->parent : n, c, maxx);
        }
        return;
    }
    if (n->type != NODE_ELEM) return;
    if (dom_is_skip_render(n) || n->st.display == 2) return;
    if (dom_is_tag(n, "br")) return;
    if (dom_is_tag(n, "img")) {
        const char *alt = dom_attr_val(n, "alt");
        flex_emit_str(lw, &n->st, n, alt && *alt ? alt : "[img]", maxx);
        return;
    }
    if (dom_is_tag(n, "input")) {
        const char *v = n->has_input_val ? n->input_val : dom_attr_val(n, "value");
        flex_emit_str(lw, &n->st, n, v && *v ? v : "", maxx);
        return;
    }
    if (dom_is_tag(n, "button")) {
        char *txt = dom_text_content(n);
        flex_emit_str(lw, &n->st, n, txt ? txt : "Button", maxx);
        return;
    }
    for (BNode *c = n->first; c; c = c->next) flex_emit_node(lw, c, maxx);
}

static void layout_flex_row(LAY *lw, BCTX *ctx, BNode *n, BStyle *st)
{
    struct { BNode *node; UINT32 w, h; } items[16];
    int ni = 0;
    UINT32 avail = lw->maxw > ctx->pad_left + ctx->pad_right ? lw->maxw - ctx->pad_left - ctx->pad_right : 16;

    for (BNode *c = n->first; c && ni < 16; c = c->next) {
        if (c->type == NODE_TEXT) {
            UINT32 tw = flex_text_width(c);
            if (!tw) continue;
            items[ni].node = c;
            items[ni].w = tw + 12;
            items[ni].h = lay_line_height(c->st.scale ? c->st.scale : 2);
            ni++;
            continue;
        }
        if (c->type != NODE_ELEM) continue;
        if (dom_is_skip_render(c) || c->st.display == 2) continue;
        BStyle *cs = &c->st;
        UINT32 cw;
        if (cs->has_w) cw = cs->w_pct ? avail * cs->box_w / 100 : cs->box_w;
        else cw = flex_text_width(c) + cs->pad_left + cs->pad_right + 16;
        if (cw < 24) cw = 24;
        if (cw > avail) cw = avail;
        UINT32 sc = cs->scale ? cs->scale : 2;
        UINT32 ch = cs->has_h ? (cs->h_pct ? 80 : cs->box_h) : lay_line_height(sc) + cs->pad_top + cs->pad_bottom;
        if (ch < lay_line_height(sc)) ch = lay_line_height(sc);
        items[ni].node = c;
        items[ni].w = cw;
        items[ni].h = ch;
        ni++;
    }
    if (!ni) { lay_blank_line(lw, ctx); return; }

    UINT32 fixed = 0, maxh = 0;
    for (int i = 0; i < ni; i++) { fixed += items[i].w; if (items[i].h > maxh) maxh = items[i].h; }
    UINT32 gap = st->gap;
    UINT32 total = fixed + gap * (UINT32)(ni > 1 ? ni - 1 : 0);
    UINT32 start = 0, extra = 0;
    if (st->justify == 1) { if (total < avail) start = (avail - total) / 2; }
    else if (st->justify == 2) { if (total < avail) start = avail - total; }
    else if (st->justify == 3 && ni > 1 && fixed < avail) extra = (avail - fixed) / (UINT32)(ni - 1) - gap;
    else if (st->justify == 4 && fixed < avail) {
        UINT32 sp = (avail - fixed) / (UINT32)(ni * 2);
        start = sp; extra = sp * 2 - gap;
    }

    lay_flush(lw);
    lay_open_line(lw, ctx, st);
    if (lw->cur < 0) return;
    BR_LINE *L = &lw->lines[lw->cur];
    L->forced_h = (UINT16)(maxh + st->pad_top + st->pad_bottom + 4);
    L->lh = L->forced_h;
    UINT32 sc0 = st->scale ? st->scale : 2;
    UINT32 th0 = lay_line_height(sc0);
    L->text_yoff = (UINT16)(st->pad_top + (st->align_items == 1 && maxh > th0 ? (maxh - th0) / 2 : 2));
    UINT32 x = start;
    for (int i = 0; i < ni; i++) {
        BNode *child = items[i].node;
        BStyle *cs = (child->type == NODE_ELEM) ? &child->st : &child->st;
        UINT32 by = 0;
        if (st->align_items == 1 && maxh > items[i].h) by = (maxh - items[i].h) / 2;
        if (child->type == NODE_ELEM) {
            if (brow_box_n < BROW_MAX_BOXES) {
                BROW_BOX *bx = &brow_boxes[brow_box_n++];
                b_zero(bx, sizeof *bx);
                bx->line = lw->cur;
                bx->node = child;
                bx->x = x;
                bx->yoff = by + st->pad_top;
                bx->w = items[i].w;
                bx->h = items[i].h;
                bx->has_bg = cs->has_bg;
                bx->bg = cs->bg;
                bx->has_border = cs->has_border;
                bx->border = cs->border_color;
                if (cs->has_border && cs->border_w) {
                    UINT32 bw = cs->border_w;
                    if (bx->w > 2 * bw) { bx->x += bw; bx->w -= 2 * bw; }
                    if (bx->h > 2 * bw) { bx->yoff += bw; bx->h -= 2 * bw; }
                }
            }
        }
        L = &lw->lines[lw->cur];
        UINT32 padl = cs->pad_left + 6;
        if (child->type == NODE_ELEM && cs->has_border) padl += cs->border_w;
        if (padl + 12 > items[i].w) padl = 4;
        lw->line_w = x + padl;
        flex_emit_node(lw, child, x + items[i].w - 4);
        x += items[i].w + gap + extra;
        lw->line_w = x;
    }
    L = &lw->lines[lw->cur];
    L->forced_h = (UINT16)(maxh + 4);
    if (L->forced_h > L->lh) L->lh = L->forced_h;
    lw->cur = -1;
    lw->pending_space = 0;
    lw->line_w = 0;
}

static void layout_node(LAY *lw, BCTX *ctx, BNode *n)
{
    if (!n) return;
    if (n->type == NODE_TEXT) {
        BStyle *st = &n->st;
        BNode *src = n->parent ? n->parent : 0;

        if (!st->scale) { st->scale = 2; st->has_color = 1; st->color = fb_rgb(20, 24, 40); }
        for (UINT32 i = 0; i < n->text_len; i++) lay_emit_char(lw, ctx, st, src, n->text[i]);
        return;
    }
    if (n->type != NODE_ELEM) {
        for (BNode *c = n->first; c; c = c->next) layout_node(lw, ctx, c);
        return;
    }
    if (dom_is_skip_render(n)) return;
    BStyle *st = &n->st;

    if (!st->scale) { st->scale = 2; st->has_color = 1; st->color = fb_rgb(20, 24, 40); }
    if (st->display == 2) return;
    if (st->pos >= 2) {
        if (brow_abs_n < BROW_MAX_ABS) {
            BROW_ABS *ab = &brow_abs[brow_abs_n++];
            ab->node = n;
            ab->has_base = 0;
            ab->base_x = 0;
            ab->base_line = 0;
            if (st->pos == 2) {
                BNode *p = n->parent;
                while (p && p->type == NODE_ELEM && p->st.pos == 0) p = p->parent;
                if (p && p->type == NODE_ELEM && p->lay_valid) {
                    ab->has_base = 1;
                    ab->base_x = p->lay_box_x;
                    ab->base_line = p->lay_line;
                }
            }
        }
        return;
    }

    const char *t = n->tag;

    if (b_streq(t, "br")) { lay_flush(lw); return; }

    if (st->display == 1) {
        lay_flush(lw);
        int lay_start = lw->n;
        UINT32 parent_w = lw->maxw > ctx->pad_left + ctx->pad_right
                          ? lw->maxw - ctx->pad_left - ctx->pad_right : 16;
        UINT32 ml = st->margin_left, mr = st->margin_right;
        if (ml > parent_w) ml = 0;
        if (mr > parent_w) mr = 0;
        UINT32 box_w;
        if (st->has_w) {
            UINT32 raw = st->w_pct ? parent_w * st->box_w / 100 : st->box_w;
            box_w = raw;
            if (box_w > parent_w - ml - mr) box_w = parent_w > ml + mr ? parent_w - ml - mr : 16;
            if (box_w < 8) box_w = 8;
        } else {
            box_w = parent_w > ml + mr ? parent_w - ml - mr : 16;
        }
        if (st->mx_auto) {
            UINT32 avail = parent_w > ml + mr ? parent_w - ml - mr : 0;
            if (box_w < avail) { UINT32 in = (avail - box_w) / 2; ml += in; mr += in; }
        }
        UINT32 box_x = ctx->pad_left + ml;
        if (st->pos == 1 && (st->has_x || st->rel_x)) {
            INT32 off = st->rel_x;
            if (st->has_x && !st->rel_x) off = st->x_pct ? (INT32)(lw->maxw * st->pos_x / 100) : (INT32)st->pos_x;
            if (st->x_right && !st->rel_x) off = -off;
            if (off > 0) box_x += (UINT32)off;
            else if (-off < (INT32)box_x) box_x -= (UINT32)(-off);
            else box_x = 0;
        }
        if (st->pos == 1 && (st->has_y || st->rel_y)) {
            INT32 off = st->rel_y;
            if (st->has_y && !st->rel_y) off = st->y_pct ? (INT32)(lw->maxw * st->pos_y / 100) : (INT32)st->pos_y;
            if (st->y_bottom && !st->rel_y) off = -off;
            if (off > 0) lw->pending_margin += (UINT32)off;
            else if (-off < (INT32)lw->pending_margin) lw->pending_margin -= (UINT32)(-off);
            else lw->pending_margin = 0;
        }
        if (st->margin_top > lw->pending_margin) lw->pending_margin = st->margin_top;
        BCTX cc = *ctx;
        cc.align = st->align;
        cc.pad_left = box_x + st->pad_left;
        UINT32 right_edge = box_x + box_w;
        UINT32 right_inset = lw->maxw > right_edge ? lw->maxw - right_edge : 0;
        cc.pad_right = right_inset + st->pad_right;
        cc.box_x = box_x;
        cc.box_w = box_w;
        cc.pre = (UINT8)(st->pre || ctx->pre);
        n->lay_line = lw->n;
        n->lay_box_x = box_x;
        n->lay_valid = 1;
        if (st->has_bg) { cc.has_bg = 1; cc.bg = st->bg; }
        cc.has_border = st->has_border;
        cc.border_color = st->border_color;
        cc.border_w = st->border_w;
        if (st->flex && !st->flex_col) {
            n->lay_line = lw->n;
            n->lay_box_x = box_x;
            n->lay_valid = 1;
            layout_flex_row(lw, &cc, n, st);
            if (st->margin_bottom > lw->pending_margin) lw->pending_margin = st->margin_bottom;
            return;
        }
        if (st->pad_top) {
            lay_open_line(lw, &cc, st);
            if (lw->cur >= 0) {
                BR_LINE *tp = &lw->lines[lw->cur];
                UINT32 ph = st->pad_top;
                if (ph < 2) ph = 2;
                tp->forced_h = (UINT16)ph;
                tp->lh = (UINT16)ph;
                tp->w = 0;
            }
            lay_flush(lw);
        }

        if (b_streq(t, "hr")) {
            BStyle hs = *st;

            hs.color = fb_rgb(90, 96, 112);
            hs.has_color = 1;
            hs.scale = 1;
            lay_open_line(lw, &cc, &hs);
            if (lw->cur >= 0) {
                UINT32 nchars = lw->maxw / (6u * hs.scale);

                if (nchars > 200) nchars = 200;
                for (UINT32 k = 0; k < nchars; k++) lay_raw_char(lw, &cc, &hs, n, '-');
            }
            lay_flush(lw);
        } else if (b_streq(t, "img")) {
            if (!layout_img_node(lw, &cc, n, st)) {
                const char *alt = dom_attr_val(n, "alt");

                lay_emit_str(lw, &cc, st, n, "[img");
                if (alt && *alt) { lay_emit_str(lw, &cc, st, n, ": "); lay_emit_str(lw, &cc, st, n, alt); }
                lay_emit_str(lw, &cc, st, n, "]");
                lay_flush(lw);
            }
        } else if (b_streq(t, "li")) {
            int idx = 1;

            for (BNode *sib = n->parent ? n->parent->first : 0; sib && sib != n; sib = sib->next) {
                if (dom_is_tag(sib, "li")) idx++;
            }
            lay_open_line(lw, &cc, st);
            char num[16];

            if (n->parent && dom_is_tag(n->parent, "ol")) {
                js_num_str(idx, num);
                lay_emit_str(lw, &cc, st, n, num);
                lay_emit_str(lw, &cc, st, n, ". ");
            } else {
                lay_emit_str(lw, &cc, st, n, "- ");
            }
            layout_children(lw, &cc, n);
            lay_flush(lw);
        } else {
            int before = lw->n;
            layout_children(lw, &cc, n);
            lay_flush(lw);
            if (lw->n == before && (st->has_h || st->has_bg)) {
                lay_open_line(lw, &cc, st);
                if (lw->cur >= 0) {
                    BR_LINE *el = &lw->lines[lw->cur];
                    UINT32 hh = st->has_h ? (st->h_pct ? 40 : st->box_h) : lay_line_height(st->scale ? st->scale : 2);
                    if (hh < 4) hh = 4;
                    if (hh > 1200) hh = 1200;
                    el->forced_h = (UINT16)hh;
                    el->lh = (UINT16)hh;
                    el->w = 0;
                }
                lay_flush(lw);
            }
        }
        if (st->has_h && lay_start < lw->n) {
            UINT32 want_h = st->h_pct ? 40 : st->box_h;
            UINT32 got_h = 0;
            for (int li = lay_start; li < lw->n; li++) got_h += lw->lines[li].pre_px + lw->lines[li].lh;
            if (want_h > got_h) {
                UINT32 add = want_h - got_h;
                if (lw->lines[lay_start].forced_h + add > 2000) add = 2000 > lw->lines[lay_start].forced_h ? 2000 - lw->lines[lay_start].forced_h : 0;
                lw->lines[lay_start].forced_h = (UINT16)(lw->lines[lay_start].forced_h + add);
                lw->lines[lay_start].lh = (UINT16)(lw->lines[lay_start].lh + add);
            }
        }
        if (st->pad_bottom) {
            lay_open_line(lw, &cc, st);
            if (lw->cur >= 0) {
                BR_LINE *bp = &lw->lines[lw->cur];
                UINT32 ph = st->pad_bottom;
                if (ph < 2) ph = 2;
                bp->forced_h = (UINT16)ph;
                bp->lh = (UINT16)ph;
                bp->w = 0;
            }
            lay_flush(lw);
        }
        if (st->margin_bottom > lw->pending_margin) lw->pending_margin = st->margin_bottom;
        return;
    }

    /* inline elements */
    if (st->inline_block) {
        lay_open_line(lw, ctx, st);
        if (lw->cur >= 0) {
            int line0 = lw->cur;
            BR_LINE *L0 = &lw->lines[line0];
            UINT32 sx = lw->line_w;
            lw->line_w += st->margin_left + st->pad_left;
            layout_children(lw, ctx, n);
            lw->line_w += st->pad_right + st->margin_right;
            if (lw->cur == line0 && brow_box_n < BROW_MAX_BOXES) {
                L0 = &lw->lines[line0];
                UINT32 x0 = sx;
                UINT32 x1 = lw->line_w;
                UINT32 pctw = st->has_w && st->w_pct ? (lw->maxw * st->box_w / 100) : 0;
                UINT32 bw = st->has_w ? (st->w_pct ? pctw : st->box_w) : (x1 > x0 ? x1 - x0 : 0);
                if (bw > 0) {
                    BROW_BOX *bx = &brow_boxes[brow_box_n++];
                    b_zero(bx, sizeof *bx);
                    bx->line = line0;
                    bx->node = n;
                    bx->x = x0;
                    bx->w = bw;
                    UINT32 bh = st->has_h && !st->h_pct ? st->box_h : L0->lh;
                    if (bh < 8) bh = 8;
                    bx->h = bh;
                    if (L0->forced_h < bh) { L0->forced_h = (UINT16)bh; if (L0->lh < bh) L0->lh = (UINT16)bh; }
                    bx->has_bg = st->has_bg; bx->bg = st->bg;
                    bx->has_border = st->has_border; bx->border = st->border_color;
                }
            }
        }
        return;
    }
    if (b_streq(t, "img")) {
        if (!layout_img_node(lw, ctx, n, st)) {
            const char *alt = dom_attr_val(n, "alt");

            lay_emit_str(lw, ctx, st, n, "[img");
            if (alt && *alt) { lay_emit_str(lw, ctx, st, n, ": "); lay_emit_str(lw, ctx, st, n, alt); }
            lay_emit_str(lw, ctx, st, n, "]");
        }
        return;
    }
    if (b_streq(t, "input")) {
        const char *ty = dom_attr_val(n, "type");

        if (ty && b_strieq_n(ty, "hidden", 6)) return;
        if (ty && b_strieq_n(ty, "checkbox", 8)) {
            lay_emit_str(lw, ctx, st, n, (n->checked || dom_attr(n, "checked")) ? "[x]" : "[ ]");
            return;
        }
        const char *val = n->has_input_val ? n->input_val : dom_attr_val(n, "value");
        const char *ph = dom_attr_val(n, "placeholder");

        if (ty && (b_strieq_n(ty, "submit", 6) || b_strieq_n(ty, "button", 6))) {
            layout_emit_button(lw, ctx, st, n, val && *val ? val : (ty[0] == 's' ? "Submit" : "Button"));
            return;
        }
        lay_emit_str(lw, ctx, st, n, "[");
        if (val && *val) lay_emit_str(lw, ctx, st, n, val);
        else if (ph && *ph) lay_emit_str(lw, ctx, st, n, ph);
        lay_emit_str(lw, ctx, st, n, "]");
        return;
    }
    if (b_streq(t, "textarea")) {
        const char *val = n->has_input_val ? n->input_val : dom_text_content(n);

        lay_emit_str(lw, ctx, st, n, "[");
        if (val) lay_emit_str(lw, ctx, st, n, val);
        lay_emit_str(lw, ctx, st, n, "]");
        return;
    }
    if (b_streq(t, "select")) {
        BNode *pick = 0;

        for (BNode *c = n->first; c; c = c->next) {
            if (dom_is_tag(c, "option")) {
                if (dom_attr(c, "selected")) { pick = c; break; }
                if (!pick) pick = c;
            }
        }
        lay_emit_str(lw, ctx, st, n, "[");
        if (pick) { char *txt = dom_text_content(pick); if (txt) lay_emit_str(lw, ctx, st, n, txt); }
        lay_emit_str(lw, ctx, st, n, "]");
        return;
    }
    if (b_streq(t, "button")) {
        char *txt = dom_text_content(n);
        char buf[96];
        int k = 0;
        if (txt) while (txt[k] && k < (int)sizeof buf - 1) { buf[k] = txt[k]; k++; }
        buf[k] = 0;
        lay_open_line(lw, ctx, st);
        lw->line_w += st->margin_left + st->pad_left;
        layout_emit_button(lw, ctx, st, n, k ? buf : "Button");
        lw->line_w += st->pad_right + st->margin_right;
        return;
    }
    if (b_streq(t, "td") || b_streq(t, "th")) {
        if (n->parent && n->parent->first != n) {
            BStyle sep = *st;

            sep.color = fb_rgb(140, 148, 168);
            sep.has_color = 1; sep.bold = 0; sep.underline = 0;
            sep.scale = st->scale > 1 ? (UINT8)(st->scale - 1) : 1;
            lay_emit_str(lw, ctx, &sep, n, " | ");
        }
        layout_children(lw, ctx, n);
        return;
    }
    if (st->margin_left || st->pad_left) lay_open_line(lw, ctx, st);
    lw->line_w += st->margin_left + st->pad_left;
    layout_children(lw, ctx, n);
    lw->line_w += st->pad_right + st->margin_right;
}

static void layout_children(LAY *lw, BCTX *ctx, BNode *parent)
{
    for (BNode *c = parent ? parent->first : 0; c; c = c->next) {
        if (lw->n >= lw->cap) break;
        layout_node(lw, ctx, c);
    }
}

static void layout_doc(void)
{
    UINT32 vw, vh, vx, vy;

    if (!brow_lines) return;
    browser_view(&vx, &vy, &vw, &vh);
    lay_reset(&brow_lw, vw > 32 ? vw - 28 : 32);
    brow_img_draw_n = 0;
    brow_btn_n = 0;
    brow_box_n = 0;
    brow_abs_n = 0;
    brow_page_bg = fb_rgb(240, 242, 248);

    if (!brow_doc) { brow_nlines = 0; return; }
    BNode *html = 0, *body = 0;

    for (BNode *c = brow_doc->first; c; c = c->next) {
        if (dom_is_tag(c, "html")) { html = c; break; }
    }
    if (html) {
        for (BNode *c = html->first; c; c = c->next) if (dom_is_tag(c, "body")) { body = c; break; }
    }
    if (html && html->st.has_bg) brow_page_bg = html->st.bg;
    if (body && body->st.has_bg) brow_page_bg = body->st.bg;

    BCTX ctx;

    b_zero(&ctx, sizeof ctx);
    BNode *root = body ? body : (html ? html : brow_doc);

    if (root->st.has_bg) { ctx.has_bg = 1; ctx.bg = root->st.bg; }
    ctx.align = root->st.align;
    UINT32 root_ml = root->st.margin_left, root_mr = root->st.margin_right;
    if (root_ml + 16 > brow_lw.maxw) root_ml = 0;
    if (root_mr + 16 > brow_lw.maxw) root_mr = 0;
    ctx.pad_left = root_ml + root->st.pad_left;
    ctx.pad_right = root_mr + root->st.pad_right;
    ctx.box_x = root_ml;
    ctx.box_w = brow_lw.maxw > root_ml + root_mr ? brow_lw.maxw - root_ml - root_mr : brow_lw.maxw;
    ctx.pre = root->st.pre;
    if (root->st.display == 1 && root->st.margin_top > brow_lw.pending_margin)
        brow_lw.pending_margin = root->st.margin_top;
    layout_children(&brow_lw, &ctx, root);
    lay_flush(&brow_lw);
    brow_nlines = brow_lw.n;
    if (brow_nlines == 0) {
        BStyle st;

        b_zero(&st, sizeof st);
        st.scale = 2; st.has_color = 1; st.color = fb_rgb(90, 96, 112);
        lay_open_line(&brow_lw, &ctx, &st);
        lay_emit_str(&brow_lw, &ctx, &st, 0, "(EMPTY PAGE)");
        lay_flush(&brow_lw);
        brow_nlines = brow_lw.n;
    }
    if (brow_nlines > BROW_MAX_LINES) brow_nlines = BROW_MAX_LINES;
}

/* ---- message pages (loading / errors) ---- */

static void msg_layout(void)
{
    UINT32 vx, vy, vw, vh;

    browser_view(&vx, &vy, &vw, &vh);
    lay_reset(&brow_lw, vw > 32 ? vw - 28 : 32);
    brow_page_bg = fb_rgb(240, 242, 248);
    BCTX ctx;

    b_zero(&ctx, sizeof ctx);
    ctx.box_w = brow_lw.maxw;
    BStyle t, b, h;

    b_zero(&t, sizeof t);
    t.scale = 4; t.bold = 1; t.has_color = 1; t.color = fb_rgb(12, 44, 110);
    lay_emit_str(&brow_lw, &ctx, &t, 0, brow_msg_title);
    lay_flush(&brow_lw);
    lay_blank_line(&brow_lw, &ctx);
    b_zero(&b, sizeof b);
    b.scale = 2; b.has_color = 1; b.color = fb_rgb(20, 24, 40);
    if (brow_msg_body[0]) {
        lay_emit_str(&brow_lw, &ctx, &b, 0, brow_msg_body);
        lay_flush(&brow_lw);
    }
    lay_blank_line(&brow_lw, &ctx);
    b_zero(&h, sizeof h);
    h.scale = 2; h.has_color = 1; h.color = fb_rgb(90, 96, 112);
    lay_emit_str(&brow_lw, &ctx, &h, 0, "HTML + CSS + JS SUPPORTED - HTTP:// AND HTTPS:// (TLS 1.3, NO CERT VALIDATION YET).");
    lay_flush(&brow_lw);
    brow_nlines = brow_lw.n;
    if (brow_nlines > BROW_MAX_LINES) brow_nlines = BROW_MAX_LINES;
}

static void browser_show_message(const char *title, const char *body)
{
    if (!brow_lines) return;
    int i = 0;

    for (; title && title[i] && i < (int)sizeof brow_msg_title - 1; i++) brow_msg_title[i] = title[i];
    brow_msg_title[i] = 0;
    i = 0;
    for (; body && body[i] && i < (int)sizeof brow_msg_body - 1; i++) brow_msg_body[i] = body[i];
    brow_msg_body[i] = 0;
    brow_scroll = 0;
    brow_has_html = 0;
    brow_doc = 0;
    msg_layout();
}

/* ---- stylesheets and scripts from the DOM ---- */

static void url_resolve(const char *base, const char *href, char *out, UINT32 cap)
{
    if (!href || !*href) { out[0] = 0; return; }
    while (*href == ' ' || *href == '\t') href++;
    if (b_strieq_n(href, "http://", 7) || b_strieq_n(href, "https://", 8)) {
        int n = 0;

        while (href[n] && n < (int)cap - 1) { out[n] = href[n]; n++; }
        out[n] = 0;
        return;
    }
    const char *p = base;
    const char *auth_end = 0;
    const char *scheme = "http:";

    if (p && b_strieq_n(p, "https://", 8)) {
        p += 8; scheme = "https:"; auth_end = p;
        while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') auth_end++;
    } else if (p && b_strieq_n(p, "http://", 7)) {
        p += 7; auth_end = p;
        while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') auth_end++;
    }
    if (href[0] == '/' && href[1] == '/') {
        int n = 0;
        while (*scheme && n < (int)cap - 1) out[n++] = *scheme++;
        for (int i = 0; href[i] && n < (int)cap - 1; i++) out[n++] = href[i];
        out[n] = 0;
        return;
    }
    if (href[0] == '/' && href[1] != '/') {
        int n = 0;
        const char *pre = scheme;
        const char *sbase = base;
        if (b_strieq_n(sbase, "https://", 8)) sbase += 8;
        else if (b_strieq_n(sbase, "http://", 7)) sbase += 7;
        else sbase = "";
        while (*pre && n < (int)cap - 1) out[n++] = *pre++;
        while (*pre == 0 && 0) {}
        out[n++] = '/'; out[n++] = '/';
        if (n > (int)cap - 1) n = (int)cap - 1;
        for (const char *q = sbase; q < auth_end && n < (int)cap - 1; q++) out[n++] = *q;
        for (int i = 0; href[i] && n < (int)cap - 1; i++) out[n++] = href[i];
        out[n] = 0;
        return;
    }
    int cut = 0;
    const char *last_slash = 0;

    for (const char *q = base; q && *q && *q != '?' && *q != '#'; q++) {
        if (*q == '/') last_slash = q;
    }
    if (last_slash) cut = (int)(last_slash - base) + 1;
    int n = 0;

    while (n < cut && base[n] && n < (int)cap - 1) { out[n] = base[n]; n++; }
    if (href[0] == '.' && href[1] == '/') href += 2;
    for (int i = 0; href[i] && n < (int)cap - 1; i++) out[n++] = href[i];
    out[n] = 0;
}

static void brow_parse_css_tree(BNode *n)
{
    for (BNode *c = n ? n->first : 0; c; c = c->next) {
        if (c->type != NODE_ELEM) continue;
        if (dom_is_tag(c, "style")) {
            char *css = dom_text_content(c);

            if (css && *css) css_parse_sheet(css, b_strlen(css));
        } else if (dom_is_tag(c, "link")) {
            const char *rel = dom_attr_val(c, "rel");
            const char *href = dom_attr_val(c, "href");

            if (href && css_has_word(rel, "stylesheet") && brow_ext_css_count < 6) {
                char rurl[BROW_URL_MAX + 64];

                url_resolve(brow_url, href, rurl, sizeof rurl);
                if ((b_strieq_n(rurl, "http://", 7) || b_strieq_n(rurl, "https://", 8)) && brow_css_buf) {
                    UINT32 got = 0;
                    int status = 0;
                    char final[BROW_URL_MAX];

                    brow_ext_css_count++;
                    int rc = net_http_fetch(rurl, brow_css_buf, BROW_HTML_CAP, &got, &status, final, (int)sizeof final);

                    slog("[browser] css ");
                    slog(rurl);
                    slog(" -> ");
                    slog_dec(rc < 0 ? 0 : (UINT64)status);
                    slog(", ");
                    slog_dec(got);
                    slog(" bytes\n");
                    if (rc == 0 && got) css_parse_sheet((const char *)brow_css_buf, got);
                }
            }
        }
        brow_parse_css_tree(c);
    }
}

static int script_should_run(BNode *s)
{
    const char *ty = dom_attr_val(s, "type");

    if (!ty || !*ty) return 1;
    if (css_has_word(ty, "javascript") || css_has_word(ty, "ecmascript")) return 1;
    if (b_strieq_n(ty, "module", 6)) return 1;
    return 0;
}

static void brow_run_scripts_tree(BNode *n)
{
    for (BNode *c = n ? n->first : 0; c; c = c->next) {
        if (c->type != NODE_ELEM) continue;
        if (dom_is_tag(c, "script")) {
            if (!script_should_run(c)) continue;
            const char *src = dom_attr_val(c, "src");

            if (src && *src && brow_ext_js_count < 6) {
                char rurl[BROW_URL_MAX + 64];

                url_resolve(brow_url, src, rurl, sizeof rurl);
                if ((b_strieq_n(rurl, "http://", 7) || b_strieq_n(rurl, "https://", 8)) && brow_js_buf) {
                    UINT32 got = 0;
                    int status = 0;
                    char final[BROW_URL_MAX];

                    brow_ext_js_count++;
                    int rc = net_http_fetch(rurl, brow_js_buf, BROW_HTML_CAP, &got, &status, final, (int)sizeof final);

                    slog("[browser] script ");
                    slog(rurl);
                    slog(" -> ");
                    slog_dec(rc < 0 ? 0 : (UINT64)status);
                    slog(", ");
                    slog_dec(got);
                    slog(" bytes\n");
                    if (rc == 0 && got) js_run_script((const char *)brow_js_buf, got);
                }
            } else {
                char *code = dom_text_content(c);

                if (code && *code) {
                    slog("[browser] script inline ");
                    slog_dec(b_strlen(code));
                    slog(" bytes\n");
                    js_run_script(code, b_strlen(code));
                }
            }
        } else {
            brow_run_scripts_tree(c);
        }
    }
}

static void brow_rerender_dom(void)
{
    if (!brow_has_html || !brow_doc) return;
    css_compute_all(brow_doc);
    int keep = brow_scroll;

    layout_doc();
    brow_scroll = keep;
    int maxs = browser_max_scroll();

    if (brow_scroll > maxs) brow_scroll = maxs;
    if (brow_scroll < 0) brow_scroll = 0;
    brow_repaint = 1;
}

/* ---- scrolling / drawing ---- */

static int browser_max_scroll(void)
{
    UINT32 vw, vh, x, y, acc = 0;
    int i;

    browser_view(&x, &y, &vw, &vh);
    for (i = brow_nlines - 1; i >= 0; i--) {
        UINT32 lh = (UINT32)brow_lines[i].pre_px + brow_lines[i].lh;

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
    v = brow_scroll - delta * 3;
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

static void bdraw_glyph(char c, UINT32 x, UINT32 y, UINT32 scale, UINT32 color, UINT32 flags)
{
    int gi = glyph_index(c);
    UINT32 *base = (UINT32 *)(UINTN)bi->fb_base;
    UINT32 stride = bi->fb_stride;
    int cx0 = gfx_clip_on ? gfx_clip_x0 : 0;
    int cy0 = gfx_clip_on ? gfx_clip_y0 : 0;
    int cx1 = gfx_clip_on ? gfx_clip_x1 : (int)bi->fb_width;
    int cy1 = gfx_clip_on ? gfx_clip_y1 : (int)bi->fb_height;

    if (gi < 0 || gi >= GLYPH_COUNT) gi = 36;
    if ((int)x >= cx1 || (int)y >= cy1 || (int)(x + 6 * scale) <= cx0 ||
        (int)(y + 9 * scale) <= cy0)
        return;
    int bold = (flags & 1) != 0;
    int italic = (flags & 2) != 0;

    for (int col = 0; col < 5; col++) {
        UINT8 bits = FONT[gi][col];

        for (int row = 0; row < 8; row++) {
            if (row < 7) {
                if (!(bits & (1u << row))) continue;
            } else {
                if (!((gi >= 55 && gi < 81) && (FONT_DESC[gi - 55][col] & 1))) continue;
            }
            UINT32 dx = italic ? (UINT32)(((7 - row) * scale) / 4) : 0;

            for (UINT32 sy = 0; sy < scale; sy++) {
                UINT32 py = y + (UINT32)row * scale + sy;

                if ((int)py < cy0 || (int)py >= cy1) continue;
                for (UINT32 sx = 0; sx < scale + (bold ? 1u : 0u); sx++) {
                    UINT32 px = x + (UINT32)col * scale + sx + dx;

                    if ((int)px >= cx0 && (int)px < cx1) base[(UINT64)py * stride + px] = color;
                }
            }
        }
    }
    if (flags & 4) {
        UINT32 py = y + 8 * scale + 1;

        if ((int)py >= cy0 && (int)py < cy1) {
            for (UINT32 px = x; px < x + 5 * scale; px++) {
                if ((int)px >= cx0 && (int)px < cx1) base[(UINT64)py * stride + px] = color;
            }
        }
    }
    fb_dirty = 1;
}

static void browser_draw_window(void)
{
    UINT32 bx, by, bw, bh, vx, vy, vw, vh;
    UINT32 sx = cur_x, sy = cur_y, sc = text_color, ss = text_scale;

    browser_rect(&bx, &by, &bw, &bh);
    browser_view(&vx, &vy, &vw, &vh);
    wm_draw_frame(APP_BROWSER, "Browser", fb_rgb(0, 190, 255));

    /* address bar */
    fb_rect(bx + 12, by + 44, bw - 24, 26, fb_rgb(14, 16, 34));
    fb_rect(bx + 12, by + 44, bw - 24, 2, fb_rgb(60, 70, 120));
    fb_rect(bx + 12, by + 68, bw - 24, 2, fb_rgb(60, 70, 120));
    {
        UINT32 ax = bx + 22, ay = by + 51;
        UINT32 maxc = (bw - 44) / 12;
        int n = brow_edit_len;

        if ((UINT32)n > maxc) n = (int)maxc;
        if (brow_edit[0] == 0) {
            const char *hint = "Type URL and press Enter";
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
            if (n < (int)maxc && ((ticks / 50) & 1) && brow_focus_input == 0)
                fb_rect(ax + (UINT32)n * 12, ay, 8, 14, fb_rgb(0, 190, 255));
        }
    }

    /* page viewport */
    fb_rect(vx, vy, vw, vh, brow_page_bg);
    {
        UINT32 y = vy + 4;

        for (int i = brow_scroll; i < brow_nlines; i++) {
            BR_LINE *L = &brow_lines[i];
            UINT32 ty;

            y += L->pre_px;
            ty = y;
            if (y + L->lh > vy + vh) break;
            if (L->has_line_bg) {
                UINT32 lgx = vx + 6 + L->box_x;
                UINT32 lgw = L->box_w ? L->box_w : (vw > 20 ? vw - 18 : 1);
                if (lgx < vx) { lgw = lgw > vx - lgx ? lgw - (vx - lgx) : 0; lgx = vx; }
                if (lgx + lgw > vx + vw - 4) lgw = (vx + vw - 4) > lgx ? (vx + vw - 4) - lgx : 0;
                if (lgw) fb_rect(lgx, ty, lgw, L->lh, L->line_bg);
            }
            if (L->has_border && L->box_w) {
                UINT32 bw = L->border_w ? L->border_w : 1;
                UINT32 bgx = vx + 6 + L->box_x;
                UINT32 bgw = L->box_w;
                if (bgx + bgw > vx + vw - 4) bgw = (vx + vw - 4) > bgx ? (vx + vw - 4) - bgx : 0;
                if (bgw) {
                    fb_rect(bgx, ty, bgw, bw, L->border_color);
                    fb_rect(bgx, ty + L->lh - bw, bgw, bw, L->border_color);
                    fb_rect(bgx, ty, bw, L->lh, L->border_color);
                    fb_rect(bgx + bgw - bw, ty, bw, L->lh, L->border_color);
                }
            }
            UINT32 avail = (vw > (UINT32)(16 + L->pad_left + L->pad_right + 10))
                           ? vw - 16 - L->pad_left - L->pad_right - 10 : 16;
            UINT32 x = vx + 6 + L->pad_left;

            if (L->align == 1 && L->w < avail) x += (avail - L->w) / 2;
            else if (L->align == 2 && L->w < avail) x += avail - L->w;
            for (int bi2 = 0; bi2 < brow_box_n; bi2++) {
                BROW_BOX *bb = &brow_boxes[bi2];
                if (bb->line != i) continue;
                UINT32 bbx = x + bb->x;
                UINT32 bby = ty + bb->yoff;
                if ((int)bby < (int)vy || (int)bby >= (int)(vy + vh)) continue;
                if (bb->has_bg)
                    fb_rect(bbx, bby, bb->w, bb->h, bb->bg);
                if (bb->has_border) {
                    UINT32 bc = bb->border ? bb->border : fb_rgb(120, 130, 150);
                    fb_rect(bbx, bby, bb->w, 1, bc);
                    fb_rect(bbx, bby + bb->h - 1, bb->w, 1, bc);
                    fb_rect(bbx, bby, 1, bb->h, bc);
                    fb_rect(bbx + bb->w - 1, bby, 1, bb->h, bc);
                }
            }
            for (int di = 0; di < brow_img_draw_n; di++) {
                BROW_IMGDRAW *d = &brow_img_draws[di];
                if (d->line != i) continue;
                UINT32 ix = x, iy = ty;
                UINT32 *base = (UINT32 *)(UINTN)bi->fb_base;
                UINT32 stride = bi->fb_stride;
                UINT32 cx0 = vx, cy0 = vy, cx1 = vx + vw, cy1 = vy + vh;

                if (gfx_clip_on) {
                    if (gfx_clip_x0 > (int)cx0) cx0 = (UINT32)gfx_clip_x0;
                    if (gfx_clip_y0 > (int)cy0) cy0 = (UINT32)gfx_clip_y0;
                    if (gfx_clip_x1 < (int)cx1) cx1 = (UINT32)gfx_clip_x1;
                    if (gfx_clip_y1 < (int)cy1) cy1 = (UINT32)gfx_clip_y1;
                }
                for (UINT32 dy = 0; dy < d->h; dy++) {
                    UINT32 py = iy + dy;
                    if ((int)py < (int)cy0 || py >= cy1) continue;
                    UINT32 sy = (UINT32)((UINT64)dy * d->img->h / d->h);
                    for (UINT32 dx = 0; dx < d->w; dx++) {
                        UINT32 px = ix + dx;
                        if ((int)px < (int)cx0 || px >= cx1) continue;
                        UINT32 sx = (UINT32)((UINT64)dx * d->img->w / d->w);
                        UINT8 *p = d->img->px + ((UINT64)sy * d->img->w + sx) * 4;
                        UINT8 a = p[3];
                        if (a == 255) {
                            base[(UINT64)py * stride + px] = fb_rgb(p[0], p[1], p[2]);
                        } else if (a) {
                            UINT32 old = base[(UINT64)py * stride + px];
                            UINT32 r = (p[0] * a + ((old >> 16) & 255) * (255 - a)) / 255;
                            UINT32 g = (p[1] * a + ((old >> 8) & 255) * (255 - a)) / 255;
                            UINT32 b = (p[2] * a + (old & 255) * (255 - a)) / 255;
                            base[(UINT64)py * stride + px] = fb_rgb((UINT8)r, (UINT8)g, (UINT8)b);
                        }
                    }
                }
                fb_dirty = 1;
            }
            UINT32 bx0 = vx + 6 + L->pad_left;
            if (L->align == 1 && L->w < avail) bx0 += (avail - L->w) / 2;
            else if (L->align == 2 && L->w < avail) bx0 += avail - L->w;
            for (int bi = 0; bi < brow_btn_n; bi++) {
                BROW_BTN *b = &brow_btns[bi];
                if (b->line != i) continue;
                UINT32 wx = bx0, ww = 0;
                if (b->start < (int)L->len) wx += L->cx[b->start];
                for (int k = b->start; k < b->end && k < (int)L->len; k++) ww += 6u * L->scale[k];
                if (ww < 16) ww = 16;
                UINT32 bh = (UINT32)L->lh - 2;
                UINT32 bgc = b->node->st.has_bg ? b->node->st.bg : fb_rgb(60, 72, 108);
                UINT32 bdc = fb_rgb(150, 190, 255);
                fb_rect(wx, ty - 1, ww, bh, bgc);
                fb_rect(wx, ty - 1, ww, 1, bdc);
                fb_rect(wx, ty - 1 + bh - 1, ww, 1, bdc);
                fb_rect(wx, ty - 1, 1, bh, bdc);
                fb_rect(wx + ww - 1, ty - 1, 1, bh, bdc);
            }
            UINT32 gbase = bx0;
            for (int k = 0; k < (int)L->len; k++) {
                UINT32 scale = L->scale[k];
                UINT32 cw = 6 * scale;
                UINT32 fl = L->flags[k];
                UINT32 gx = gbase + L->cx[k];

                if (gx + cw > vx + vw - 12) break;
                UINT32 gy = ty + L->text_yoff;
                if (fl & 8) fb_rect(gx, gy, cw, 7 * scale + 2, L->bg[k]);
                bdraw_glyph(L->ch[k], gx, gy, scale, L->fg[k], fl);
            }
            y = ty + L->lh;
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
    /* CSS absolute/fixed overlay boxes (only boxes with real positioning
     * data; unstyled positioned wrappers must not paint giant fake cards). */
    for (int ai = 0; ai < brow_abs_n; ai++) {
        BNode *an = brow_abs[ai].node;
        BStyle *ast = &an->st;
        if (!(ast->has_x || ast->has_y || ast->has_w || ast->has_h || ast->has_bg))
            continue;
        char *txt = dom_text_content(an);
        UINT32 sca = ast->scale ? ast->scale : 2;
        if (sca < 1) sca = 1; if (sca > 4) sca = 4;
        UINT32 aw = ast->has_w ? (ast->w_pct ? vw * ast->box_w / 100 : ast->box_w)
                               : (vw > 380 ? 360 : vw - 24);
        if (aw > vw - 8) aw = vw - 8;
        if (aw < 24) aw = 24;
        UINT32 tl = txt ? (UINT32)b_strlen(txt) : 0;
        UINT32 cols = (aw - 16) / (6 * sca);
        if (cols < 4) cols = 4;
        UINT32 text_lines = tl ? (tl + cols - 1) / cols : 0;
        UINT32 ah = ast->has_h ? (ast->h_pct ? vh * ast->box_h / 100 : ast->box_h)
                               : (text_lines ? text_lines * (7 * sca + 8) + 16 : 0);
        if (!ah) continue;
        if (ah > vh) ah = vh;
        UINT32 ax = 8;
        if (ast->has_x) {
            UINT32 xv = ast->x_pct ? vw * ast->pos_x / 100 : ast->pos_x;
            ax = ast->x_right ? (vw > xv + aw ? vw - xv - aw : 0) : xv;
        }
        if (ast->x_center && vw > aw) ax = (vw - aw) / 2;
        UINT32 ay = 8;
        if (ast->has_y) {
            UINT32 yv = ast->y_pct ? vh * ast->pos_y / 100 : ast->pos_y;
            ay = ast->y_bottom ? (vh > yv + ah ? vh - yv - ah : 0) : yv;
        }
        if (brow_abs[ai].has_base) {
            ax += brow_abs[ai].base_x;
            UINT32 by = vy + 4;
            for (int li = brow_scroll; li < brow_abs[ai].base_line && li < brow_nlines; li++)
                by += brow_lines[li].pre_px + brow_lines[li].lh;
            ay += by - vy;
        }
        UINT32 sx0 = vx + ax, sy0 = vy + ay;
        /* clip box to the page viewport */
        UINT32 cx0 = sx0 < vx ? vx : sx0, cy0 = sy0 < vy ? vy : sy0;
        UINT32 cx1 = sx0 + aw > vx + vw ? vx + vw : sx0 + aw;
        UINT32 cy1 = sy0 + ah > vy + vh ? vy + vh : sy0 + ah;
        if (cx0 >= cx1 || cy0 >= cy1) continue;
        UINT32 bdc = ast->has_color ? ast->color : fb_rgb(80, 90, 120);
        if (ast->has_bg) {
            fb_rect(cx0, cy0, cx1 - cx0, cy1 - cy0, ast->bg);
            if (sy0 >= cy0 && sy0 < cy1) fb_rect(cx0, sy0, cx1 - cx0, 2, bdc);
            if (sy0 + ah - 2 >= cy0 && sy0 + ah - 2 < cy1) fb_rect(cx0, sy0 + ah - 2, cx1 - cx0, 2, bdc);
            if (sx0 >= cx0 && sx0 < cx1) fb_rect(sx0, cy0, 2, cy1 - cy0, bdc);
            if (sx0 + aw - 2 >= cx0 && sx0 + aw - 2 < cx1) fb_rect(sx0 + aw - 2, cy0, 2, cy1 - cy0, bdc);
        }
        UINT32 tc = ast->has_color ? ast->color : fb_rgb(20, 24, 40);
        UINT32 ty2 = sy0 + 8;
        const char *p = txt ? txt : "";
        for (UINT32 li = 0; li < text_lines && ty2 + 7 * sca <= sy0 + ah - 6; li++) {
            UINT32 cx = sx0 + 8;
            for (UINT32 ci = 0; ci < cols; ci++) {
                char ch = *p ? *p++ : 0;
                if (!ch) break;
                if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
                if (cy0 <= ty2 && ty2 + 7 * sca <= cy1 && cx >= cx0 && cx < cx1)
                    bdraw_glyph(ch, cx, ty2, sca, tc, 0);
                cx += 6 * sca;
            }
            while (*p == ' ') p++;
            ty2 += 7 * sca + 8;
        }
    }
    cur_x = sx; cur_y = sy; text_color = sc; text_scale = ss;
}

/* ---- window open, navigation, input ---- */

static void browser_graceful_shutdown(void)
{
    brow_pending[0] = 0;
    if (brow_has_html) slog("[browser] page session closed\n");
}

static void browser_open(void)
{
    if (brow_inited) return;
    brow_inited = 1;
    brow_html_cap = BROW_HTML_CAP;
    b_arena_cap = BROW_ARENA_SIZE;
    b_arena = (UINT8 *)kmalloc_pages((BROW_ARENA_SIZE + 4095) / 4096);
    brow_html = (UINT8 *)kmalloc_pages((brow_html_cap + 2 + 4095) / 4096);
    brow_css_buf = (UINT8 *)kmalloc_pages((brow_html_cap + 2 + 4095) / 4096);
    brow_js_buf = (UINT8 *)kmalloc_pages((brow_html_cap + 2 + 4095) / 4096);
    brow_lines = (BR_LINE *)kmalloc_pages((sizeof(BR_LINE) * BROW_MAX_LINES + 4095) / 4096);
    brow_img_buf = (UINT8 *)kmalloc_pages((BROW_IMG_FETCH_CAP + 4095) / 4096);
    brow_img_pool = (UINT8 *)kmalloc_pages((BROW_IMG_POOL_CAP + 4095) / 4096);
    if (!b_arena || !brow_html || !brow_css_buf || !brow_js_buf || !brow_lines ||
        !brow_img_buf || !brow_img_pool) {
        b_arena = 0; brow_html = 0; brow_lines = 0;
        slog("[browser] no memory\n");
        return;
    }
    brow_edit[0] = 0;
    brow_edit_len = 0;
    brow_fresh = 1;
    brow_has_html = 0;
    brow_focus_input = 0;
    browser_show_message("Plasma Browser",
        "HTML + CSS + JavaScript engine over e1000 + ARP/IPv4/DNS/TCP/HTTP/HTTPS(TLS 1.3).");
    slog("[browser] ready, buffer ");
    slog_dec(brow_html_cap);
    slog(" bytes, ");
    slog_dec(BROW_MAX_LINES);
    slog(" lines\n");
}

static void brow_apply_navigation(const char *norm, const char *final, int status, UINT32 got)
{
    int i = 0;

    while (final[i] && i < BROW_URL_MAX - 1) { brow_url[i] = final[i]; i++; }
    if (i == 0) {
        i = 0;
        while (norm[i] && i < BROW_URL_MAX - 1) { brow_url[i] = norm[i]; i++; }
    }
    brow_url[i] = 0;
    brow_edit_len = i;
    for (int k = 0; k <= i; k++) brow_edit[k] = brow_url[k];
    brow_fresh = 1;

    b_arena_used = 0;
    dom_stack = 0; dom_stack_cap = 0; dom_stack_n = 0;
    css_rules = 0;
    brow_doc = 0;
    brow_focus_input = 0;
    brow_ext_css_count = 0;
    brow_ext_js_count = 0;
    brow_img_reset();

    BNode *doc = dom_new_node(NODE_DOC);

    if (doc) html_parse_range(doc, (const char *)brow_html, got);
    brow_doc = doc;
    brow_has_html = doc ? 1 : 0;

    if (doc) {
        css_rule_order = 0;
        brow_parse_css_tree(doc);
        css_compute_all(doc);
        js_reset(doc, brow_url);
        brow_run_scripts_tree(doc);
        css_compute_all(doc);
        js_fire_doc_event("DOMContentLoaded");
        js_fire_doc_event("load");
        css_compute_all(doc);
    }
    brow_scroll = 0;
    layout_doc();
    slog("[browser] GET ");
    slog(brow_url);
    slog(" -> ");
    slog_dec((UINT64)status);
    slog(", ");
    slog_dec(got);
    slog(" bytes, ");
    slog_dec((UINT64)brow_nlines);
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

    {
        char clean[BROW_URL_MAX];
        int cn = 0, lead = 1, last = -1;

        for (int i = 0; url[i] && cn < (int)sizeof clean - 1; i++) {
            UINT8 b = (UINT8)url[i];

            if (b < 32 || b >= 127) continue;
            if (lead && b == ' ') continue;
            clean[cn] = (char)b;
            if (b != ' ') last = cn;
            cn++;
            lead = 0;
        }
        if (last < 0) clean[0] = 0;
        else clean[last + 1] = 0;
        int has_scheme = 0;
        char c0 = clean[0], c1 = clean[1], c2 = clean[2], c3 = clean[3], c4 = clean[4];

        if (c0 >= 'A' && c0 <= 'Z') c0 = (char)(c0 + 32);
        if (c1 >= 'A' && c1 <= 'Z') c1 = (char)(c1 + 32);
        if (c2 >= 'A' && c2 <= 'Z') c2 = (char)(c2 + 32);
        if (c3 >= 'A' && c3 <= 'Z') c3 = (char)(c3 + 32);
        if (c4 >= 'A' && c4 <= 'Z') c4 = (char)(c4 + 32);
        int skip = 0;

        if (c0 == 'h' && c1 == 't' && c2 == 't' && c3 == 'p' && c4 == ':' &&
            clean[5] == '/' && clean[6] == '/') { has_scheme = 1; skip = 7; }
        else if (c0 == 'h' && c1 == 't' && c2 == 't' && c3 == 'p' && c4 == 's' &&
                 clean[5] == ':' && clean[6] == '/' && clean[7] == '/') {
            has_scheme = 1; skip = 8;
        }
        if (has_scheme && c4 == 's') {
            norm[n++] = 'h'; norm[n++] = 't'; norm[n++] = 't'; norm[n++] = 'p';
            norm[n++] = 's'; norm[n++] = ':'; norm[n++] = '/'; norm[n++] = '/';
        } else if (has_scheme) {
            norm[n++] = 'h'; norm[n++] = 't'; norm[n++] = 't'; norm[n++] = 'p';
            norm[n++] = ':'; norm[n++] = '/'; norm[n++] = '/';
        } else {
            const char *pre = "http://";

            while (*pre && n < (int)sizeof norm - 1) norm[n++] = *pre++;
        }
        for (int i = skip; clean[i] && n < (int)sizeof norm - 1; i++) norm[n++] = clean[i];
        norm[n] = 0;
    }

    slog("[browser] GET ");
    slog(norm);
    slog("\n");
    {
        char body[220];
        int bn = 0;
        const char *pre = "FETCHING ";

        while (*pre && bn < (int)sizeof body - 1) body[bn++] = *pre++;
        for (int i = 0; norm[i] && bn < (int)sizeof body - 1; i++) body[bn++] = norm[i];
        body[bn] = 0;
        browser_show_message("LOADING...", body);
        brow_repaint = 1;
        if (app_visible(APP_BROWSER)) window_repaint();
    }

    rc = net_http_fetch(norm, brow_html, brow_html_cap, &got, &status, final, (int)sizeof final);
    if (rc == 0) {
        brow_html_len = got;
        brow_apply_navigation(norm, final, status, got);
    } else {
        const char *why;

        switch (rc) {
        case -1:  why = "MALFORMED URL (TRY HTTP://HOST/PATH)"; break;
        case -2:  why = "BAD URL SCHEME"; break;
        case -16: why = "TLS HANDSHAKE FAILED"; break;
        case -17: why = "TLS: SERVER CHOSE UNSUPPORTED CIPHER"; break;
        case -18: why = "TLS ALERT FROM SERVER"; break;
        case -19: why = "TLS RECORD DECRYPT FAILED"; break;
        case -20: why = "TLS FINISHED VERIFY FAILED"; break;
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
    if (app_visible(APP_BROWSER)) window_repaint();
}

static void browser_reflow(void)
{
    if (!brow_inited || !brow_lines) return;
    if (brow_has_html && brow_doc) {
        int keep = brow_scroll;

        css_compute_all(brow_doc);
        layout_doc();
        brow_scroll = keep;
        int maxs = browser_max_scroll();

        if (brow_scroll > maxs) brow_scroll = maxs;
    } else {
        int keep = brow_scroll;

        msg_layout();
        brow_scroll = keep;
        int maxs = browser_max_scroll();

        if (brow_scroll > maxs) brow_scroll = maxs;
    }
    brow_repaint = 1;
}

static BNode *browser_hit_node(int mx, int my)
{
    UINT32 vx, vy, vw, vh;

    browser_view(&vx, &vy, &vw, &vh);
    if (mx < (int)vx || mx >= (int)(vx + vw) || my < (int)vy || my >= (int)(vy + vh)) return 0;
    UINT32 y = vy + 4;

    for (int i = brow_scroll; i < brow_nlines; i++) {
        BR_LINE *L = &brow_lines[i];
        UINT32 ty = y + L->pre_px;

        if ((UINT32)my >= ty && (UINT32)my < ty + L->lh) {
            UINT32 avail = (vw > (UINT32)(16 + L->pad_left + L->pad_right + 10))
                           ? vw - 16 - L->pad_left - L->pad_right - 10 : 16;
            UINT32 x = vx + 6 + L->pad_left;

            if (L->align == 1 && L->w < avail) x += (avail - L->w) / 2;
            else if (L->align == 2 && L->w < avail) x += avail - L->w;
            UINT32 hb = x;
            for (int bi2 = 0; bi2 < brow_box_n; bi2++) {
                BROW_BOX *bb = &brow_boxes[bi2];
                if (bb->line != i) continue;
                if ((UINT32)mx >= hb + bb->x && (UINT32)mx < hb + bb->x + bb->w &&
                    (UINT32)my >= ty + bb->yoff && (UINT32)my < ty + bb->yoff + bb->h)
                    return bb->node;
            }
            for (int bi = 0; bi < brow_btn_n; bi++) {
                BROW_BTN *b = &brow_btns[bi];
                if (b->line != i) continue;
                UINT32 wx = hb, ww = 0;
                if (b->start < (int)L->len) wx += L->cx[b->start];
                for (int k = b->start; k < b->end && k < (int)L->len; k++) ww += 6u * L->scale[k];
                if (ww < 16) ww = 16;
                if ((UINT32)mx >= wx && (UINT32)mx < wx + ww &&
                    (UINT32)my >= ty - 1 && (UINT32)my < ty + (UINT32)L->lh - 1)
                    return b->node;
            }
            for (int k = 0; k < (int)L->len; k++) {
                UINT32 cw = 6u * L->scale[k];
                UINT32 hx = hb + L->cx[k];

                if ((UINT32)mx >= hx && (UINT32)mx < hx + cw) return L->src[k];
            }
            return 0;
        }
        y = ty + L->lh;
        if (y >= vy + vh) break;
    }
    return 0;
}

static BNode *brow_ancestor(BNode *n, const char *tag)
{
    while (n) {
        if (n->type == NODE_ELEM && b_streq(n->tag, tag)) return n;
        n = n->parent;
    }
    return 0;
}

static void browser_click(UINT32 mx, UINT32 my)
{
    if (!brow_inited) return;
    UINT32 bx, by, bw, bh;

    browser_rect(&bx, &by, &bw, &bh);
    if (mx >= bx + 12 && mx < bx + bw - 12 && my >= by + 44 && my < by + 70) {
        brow_focus_input = 0;
        brow_repaint = 1;
        return;
    }
    BNode *n = browser_hit_node((int)mx, (int)my);

    if (!n) { brow_focus_input = 0; return; }
    BNode *inp = brow_ancestor(n, "input");

    if (inp) {
        const char *ty = dom_attr_val(inp, "type");

        if (ty && b_strieq_n(ty, "checkbox", 8)) {
            inp->checked = inp->checked ? 0 : 1;
            if (inp->checked) dom_set_attr(inp, "checked", "checked"); else dom_remove_attr(inp, "checked");
            js_dispatch_event(inp, "click");
            js_dispatch_event(inp, "change");
            brow_rerender_dom();
            return;
        }
        if (!ty || !b_strieq_n(ty, "hidden", 6)) brow_focus_input = inp;
        js_dispatch_event(inp, "click");
        brow_rerender_dom();
        return;
    }
    BNode *ta = brow_ancestor(n, "textarea");

    if (ta) {
        brow_focus_input = ta;
        js_dispatch_event(ta, "click");
        brow_rerender_dom();
        return;
    }
    BNode *a = brow_ancestor(n, "a");

    if (a) {
        const char *href = dom_attr_val(a, "href");

        if (href && *href && !b_strieq_n(href, "javascript:", 11) && href[0] != '#') {
            char rurl[BROW_URL_MAX + 64];

            url_resolve(brow_url, href, rurl, sizeof rurl);
            if (b_strieq_n(rurl, "http://", 7) || b_strieq_n(rurl, "https://", 8)) {
                slog("[browser] link -> ");
                slog(rurl);
                slog("\n");
                browser_navigate(rurl);
                return;
            }
        }
    }
    brow_focus_input = 0;
    js_dispatch_event(n, "click");
    brow_rerender_dom();
}

static void brow_input_edit(BNode *inp, UINT8 sc, char c)
{
    if (!inp) return;
    if (!inp->has_input_val) {
        const char *v = dom_attr_val(inp, "value");

        inp->has_input_val = 1;
        int n = 0;

        while (v && v[n] && n < 127) { inp->input_val[n] = v[n]; n++; }
        inp->input_val[n] = 0;
    }
    int len = (int)b_strlen(inp->input_val);

    if (sc == 0x0E) {
        if (len > 0) inp->input_val[len - 1] = 0;
        brow_rerender_dom();
        return;
    }
    if (c == '\n') {
        js_dispatch_event(inp, "change");
        BNode *form = brow_ancestor(inp, "form");

        if (form) js_dispatch_event(form, "submit");
        else js_dispatch_event(inp, "click");
        brow_rerender_dom();
        return;
    }
    if (!c || (UINT8)c < 32 || (UINT8)c >= 127) return;
    if (len < 124) {
        inp->input_val[len] = c;
        inp->input_val[len + 1] = 0;
        brow_rerender_dom();
    }
}

static void browser_kbd(UINT8 sc, char c)
{
    if (!brow_inited) browser_open();
    if (brow_focus_input) {
        brow_input_edit(brow_focus_input, sc, c);
        return;
    }
    if (sc == 0x0E) {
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
            brow_go = 1;
        }
        return;
    }
    if (!c || (UINT8)c < 32 || (UINT8)c >= 127) return;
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
    if (brow_inited && brow_has_html && brow_doc) {
        if (js_process_timers()) brow_rerender_dom();
    }
    if (brow_repaint) {
        brow_repaint = 0;
        if (focused == APP_BROWSER && app_visible(APP_BROWSER))
            window_repaint();
    }
}
