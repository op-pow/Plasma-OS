/* ---- PlasmaOS browser: DOM + HTML parser (included by browser.c) ---- */

static void b_zero(void *p, UINT32 n)
{
    UINT8 *b = (UINT8 *)p;

    for (UINT32 i = 0; i < n; i++) b[i] = 0;
}

static UINT32 b_strlen(const char *s)
{
    UINT32 n = 0;

    while (s && s[n]) n++;
    return n;
}

static int b_streq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static int b_strieq_n(const char *a, const char *b, UINT32 n)
{
    for (UINT32 i = 0; i < n; i++) {
        char x = a[i], y = b[i];

        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
    return 1;
}

static int b_strncmp(const char *a, const char *b, UINT32 n)
{
    for (UINT32 i = 0; i < n; i++) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];

        if (x != y) return (int)x - (int)y;
        if (!x) return 0;
    }
    return 0;
}

static char *b_strndup(const char *s, UINT32 n)
{
    char *p = b_arena_alloc(n + 1);

    if (!p) return 0;
    for (UINT32 i = 0; i < n; i++) p[i] = s[i];
    p[n] = 0;
    return p;
}

static char *b_strdup(const char *s)
{
    return s ? b_strndup(s, b_strlen(s)) : 0;
}

/* decode HTML entities into dst (ASCII approximations for non-ASCII) */
static UINT32 dom_decode_entities(const char *src, UINT32 len, char *dst, UINT32 cap)
{
    UINT32 i = 0, o = 0;

    while (i < len && o + 1 < cap) {
        char c = src[i];

        if (c != '&') {
            if (c == '\r') { i++; continue; }
            dst[o++] = c;
            i++;
            continue;
        }
        /* collect entity name up to ; */
        UINT32 j = i + 1;
        char nm[16];
        int nn = 0;

        while (j < len && nn < 14 && src[j] != ';' && src[j] != '&' && src[j] != '<' &&
               src[j] != ' ' && src[j] != '\n' && src[j] != '\r')
            nm[nn++] = src[j++];
        nm[nn] = 0;
        if (j >= len || src[j] != ';' || nn == 0) {
            dst[o++] = '&';
            i++;
            continue;
        }
        i = j + 1;
        if (nm[0] == '#') {
            int base = 10, k = 1;
            UINT32 v = 0;

            if (nn > 1 && (nm[1] == 'x' || nm[1] == 'X')) { base = 16; k = 2; }
            int ok = 0;

            for (; k < nn; k++) {
                char ch = nm[k];
                int d;

                if (ch >= '0' && ch <= '9') d = ch - '0';
                else if (base == 16 && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
                else if (base == 16 && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
                else { ok = 0; break; }
                v = v * (UINT32)base + (UINT32)d;
                if (v > 0x10FFFF) v = 0x3F;
                ok = 1;
            }
            if (ok) {
                char a = '?';

                if (v < 128) a = (char)v;
                else if (v == 160) a = ' ';
                else if (v >= 0xC0 && v <= 0xFF) {
                    static const char lat[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";

                    a = lat[v - 0xC0];
                } else if (v == 0x2013 || v == 0x2014) a = '-';
                else if (v == 0x2018 || v == 0x2019) a = '\'';
                else if (v == 0x201C || v == 0x201D) a = '"';
                else if (v == 0x2022) a = '*';
                else if (v == 0x2026) { if (o + 3 < cap) { dst[o++] = '.'; dst[o++] = '.'; dst[o++] = '.'; } continue; }
                else if (v == 0x20AC) a = 'E';
                else if (v == 0x2122) { if (o + 2 < cap) { dst[o++] = 'T'; dst[o++] = 'M'; } continue; }
                else if (v == 0xA9) { if (o + 3 < cap) { dst[o++] = '('; dst[o++] = 'C'; dst[o++] = ')'; } continue; }
                else if (v == 0xAE) { if (o + 3 < cap) { dst[o++] = '('; dst[o++] = 'R'; dst[o++] = ')'; } continue; }
                dst[o++] = a;
            } else dst[o++] = '?';
            continue;
        }
        char lc[16];

        for (int k = 0; k <= nn && k < 15; k++) {
            char ch = nm[k];

            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            lc[k] = ch;
        }
        if (b_streq(lc, "amp")) dst[o++] = '&';
        else if (b_streq(lc, "lt")) dst[o++] = '<';
        else if (b_streq(lc, "gt")) dst[o++] = '>';
        else if (b_streq(lc, "quot")) dst[o++] = '"';
        else if (b_streq(lc, "apos") || b_streq(lc, "nbsp")) dst[o++] = ' ';
        else if (b_streq(lc, "copy")) { if (o + 3 < cap) { dst[o++] = '('; dst[o++] = 'C'; dst[o++] = ')'; } }
        else if (b_streq(lc, "reg")) { if (o + 3 < cap) { dst[o++] = '('; dst[o++] = 'R'; dst[o++] = ')'; } }
        else if (b_streq(lc, "trade")) { if (o + 2 < cap) { dst[o++] = 'T'; dst[o++] = 'M'; } }
        else if (b_streq(lc, "mdash") || b_streq(lc, "ndash")) dst[o++] = '-';
        else if (b_streq(lc, "hellip")) { if (o + 3 < cap) { dst[o++] = '.'; dst[o++] = '.'; dst[o++] = '.'; } }
        else if (b_streq(lc, "lsquo") || b_streq(lc, "rsquo")) dst[o++] = '\'';
        else if (b_streq(lc, "ldquo") || b_streq(lc, "rdquo")) dst[o++] = '"';
        else if (b_streq(lc, "laquo")) { if (o + 2 < cap) { dst[o++] = '<'; dst[o++] = '<'; } }
        else if (b_streq(lc, "raquo")) { if (o + 2 < cap) { dst[o++] = '>'; dst[o++] = '>'; } }
        else if (b_streq(lc, "bull") || b_streq(lc, "middot")) dst[o++] = '*';
        else if (b_streq(lc, "times")) dst[o++] = 'x';
        else if (b_streq(lc, "divide")) dst[o++] = '/';
        else if (b_streq(lc, "euro")) dst[o++] = 'E';
        else if (b_streq(lc, "pound")) dst[o++] = 'L';
        else if (b_streq(lc, "deg")) dst[o++] = 'd';
        else if (b_streq(lc, "plusmn")) { if (o + 2 < cap) { dst[o++] = '+'; dst[o++] = '-'; } }
        else if (b_streq(lc, "larr") || b_streq(lc, "rarr")) dst[o++] = '-';
        else if (b_streq(lc, "check")) dst[o++] = 'v';
        else { dst[o++] = '&'; }
    }
    dst[o] = 0;
    return o;
}

/* ---- DOM nodes ---- */

static BNode *dom_new_node(UINT8 type)
{
    BNode *n = (BNode *)b_arena_alloc(sizeof(BNode));

    if (!n) return 0;
    n->type = type;
    return n;
}

static BAttr *dom_attr(BNode *n, const char *name)
{
    if (!n) return 0;
    for (BAttr *a = n->attrs; a; a = a->next) {
        if (b_streq(a->name, name)) return a;
    }
    return 0;
}

static const char *dom_attr_val(BNode *n, const char *name)
{
    BAttr *a = dom_attr(n, name);

    return a ? a->value : 0;
}

static void dom_set_attr(BNode *n, const char *name, const char *val)
{
    BAttr *a = dom_attr(n, name);

    if (a) {
        a->value = b_strdup(val ? val : "");
        return;
    }
    a = (BAttr *)b_arena_alloc(sizeof(BAttr));
    if (!a) return;
    a->name = b_strdup(name);
    a->value = b_strdup(val ? val : "");
    a->next = n->attrs;
    n->attrs = a;
}

static void dom_remove_attr(BNode *n, const char *name)
{
    BAttr **pp = &n->attrs;

    while (*pp) {
        if (b_streq((*pp)->name, name)) {
            *pp = (*pp)->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void dom_append(BNode *parent, BNode *child)
{
    if (!parent || !child) return;
    child->parent = parent;
    child->next = 0;
    if (parent->last) {
        parent->last->next = child;
        parent->last = child;
    } else {
        parent->first = parent->last = child;
    }
}

static void dom_insert_before(BNode *parent, BNode *child, BNode *ref)
{
    if (!parent || !child) return;
    if (!ref) {
        dom_append(parent, child);
        return;
    }
    child->parent = parent;
    if (parent->first == ref) {
        child->next = ref;
        parent->first = child;
        return;
    }
    BNode *p = parent->first;

    while (p && p->next != ref) p = p->next;
    if (!p) {
        dom_append(parent, child);
        return;
    }
    p->next = child;
    child->next = ref;
}

static void dom_remove(BNode *child)
{
    BNode *p;

    if (!child || !child->parent) return;
    p = child->parent;
    if (p->first == child) p->first = child->next;
    else {
        BNode *q = p->first;

        while (q && q->next != child) q = q->next;
        if (q) q->next = child->next;
    }
    if (p->last == child) {
        BNode *q = p->first;

        while (q && q->next) q = q->next;
        p->last = q;
    }
    child->parent = 0;
    child->next = 0;
}

static BNode *dom_text_node(const char *s, UINT32 len)
{
    BNode *n = dom_new_node(NODE_TEXT);

    if (!n) return 0;
    n->text = b_strndup(s, len);
    n->text_len = len;
    return n;
}

static BNode *dom_create_element(const char *tag)
{
    BNode *n = dom_new_node(NODE_ELEM);
    char low[32];
    int i = 0;

    if (!n) return 0;
    while (tag && tag[i] && i < 30) {
        char c = tag[i];

        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        low[i] = c;
        i++;
    }
    low[i] = 0;
    n->tag = b_strdup(low);
    return n;
}

static int dom_is_tag(BNode *n, const char *tag)
{
    return n && n->type == NODE_ELEM && b_streq(n->tag, tag);
}

static int dom_is_void_tag(const char *t)
{
    return b_streq(t, "area") || b_streq(t, "base") || b_streq(t, "br") ||
           b_streq(t, "col") || b_streq(t, "embed") || b_streq(t, "hr") ||
           b_streq(t, "img") || b_streq(t, "input") || b_streq(t, "link") ||
           b_streq(t, "meta") || b_streq(t, "param") || b_streq(t, "source") ||
           b_streq(t, "track") || b_streq(t, "wbr");
}

static int dom_is_skip_render(BNode *n)
{
    if (!n || n->type != NODE_ELEM) return 0;
    return b_streq(n->tag, "head") || b_streq(n->tag, "title") || b_streq(n->tag, "meta") ||
           b_streq(n->tag, "link") || b_streq(n->tag, "style") || b_streq(n->tag, "script") ||
           b_streq(n->tag, "noscript") || b_streq(n->tag, "template") || b_streq(n->tag, "base") ||
           b_streq(n->tag, "svg") || b_streq(n->tag, "canvas") || b_streq(n->tag, "iframe") ||
           b_streq(n->tag, "object") || b_streq(n->tag, "audio") || b_streq(n->tag, "video");
}

static BNode *dom_find_by_id(BNode *root, const char *id)
{
    if (!root) return 0;
    if (root->type == NODE_ELEM) {
        const char *v = dom_attr_val(root, "id");

        if (v && b_streq(v, id)) return root;
    }
    for (BNode *c = root->first; c; c = c->next) {
        BNode *r = dom_find_by_id(c, id);

        if (r) return r;
    }
    return 0;
}

static UINT32 dom_text_len(BNode *n)
{
    UINT32 total = 0;

    if (!n) return 0;
    if (n->type == NODE_TEXT) return n->text_len;
    for (BNode *c = n->first; c; c = c->next) total += dom_text_len(c);
    return total;
}

static void dom_text_append(BNode *n, char *out, UINT32 *off, UINT32 cap)
{
    if (!n) return;
    if (n->type == NODE_TEXT) {
        for (UINT32 i = 0; i < n->text_len && *off + 1 < cap; i++) out[(*off)++] = n->text[i];
        return;
    }
    for (BNode *c = n->first; c; c = c->next) dom_text_append(c, out, off, cap);
}

static char *dom_text_content(BNode *n)
{
    UINT32 len = dom_text_len(n);
    char *buf = b_arena_alloc(len + 1);
    UINT32 off = 0;

    if (!buf) return 0;
    dom_text_append(n, buf, &off, len + 1);
    buf[off] = 0;
    return buf;
}

static void dom_clear_children(BNode *n)
{
    if (!n) return;
    n->first = 0;
    n->last = 0;
}

static void dom_set_text_content(BNode *n, const char *s)
{
    if (!n) return;
    dom_clear_children(n);
    if (s && *s) dom_append(n, dom_text_node(s, b_strlen(s)));
}

static void dom_escape_append(char *out, UINT32 *off, UINT32 cap, const char *s)
{
    for (int i = 0; s && s[i] && *off + 8 < cap; i++) {
        char c = s[i];

        if (c == '&') { out[(*off)++] = '&'; out[(*off)++] = 'a'; out[(*off)++] = 'm'; out[(*off)++] = 'p'; out[(*off)++] = ';'; }
        else if (c == '<') { out[(*off)++] = '&'; out[(*off)++] = 'l'; out[(*off)++] = 't'; out[(*off)++] = ';'; }
        else if (c == '>') { out[(*off)++] = '&'; out[(*off)++] = 'g'; out[(*off)++] = 't'; out[(*off)++] = ';'; }
        else out[(*off)++] = c;
    }
}

/* forward */
static void dom_serialize_into(BNode *n, char *out, UINT32 *off, UINT32 cap, int raw_text);
static void dom_serialize_inner(BNode *n, char *out, UINT32 *off, UINT32 cap);

static void dom_serialize_inner(BNode *n, char *out, UINT32 *off, UINT32 cap)
{
    if (!n) return;
    for (BNode *c = n->first; c; c = c->next) dom_serialize_into(c, out, off, cap, 0);
}

static void dom_serialize_into(BNode *n, char *out, UINT32 *off, UINT32 cap, int raw_text)
{
    if (!n || *off + 16 >= cap) return;
    if (n->type == NODE_TEXT) {
        if (raw_text) {
            for (UINT32 i = 0; i < n->text_len && *off + 1 < cap; i++) out[(*off)++] = n->text[i];
        } else {
            dom_escape_append(out, off, cap, n->text);
        }
        return;
    }
    if (n->type != NODE_ELEM) return;
    out[(*off)++] = '<';
    for (int i = 0; n->tag && n->tag[i] && *off + 2 < cap; i++) out[(*off)++] = n->tag[i];
    for (BAttr *a = n->attrs; a && *off + 8 < cap; a = a->next) {
        out[(*off)++] = ' ';
        for (int i = 0; a->name && a->name[i] && *off + 2 < cap; i++) out[(*off)++] = a->name[i];
        out[(*off)++] = '=';
        out[(*off)++] = '"';
        dom_escape_append(out, off, cap, a->value);
        if (*off + 1 < cap) out[(*off)++] = '"';
    }
    out[(*off)++] = '>';
    int raw = b_streq(n->tag, "script") || b_streq(n->tag, "style");

    for (BNode *c = n->first; c; c = c->next) dom_serialize_into(c, out, off, cap, raw);
    if (*off + 4 < cap) {
        out[(*off)++] = '<';
        out[(*off)++] = '/';
        for (int i = 0; n->tag && n->tag[i] && *off + 2 < cap; i++) out[(*off)++] = n->tag[i];
        out[(*off)++] = '>';
    }
}

static char *dom_inner_html(BNode *n)
{
    UINT32 cap = 65536;
    char *buf = b_arena_alloc(cap);
    UINT32 off = 0;

    if (!buf) return b_strdup("");
    dom_serialize_inner(n, buf, &off, cap);
    buf[off] = 0;
    return buf;
}

/* ---- HTML parser ---- */

static int html_find_ci(const char *s, UINT32 len, UINT32 from, const char *needle, UINT32 nl)
{
    if (!nl) return -1;
    for (UINT32 i = from; i + nl <= len; i++) {
        if (b_strieq_n(s + i, needle, nl)) return (int)i;
    }
    return -1;
}

static BNode **dom_stack;      /* parser stack (arena) */
static int dom_stack_n, dom_stack_cap;

static void dom_stack_push(BNode *n)
{
    if (dom_stack_n < dom_stack_cap) dom_stack[dom_stack_n++] = n;
}

static BNode *dom_stack_top(void)
{
    return dom_stack_n > 0 ? dom_stack[dom_stack_n - 1] : 0;
}


static void dom_auto_close(const char *tag)
{
    /* implicit end tags for common HTML authors omit */
    if (b_streq(tag, "p")) {
        while (dom_stack_n > 0 && dom_is_tag(dom_stack_top(), "p")) dom_stack_n--;
        return;
    }
    if (b_streq(tag, "li")) {
        while (dom_stack_n > 0 && dom_is_tag(dom_stack_top(), "li")) dom_stack_n--;
        return;
    }
    if (b_streq(tag, "dt") || b_streq(tag, "dd")) {
        while (dom_stack_n > 0 && (dom_is_tag(dom_stack_top(), "dt") || dom_is_tag(dom_stack_top(), "dd"))) dom_stack_n--;
        return;
    }
    if (b_streq(tag, "tr")) {
        while (dom_stack_n > 0 && (dom_is_tag(dom_stack_top(), "td") || dom_is_tag(dom_stack_top(), "th") ||
                                   dom_is_tag(dom_stack_top(), "tr"))) dom_stack_n--;
        return;
    }
    if (b_streq(tag, "td") || b_streq(tag, "th")) {
        while (dom_stack_n > 0 && (dom_is_tag(dom_stack_top(), "td") || dom_is_tag(dom_stack_top(), "th"))) dom_stack_n--;
        return;
    }
    if (b_streq(tag, "option")) {
        while (dom_stack_n > 0 && dom_is_tag(dom_stack_top(), "option")) dom_stack_n--;
        return;
    }
}

static void html_parse_range(BNode *root, const char *s, UINT32 len)
{
    UINT32 i = 0;

    if (!dom_stack) {
        dom_stack_cap = 256;
        dom_stack = (BNode **)b_arena_alloc((UINT32)dom_stack_cap * sizeof(BNode *));
        dom_stack_n = 0;
    }
    dom_stack_n = 0;
    dom_stack_push(root);

    while (i < len) {
        if (s[i] != '<') {
            UINT32 j = i;

            while (j < len && s[j] != '<') j++;
            /* decode entities into temporary buffer */
            UINT32 raw = j - i;
            char *tmp = b_arena_alloc(raw * 2 + 8);
            UINT32 dn = 0;

            if (tmp) {
                dn = dom_decode_entities(s + i, raw, tmp, raw * 2 + 8);
                if (dn > 0) {
                    /* collapse whitespace in text nodes except pre/textarea */
                    BNode *txt = dom_text_node(tmp, dn);

                    dom_append(dom_stack_top(), txt);
                }
            }
            i = j;
            continue;
        }
        if (i + 3 < len && s[i + 1] == '!' && s[i + 2] == '-' && s[i + 3] == '-') {
            int e = html_find_ci(s, len, i + 4, "-->", 3);

            i = e < 0 ? len : (UINT32)e + 3;
            continue;
        }
        if (i + 1 < len && (s[i + 1] == '!' || s[i + 1] == '?')) {
            while (i < len && s[i] != '>') i++;
            if (i < len) i++;
            continue;
        }
        int closing = (i + 1 < len && s[i + 1] == '/');
        UINT32 j = i + (closing ? 2u : 1u);
        char tag[32];
        int tn = 0;

        while (j < len && tn < 30) {
            char c = s[j];

            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == ':') {
                if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
                tag[tn++] = c;
                j++;
            } else break;
        }
        tag[tn] = 0;
        if (tn == 0) {
            /* lone '<' */
            BNode *txt = dom_text_node("<", 1);

            dom_append(dom_stack_top(), txt);
            i++;
            continue;
        }

        BAttr *attrs_head = 0;
        int self_close = 0;

        if (!closing) {
            while (j < len) {
                while (j < len && (s[j] == ' ' || s[j] == '\t' || s[j] == '\n' || s[j] == '\r')) j++;
                if (j >= len) break;
                if (s[j] == '>') { j++; break; }
                if (s[j] == '/' && j + 1 < len && s[j + 1] == '>') { self_close = 1; j += 2; break; }
                char an[32];
                int an_n = 0;

                while (j < len && s[j] != '=' && s[j] != '>' && s[j] != ' ' && s[j] != '\t' &&
                       s[j] != '\n' && s[j] != '\r' && s[j] != '/') {
                    char c = s[j];

                    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
                    if (an_n < 30) an[an_n++] = c;
                    j++;
                }
                an[an_n] = 0;
                while (j < len && (s[j] == ' ' || s[j] == '\t' || s[j] == '\n' || s[j] == '\r')) j++;
                char av[512];
                int av_n = 0;

                av[0] = 0;
                if (j < len && s[j] == '=') {
                    j++;
                    while (j < len && (s[j] == ' ' || s[j] == '\t' || s[j] == '\n' || s[j] == '\r')) j++;
                    if (j < len && (s[j] == '"' || s[j] == '\'')) {
                        char q = s[j++];
                        UINT32 start = j;

                        while (j < len && s[j] != q) j++;
                        UINT32 raw = j - start;
                        char *tmp = b_arena_alloc(raw * 2 + 8);

                        if (tmp) {
                            av_n = (int)dom_decode_entities(s + start, raw, tmp, raw * 2 + 8 > 512 ? 512 : raw * 2 + 8);
                            for (int k = 0; k < av_n && k < 500; k++) av[k] = tmp[k];
                            av[av_n < 500 ? av_n : 500] = 0;
                        }
                        if (j < len) j++;
                    } else {
                        UINT32 start = j;

                        while (j < len && s[j] != '>' && s[j] != ' ' && s[j] != '\t' && s[j] != '\n' && s[j] != '\r') j++;
                        UINT32 raw = j - start;

                        av_n = (int)dom_decode_entities(s + start, raw, av, 500);
                    }
                }
                if (an_n > 0) {
                    BAttr *a = (BAttr *)b_arena_alloc(sizeof(BAttr));

                    if (a) {
                        a->name = b_strdup(an);
                        a->value = b_strdup(av);
                        a->next = attrs_head;
                        attrs_head = a;
                    }
                }
            }
        } else {
            while (j < len && s[j] != '>') j++;
            if (j < len) j++;
        }
        i = j;

        if (closing) {
            /* pop to matching element */
            for (int k = dom_stack_n - 1; k >= 1; k--) {
                if (dom_stack[k] && dom_stack[k]->type == NODE_ELEM && b_streq(dom_stack[k]->tag, tag)) {
                    dom_stack_n = k;
                    break;
                }
            }
            continue;
        }

        if (tn == 1 && (tag[0] == '!' || tag[0] == '?')) continue;

        /* raw text elements */
        if (b_streq(tag, "script") || b_streq(tag, "style") || b_streq(tag, "title") ||
            b_streq(tag, "textarea")) {
            char closebuf[40];
            int cn = 0;

            closebuf[cn++] = '<'; closebuf[cn++] = '/';
            for (int k = 0; tag[k] && cn < 36; k++) closebuf[cn++] = tag[k];
            closebuf[cn] = 0;
            int e = html_find_ci(s, len, i, closebuf, (UINT32)cn);
            UINT32 end = e < 0 ? len : (UINT32)e;
            BNode *el = dom_create_element(tag);

            if (el) {
                for (BAttr *a = attrs_head; a; a = a->next) {
                    dom_set_attr(el, a->name, a->value);
                }
                if (end > i) {
                    char *raw = b_arena_alloc(end - i + 1);
                    char *dec = b_arena_alloc((end - i) * 2 + 8);
                    UINT32 rn = end - i;

                    for (UINT32 k = 0; k < rn; k++) raw[k] = s[i + k];
                    raw[rn] = 0;
                    if (b_streq(tag, "script") || b_streq(tag, "style")) {
                        dom_append(el, dom_text_node(raw, rn));
                    } else {
                        UINT32 dn = dom_decode_entities(raw, rn, dec, (end - i) * 2 + 8);

                        dom_append(el, dom_text_node(dec, dn));
                    }
                }
                dom_append(dom_stack_top(), el);
            }
            if (e >= 0) {
                UINT32 k = end + (UINT32)cn;

                while (k < len && s[k] != '>') k++;
                if (k < len) k++;
                i = k;
            } else i = len;
            continue;
        }

        dom_auto_close(tag);
        if (b_streq(tag, "p") || b_streq(tag, "div") || b_streq(tag, "section") ||
            b_streq(tag, "article") || b_streq(tag, "header") || b_streq(tag, "footer") ||
            b_streq(tag, "ul") || b_streq(tag, "ol") || b_streq(tag, "table") ||
            b_streq(tag, "blockquote") || b_streq(tag, "h1") || b_streq(tag, "h2") ||
            b_streq(tag, "h3") || b_streq(tag, "h4") || b_streq(tag, "h5") ||
            b_streq(tag, "h6")) {
            /* a block tag closes an open p */
            if (dom_stack_n > 0 && dom_is_tag(dom_stack_top(), "p")) dom_stack_n--;
        }

        BNode *el = dom_create_element(tag);

        if (!el) break;
        for (BAttr *a = attrs_head; a; a = a->next) dom_set_attr(el, a->name, a->value);
        dom_append(dom_stack_top(), el);
        if (!self_close && !dom_is_void_tag(tag)) dom_stack_push(el);
    }
}

/* parse fragment as children of parent */
static void html_parse_fragment(BNode *parent, const char *s, UINT32 len)
{
    if (!dom_stack) {
        dom_stack_cap = 256;
        dom_stack = (BNode **)b_arena_alloc((UINT32)dom_stack_cap * sizeof(BNode *));
        dom_stack_n = 0;
    }
    int saved_n = dom_stack_n;
    BNode *saved[256];

    for (int k = 0; k < saved_n && k < 256; k++) saved[k] = dom_stack[k];
    html_parse_range(parent, s, len);
    dom_stack_n = saved_n;
    for (int k = 0; k < saved_n && k < 256; k++) dom_stack[k] = saved[k];
}
