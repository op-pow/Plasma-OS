/* ---- PlasmaOS browser: small JavaScript interpreter + DOM bindings ---- */

typedef struct JVal {
    UINT8 k;                     /* 0 undef, 1 null, 2 bool, 3 num, 4 str, 5 obj */
    INT64 num;
    void *p;
} JVal;

typedef struct JStr {
    UINT32 len;
    char *s;
} JStr;

typedef struct JProp {
    char *name;
    JVal v;
    struct JProp *next;
} JProp;

typedef struct JObj JObj;
typedef struct JScope JScope;
typedef struct AST AST;

typedef JVal (*JNativeFn)(JObj *f, JVal thisv, JVal *args, int nargs);

struct JObj {
    UINT8 kind;                  /* see JK_* */
    JProp *props;
    /* array */
    JVal *items;
    int len, cap;
    /* function */
    char *params[8];
    int nparams;
    char *name;
    AST *body;
    JScope *closure;
    UINT8 arrow;
    /* native */
    JNativeFn native;
    int native_id;
    /* DOM / document / style / classlist */
    BNode *node;
    int target_kind;             /* listener: 0 node, 1 document, 2 window */
};

enum {
    JK_PLAIN, JK_ARRAY, JK_FUNC, JK_NATIVE, JK_DOM, JK_DOC, JK_STYLE, JK_CLASSLIST,
    JK_CONSOLE, JK_MATH, JK_WINDOW, JK_EVENT, JK_LOCATION
};

typedef struct JBinding {
    char *name;
    JVal v;
    struct JBinding *next;
} JBinding;

struct JScope {
    JScope *parent;
    JBinding *vars;
};

/* AST */
enum {
    A_NUM = 1, A_STR, A_IDENT, A_THIS, A_BOOL, A_NULL, A_UNDEF,
    A_BIN, A_UN, A_ASSIGN, A_UPDATE, A_CALL, A_MEMBER, A_INDEX, A_COND,
    A_ARRAY, A_OBJECT, A_FUNC, A_SEQ, A_VAR, A_IF, A_WHILE, A_FOR,
    A_RETURN, A_BREAK, A_CONTINUE, A_BLOCK, A_EXPR, A_EMPTY
};

enum {
    OP_ADD = 1, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_EQ, OP_NE, OP_SEQ, OP_SNE,
    OP_LT, OP_GT, OP_LE, OP_GE, OP_AND, OP_OR, OP_NOT, OP_NEG, OP_POS, OP_TYPEOF,
    OP_DELETE, OP_INC, OP_DEC, OP_ASSIGN, OP_ADDEQ, OP_SUBEQ, OP_MULEQ, OP_DIVEQ,
    OP_MODEQ
};

struct AST {
    UINT8 t;
    UINT8 op;
    UINT8 flag;
    long long num;
    char *s;
    AST *a, *b, *c, *d;
    AST *next;
    char *params[8];
    int nparams;
    char *name;
};

/* lexer tokens */
enum {
    TK_EOF = 0, TK_NUM = 1, TK_STR = 2, TK_ID = 3,
    TOK_EQEQ = 301, TOK_NEQ, TOK_SEQ, TOK_SNE, TOK_LE, TOK_GE,
    TOK_AND, TOK_OR, TOK_INC, TOK_DEC, TOK_ADDEQ, TOK_SUBEQ, TOK_MULEQ,
    TOK_DIVEQ, TOK_MODEQ, TOK_ARROW
};

typedef struct {
    int t;
    long long num;
    char *s;
    UINT32 n;
} Tok;

static const char *js_src;
static UINT32 js_src_len, js_pos;
static Tok js_tok;
static int js_parse_err;
static char js_errmsg[96];
static int js_steps, js_depth;
static JVal js_this_cur;

static JScope *js_global_scope;
static JObj *js_global_obj, *js_doc_obj, *js_console_obj, *js_math_obj, *js_location_obj;
static BNode *js_doc_root, *js_html_node, *js_body_node;
static char js_page_url[BROW_URL_MAX];
static JScope *js_cur_scope;

static void js_set_err(const char *m)
{
    if (!js_parse_err) {
        js_parse_err = 1;
        int i = 0;

        for (; m && m[i] && i < 95; i++) js_errmsg[i] = m[i];
        js_errmsg[i] = 0;
    }
}

static JVal jv_undef(void) { JVal v; v.k = 0; v.num = 0; v.p = 0; return v; }
static JVal jv_null(void) { JVal v; v.k = 1; v.num = 0; v.p = 0; return v; }
static JVal jv_bool(int b) { JVal v; v.k = 2; v.num = b ? 1 : 0; v.p = 0; return v; }
static JVal jv_num(INT64 n) { JVal v; v.k = 3; v.num = n; v.p = 0; return v; }

static JStr *js_mkstr(const char *s, UINT32 len)
{
    JStr *st = (JStr *)b_arena_alloc(sizeof(JStr));
    char *b;

    if (!st) return 0;
    b = (char *)b_arena_alloc(len + 1);
    if (!b) return 0;
    for (UINT32 i = 0; i < len; i++) b[i] = s[i];
    b[len] = 0;
    st->len = len;
    st->s = b;
    return st;
}

static JVal jv_str(const char *s, UINT32 len)
{
    JVal v = jv_undef();

    JStr *st = js_mkstr(s ? s : "", s ? len : 0);

    if (st) { v.k = 4; v.p = st; }
    return v;
}

static JVal jv_cstr(const char *s)
{
    return jv_str(s, (UINT32)b_strlen(s ? s : ""));
}

static JVal jv_obj(JObj *o)
{
    JVal v = jv_undef();

    if (o) { v.k = 5; v.p = o; }
    return v;
}

static JObj *js_new_obj(UINT8 kind)
{
    JObj *o = (JObj *)b_arena_alloc(sizeof(JObj));

    if (!o) return 0;
    o->kind = kind;
    return o;
}

static void js_log_str(const char *s)
{
    slog(s);
}

static void js_num_str(INT64 v, char *out)
{
    char tmp[32];
    int n = 0, o = 0;

    if (v == 0) { out[0] = '0'; out[1] = 0; return; }
    if (v < 0) { out[o++] = '-'; }
    unsigned long long u = v < 0 ? (unsigned long long)(-(v + 1)) + 1 : (unsigned long long)v;

    while (u && n < 30) { tmp[n++] = (char)('0' + u % 10); u /= 10; }
    while (n) out[o++] = tmp[--n];
    out[o] = 0;
}

/* ---- tokenizer ---- */

static int js_is_id_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

static int js_is_id_char(char c)
{
    return js_is_id_start(c) || (c >= '0' && c <= '9');
}

static void js_next(void)
{
    while (js_pos < js_src_len) {
        char c = js_src[js_pos];

        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { js_pos++; continue; }
        if (c == '/' && js_pos + 1 < js_src_len && js_src[js_pos + 1] == '/') {
            js_pos += 2;
            while (js_pos < js_src_len && js_src[js_pos] != '\n') js_pos++;
            continue;
        }
        if (c == '/' && js_pos + 1 < js_src_len && js_src[js_pos + 1] == '*') {
            js_pos += 2;
            while (js_pos + 1 < js_src_len && !(js_src[js_pos] == '*' && js_src[js_pos + 1] == '/')) js_pos++;
            js_pos = js_pos + 1 < js_src_len ? js_pos + 2 : js_src_len;
            continue;
        }
        break;
    }
    b_zero(&js_tok, sizeof js_tok);
    if (js_pos >= js_src_len) { js_tok.t = TK_EOF; return; }
    char c = js_src[js_pos];

    if (js_is_id_start(c)) {
        UINT32 st = js_pos;

        js_pos++;
        while (js_pos < js_src_len && js_is_id_char(js_src[js_pos])) js_pos++;
        js_tok.t = TK_ID;
        js_tok.s = b_strndup(js_src + st, js_pos - st);
        js_tok.n = js_pos - st;
        return;
    }
    if ((c >= '0' && c <= '9') || (c == '.' && js_pos + 1 < js_src_len && js_src[js_pos + 1] >= '0' && js_src[js_pos + 1] <= '9')) {
        INT64 v = 0;

        if (c == '0' && js_pos + 1 < js_src_len && (js_src[js_pos + 1] == 'x' || js_src[js_pos + 1] == 'X')) {
            js_pos += 2;
            while (js_pos < js_src_len) {
                char x = js_src[js_pos];
                int d;

                if (x >= '0' && x <= '9') d = x - '0';
                else if (x >= 'a' && x <= 'f') d = x - 'a' + 10;
                else if (x >= 'A' && x <= 'F') d = x - 'A' + 10;
                else break;
                v = v * 16 + d;
                js_pos++;
            }
        } else {
            while (js_pos < js_src_len && js_src[js_pos] >= '0' && js_src[js_pos] <= '9') {
                v = v * 10 + (js_src[js_pos] - '0');
                js_pos++;
            }
            if (js_pos < js_src_len && js_src[js_pos] == '.') {
                /* integers only: consume fraction digits; approximate by keeping int part */
                js_pos++;
                while (js_pos < js_src_len && js_src[js_pos] >= '0' && js_src[js_pos] <= '9') js_pos++;
            }
        }
        js_tok.t = TK_NUM;
        js_tok.num = v;
        return;
    }
    if (c == '"' || c == '\'') {
        char q = c;
        UINT32 cap = 512, len = 0;
        char *buf = (char *)b_arena_alloc(cap);

        js_pos++;
        while (js_pos < js_src_len && js_src[js_pos] != q) {
            char x = js_src[js_pos++];

            if (x == '\\' && js_pos < js_src_len) {
                char e = js_src[js_pos++];

                if (e == 'n') x = '\n';
                else if (e == 't') x = '\t';
                else if (e == 'r') x = '\r';
                else if (e == '0') x = 0;
                else if (e == 'x' && js_pos + 1 < js_src_len) {
                    int hi = js_src[js_pos], lo = js_src[js_pos + 1];
                    int hv = hi >= '0' && hi <= '9' ? hi - '0' : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10 : hi >= 'A' && hi <= 'F' ? hi - 'A' + 10 : -1;
                    int lv = lo >= '0' && lo <= '9' ? lo - '0' : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10 : lo >= 'A' && lo <= 'F' ? lo - 'A' + 10 : -1;

                    if (hv >= 0 && lv >= 0) { x = (char)(hv * 16 + lv); js_pos += 2; }
                } else x = e;
            }
            if (len + 1 < cap) buf[len++] = x;
        }
        if (js_pos < js_src_len) js_pos++;
        buf[len] = 0;
        js_tok.t = TK_STR;
        js_tok.s = buf;
        js_tok.n = len;
        return;
    }
    js_pos++;
    /* multi-character operators */
    char n1 = js_pos < js_src_len ? js_src[js_pos] : 0;
    char n2 = js_pos + 1 < js_src_len ? js_src[js_pos + 1] : 0;

    if (c == '=' && n1 == '=' && n2 == '=') { js_pos += 2; js_tok.t = TOK_SEQ; return; }
    if (c == '!' && n1 == '=' && n2 == '=') { js_pos += 2; js_tok.t = TOK_SNE; return; }
    if (c == '=' && n1 == '=') { js_pos++; js_tok.t = TOK_EQEQ; return; }
    if (c == '!' && n1 == '=') { js_pos++; js_tok.t = TOK_NEQ; return; }
    if (c == '<' && n1 == '=') { js_pos++; js_tok.t = TOK_LE; return; }
    if (c == '>' && n1 == '=') { js_pos++; js_tok.t = TOK_GE; return; }
    if (c == '&' && n1 == '&') { js_pos++; js_tok.t = TOK_AND; return; }
    if (c == '|' && n1 == '|') { js_pos++; js_tok.t = TOK_OR; return; }
    if (c == '+' && n1 == '+') { js_pos++; js_tok.t = TOK_INC; return; }
    if (c == '-' && n1 == '-') { js_pos++; js_tok.t = TOK_DEC; return; }
    if (c == '=' && n1 == '>') { js_pos++; js_tok.t = TOK_ARROW; return; }
    if (c == '+' && n1 == '=') { js_pos++; js_tok.t = TOK_ADDEQ; return; }
    if (c == '-' && n1 == '=') { js_pos++; js_tok.t = TOK_SUBEQ; return; }
    if (c == '*' && n1 == '=') { js_pos++; js_tok.t = TOK_MULEQ; return; }
    if (c == '/' && n1 == '=') { js_pos++; js_tok.t = TOK_DIVEQ; return; }
    if (c == '%' && n1 == '=') { js_pos++; js_tok.t = TOK_MODEQ; return; }
    js_tok.t = (UINT8)c;
}

static int js_accept(int t)
{
    if (js_tok.t == t) { js_next(); return 1; }
    return 0;
}

static int js_expect(int t)
{
    if (js_tok.t == t) { js_next(); return 1; }
    js_set_err("syntax error: unexpected token");
    return 0;
}

static int js_kw(const char *w)
{
    return js_tok.t == TK_ID && b_streq(js_tok.s, w);
}

/* ---- parser ---- */

static AST *js_new_ast(UINT8 t)
{
    AST *a = (AST *)b_arena_alloc(sizeof(AST));

    if (a) a->t = t;
    return a;
}

static AST *parse_expr(void);

static AST *parse_assign(void);

static AST *parse_stmt(void);

static AST *parse_block(void)
{
    AST *b = js_new_ast(A_BLOCK);
    AST **tail = &b->a;

    js_expect('{');
    while (!js_parse_err && js_tok.t != '}' && js_tok.t != TK_EOF) {
        AST *s = parse_stmt();

        if (!s) break;
        *tail = s;
        while (*tail) tail = &(*tail)->next;
    }
    js_expect('}');
    return b;
}

static void parse_param_list(char **params, int *nparams)
{
    js_expect('(');
    int n = 0;

    while (!js_parse_err && js_tok.t != ')' && js_tok.t != TK_EOF) {
        if (js_tok.t != TK_ID) { js_set_err("bad parameter"); break; }
        if (n < 8) params[n++] = js_tok.s;
        js_next();
        if (!js_accept(',')) break;
    }
    js_expect(')');
    *nparams = n;
}

static AST *parse_func_body(int arrow_hint)
{
    AST *f = js_new_ast(A_FUNC);

    f->flag = (UINT8)arrow_hint;
    if (js_tok.t == '{') {
        f->a = parse_block();
    } else {
        f->a = parse_assign();
        f->flag = (UINT8)(arrow_hint | 2);
    }
    return f;
}

static AST *parse_primary(void)
{
    if (js_tok.t == TK_NUM) {
        AST *a = js_new_ast(A_NUM);

        a->num = js_tok.num;
        js_next();
        return a;
    }
    if (js_tok.t == TK_STR) {
        AST *a = js_new_ast(A_STR);

        a->s = js_tok.s;
        a->num = (long long)js_tok.n;
        js_next();
        return a;
    }
    if (js_kw("true") || js_kw("false")) {
        AST *a = js_new_ast(A_BOOL);

        a->num = js_kw("true") ? 1 : 0;
        js_next();
        return a;
    }
    if (js_kw("null")) { js_next(); return js_new_ast(A_NULL); }
    if (js_kw("undefined")) { js_next(); return js_new_ast(A_UNDEF); }
    if (js_kw("this")) { js_next(); return js_new_ast(A_THIS); }
    if (js_kw("function")) {
        js_next();
        AST *f = js_new_ast(A_FUNC);

        if (js_tok.t == TK_ID) { f->name = js_tok.s; js_next(); }
        parse_param_list(f->params, &f->nparams);
        f->a = parse_block();
        return f;
    }
    if (js_tok.t == TK_ID) {
        char *name = js_tok.s;

        js_next();
        if (js_tok.t == TOK_ARROW) {
            js_next();
            AST *f = parse_func_body(1);

            f->params[0] = name;
            f->nparams = 1;
            return f;
        }
        AST *a = js_new_ast(A_IDENT);

        a->s = name;
        return a;
    }
    if (js_accept('(')) {
        UINT32 spos = js_pos;
        Tok stok = js_tok;
        int serr = js_parse_err;
        char *pars[8];
        int np = 0, ok = 0;

        if (js_tok.t == ')') {
            js_next();
            if (js_tok.t == TOK_ARROW) ok = 1;
        } else if (js_tok.t == TK_ID) {
            for (;;) {
                if (js_tok.t != TK_ID) break;
                if (np < 8) pars[np++] = js_tok.s;
                js_next();
                if (js_tok.t == ',') { js_next(); continue; }
                break;
            }
            if (js_tok.t == ')') {
                js_next();
                if (js_tok.t == TOK_ARROW) ok = 1;
            }
        }
        if (ok) {
            js_next();
            AST *f = parse_func_body(1);

            for (int k = 0; k < np; k++) f->params[k] = pars[k];
            f->nparams = np;
            return f;
        }
        js_pos = spos;
        js_tok = stok;
        js_parse_err = serr;
        AST *e = parse_expr();

        js_expect(')');
        return e;
    }
    if (js_accept('[')) {
        AST *a = js_new_ast(A_ARRAY);
        AST **tail = &a->a;

        while (!js_parse_err && js_tok.t != ']' && js_tok.t != TK_EOF) {
            if (js_tok.t == ',') { js_next(); continue; }
            AST *e = parse_assign();

            *tail = e;
            tail = &e->next;
            if (!js_accept(',')) break;
        }
        js_expect(']');
        return a;
    }
    if (js_accept('{')) {
        AST *o = js_new_ast(A_OBJECT);
        AST **tail = &o->a;

        while (!js_parse_err && js_tok.t != '}' && js_tok.t != TK_EOF) {
            char *key = 0;

            if (js_tok.t == TK_ID || js_tok.t == TK_STR) { key = js_tok.s; js_next(); }
            else if (js_tok.t == TK_NUM) {
                char tmp[24];

                js_num_str(js_tok.num, tmp);
                key = b_strdup(tmp);
                js_next();
            } else { js_set_err("bad object key"); break; }
            if (!js_accept(':')) { js_set_err("expected :"); break; }
            AST *v = parse_assign();

            v->name = key;
            *tail = v;
            tail = &v->next;
            if (!js_accept(',')) break;
        }
        js_expect('}');
        return o;
    }
    js_set_err("syntax error: unexpected primary");
    js_next();
    return js_new_ast(A_UNDEF);
}

static AST *parse_postfix(void)
{
    AST *e = parse_primary();

    for (;;) {
        if (js_parse_err) break;
        if (js_accept('.')) {
            if (js_tok.t != TK_ID && js_tok.t != TK_NUM) { js_set_err("bad member"); break; }
            AST *m = js_new_ast(A_MEMBER);

            m->a = e;
            m->s = js_tok.s;
            js_next();
            e = m;
        } else if (js_accept('[')) {
            AST *m = js_new_ast(A_INDEX);

            m->a = e;
            m->b = parse_expr();
            js_expect(']');
            e = m;
        } else if (js_accept('(')) {
            AST *c = js_new_ast(A_CALL);
            AST **tail = &c->b;

            c->a = e;
            while (!js_parse_err && js_tok.t != ')' && js_tok.t != TK_EOF) {
                AST *arg = parse_assign();

                *tail = arg;
                tail = &arg->next;
                if (!js_accept(',')) break;
            }
            js_expect(')');
            e = c;
        } else if (js_tok.t == TOK_INC || js_tok.t == TOK_DEC) {
            AST *u = js_new_ast(A_UPDATE);

            u->a = e;
            u->op = js_tok.t == TOK_INC ? OP_INC : OP_DEC;
            u->flag = 1; /* postfix */
            js_next();
            e = u;
        } else break;
    }
    return e;
}

static AST *parse_unary(void)
{
    if (js_accept('!')) {
        AST *u = js_new_ast(A_UN);

        u->op = OP_NOT; u->a = parse_unary();
        return u;
    }
    if (js_accept('-')) {
        AST *u = js_new_ast(A_UN);

        u->op = OP_NEG; u->a = parse_unary();
        return u;
    }
    if (js_accept('+')) {
        AST *u = js_new_ast(A_UN);

        u->op = OP_POS; u->a = parse_unary();
        return u;
    }
    if (js_kw("typeof")) {
        js_next();
        AST *u = js_new_ast(A_UN);

        u->op = OP_TYPEOF; u->a = parse_unary();
        return u;
    }
    if (js_kw("delete")) {
        js_next();
        AST *u = js_new_ast(A_UN);

        u->op = OP_DELETE; u->a = parse_unary();
        return u;
    }
    if (js_kw("new")) {
        js_next();
        AST *e = parse_postfix();

        return e;
    }
    if (js_tok.t == TOK_INC || js_tok.t == TOK_DEC) {
        AST *u = js_new_ast(A_UPDATE);

        u->op = js_tok.t == TOK_INC ? OP_INC : OP_DEC;
        js_next();
        u->a = parse_unary();
        return u;
    }
    return parse_postfix();
}

static AST *make_bin(int op, AST *l, AST *r)
{
    AST *b = js_new_ast(A_BIN);

    b->op = (UINT8)op; b->a = l; b->b = r;
    return b;
}

static AST *parse_mul(void)
{
    AST *e = parse_unary();

    while (js_tok.t == '*' || js_tok.t == '/' || js_tok.t == '%') {
        int op = js_tok.t == '*' ? OP_MUL : js_tok.t == '/' ? OP_DIV : OP_MOD;

        js_next();
        e = make_bin(op, e, parse_unary());
    }
    return e;
}

static AST *parse_add(void)
{
    AST *e = parse_mul();

    while (js_tok.t == '+' || js_tok.t == '-') {
        int op = js_tok.t == '+' ? OP_ADD : OP_SUB;

        js_next();
        e = make_bin(op, e, parse_mul());
    }
    return e;
}

static AST *parse_rel(void)
{
    AST *e = parse_add();

    while (js_tok.t == '<' || js_tok.t == '>' || js_tok.t == TOK_LE || js_tok.t == TOK_GE) {
        int op = js_tok.t == '<' ? OP_LT : js_tok.t == '>' ? OP_GT : js_tok.t == TOK_LE ? OP_LE : OP_GE;

        js_next();
        e = make_bin(op, e, parse_add());
    }
    return e;
}

static AST *parse_eq(void)
{
    AST *e = parse_rel();

    while (js_tok.t == TOK_EQEQ || js_tok.t == TOK_NEQ || js_tok.t == TOK_SEQ || js_tok.t == TOK_SNE) {
        int op = js_tok.t == TOK_EQEQ ? OP_EQ : js_tok.t == TOK_NEQ ? OP_NE : js_tok.t == TOK_SEQ ? OP_SEQ : OP_SNE;

        js_next();
        e = make_bin(op, e, parse_rel());
    }
    return e;
}

static AST *parse_and(void)
{
    AST *e = parse_eq();

    while (js_accept(TOK_AND)) e = make_bin(OP_AND, e, parse_eq());
    return e;
}

static AST *parse_or(void)
{
    AST *e = parse_and();

    while (js_accept(TOK_OR)) e = make_bin(OP_OR, e, parse_and());
    return e;
}

static AST *parse_ternary(void)
{
    AST *e = parse_or();

    if (js_accept('?')) {
        AST *c = js_new_ast(A_COND);

        c->a = e;
        c->b = parse_assign();
        js_expect(':');
        c->c = parse_assign();
        return c;
    }
    return e;
}

static AST *parse_assign(void)
{
    AST *e = parse_ternary();

    if (js_parse_err) return e;
    int op = -1;

    if (js_tok.t == '=') op = OP_ASSIGN;
    else if (js_tok.t == TOK_ADDEQ) op = OP_ADDEQ;
    else if (js_tok.t == TOK_SUBEQ) op = OP_SUBEQ;
    else if (js_tok.t == TOK_MULEQ) op = OP_MULEQ;
    else if (js_tok.t == TOK_DIVEQ) op = OP_DIVEQ;
    else if (js_tok.t == TOK_MODEQ) op = OP_MODEQ;
    if (op >= 0) {
        js_next();
        AST *a = js_new_ast(A_ASSIGN);

        a->op = (UINT8)op;
        a->a = e;
        a->b = parse_assign();
        return a;
    }
    return e;
}

static AST *parse_expr(void)
{
    AST *e = parse_assign();

    if (js_tok.t != ',') return e;
    AST *s = js_new_ast(A_SEQ);

    s->a = e;
    AST **tail = &s->b;

    while (js_accept(',')) {
        AST *x = parse_assign();

        *tail = x;
        tail = &x->next;
    }
    return s;
}

static AST *parse_var_decl(int need_semi)
{
    AST *v = js_new_ast(A_VAR);
    AST **tail = &v->a;

    /* var/let/const already consumed by caller */
    for (;;) {
        if (js_tok.t != TK_ID) { js_set_err("bad var name"); break; }
        AST *d = js_new_ast(A_VAR);

        d->name = js_tok.s;
        js_next();
        d->flag = 1;
        if (js_accept('=')) d->a = parse_assign();
        *tail = d;
        tail = &d->next;
        if (!js_accept(',')) break;
    }
    if (need_semi) js_accept(';');
    return v;
}

static AST *parse_stmt(void)
{
    if (js_parse_err) return 0;
    if (js_accept(';')) return js_new_ast(A_EMPTY);
    if (js_tok.t == '{') return parse_block();
    if (js_kw("var") || js_kw("let") || js_kw("const")) {
        js_next();
        return parse_var_decl(1);
    }
    if (js_kw("function")) {
        js_next();
        AST *f = js_new_ast(A_FUNC);

        if (js_tok.t != TK_ID) { js_set_err("function name missing"); return 0; }
        f->name = js_tok.s;
        js_next();
        parse_param_list(f->params, &f->nparams);
        f->a = parse_block();
        return f;
    }
    if (js_kw("if")) {
        js_next();
        js_expect('(');
        AST *i = js_new_ast(A_IF);

        i->a = parse_expr();
        js_expect(')');
        i->b = parse_stmt();
        if (js_kw("else")) { js_next(); i->c = parse_stmt(); }
        return i;
    }
    if (js_kw("while")) {
        js_next();
        js_expect('(');
        AST *w = js_new_ast(A_WHILE);

        w->a = parse_expr();
        js_expect(')');
        w->b = parse_stmt();
        return w;
    }
    if (js_kw("for")) {
        js_next();
        js_expect('(');
        AST *f = js_new_ast(A_FOR);
        AST *init = 0;

        if (js_tok.t == ';') { js_next(); }
        else if (js_kw("var") || js_kw("let") || js_kw("const")) {
            js_next();
            init = parse_var_decl(0);
            js_expect(';');
        } else {
            init = parse_expr();
            js_expect(';');
        }
        f->a = init;
        if (js_tok.t != ';') f->b = parse_expr();
        js_expect(';');
        if (js_tok.t != ')') f->c = parse_expr();
        js_expect(')');
        f->d = parse_stmt();
        return f;
    }
    if (js_kw("return")) {
        js_next();
        AST *r = js_new_ast(A_RETURN);

        if (js_tok.t != ';' && js_tok.t != '}' && js_tok.t != TK_EOF && js_tok.t != 0)
            r->a = parse_expr();
        js_accept(';');
        return r;
    }
    if (js_kw("break")) { js_next(); js_accept(';'); return js_new_ast(A_BREAK); }
    if (js_kw("continue")) { js_next(); js_accept(';'); return js_new_ast(A_CONTINUE); }
    if (js_kw("throw")) { js_next(); (void)parse_expr(); js_accept(';'); js_set_err("throw"); return 0; }
    {
        AST *e = parse_expr();

        js_accept(';');
        AST *s = js_new_ast(A_EXPR);

        s->a = e;
        return s;
    }
}

static AST *js_parse_program(const char *src, UINT32 len)
{
    js_src = src;
    js_src_len = len;
    js_pos = 0;
    js_parse_err = 0;
    js_errmsg[0] = 0;
    js_next();
    AST *head = 0, **tail = &head;

    while (!js_parse_err && js_tok.t != TK_EOF) {
        AST *s = parse_stmt();

        if (!s) break;
        *tail = s;
        tail = &s->next;
    }
    return head;
}

/* ---- runtime objects ---- */

enum {
    M_PUSH = 1, M_POP, M_SHIFT, M_UNSHIFT, M_JOIN, M_INDEXOF, M_FOREACH, M_MAP, M_FILTER,
    M_SLICE, M_CONCAT, M_REVERSE, M_SORT,
    M_CHARAT, M_CHARCODEAT, M_SUBSTRING, M_SUBSTR, M_TOUPPER, M_TOLOWER, M_TRIM, M_SPLIT,
    M_INCLUDES, M_STARTSWITH, M_ENDSWITH, M_REPLACE, M_REPEAT,
    M_CONSOLE_LOG, M_CONSOLE_ERR,
    M_MATH_FLOOR, M_MATH_CEIL, M_MATH_ROUND, M_MATH_ABS, M_MATH_MIN, M_MATH_MAX,
    M_MATH_POW, M_MATH_SQRT, M_MATH_RANDOM,
    M_DOM_APPEND, M_DOM_REMOVE_CHILD, M_DOM_INSERT_BEFORE, M_DOM_REMOVE,
    M_DOM_GETATTR, M_DOM_SETATTR, M_DOM_REMATTR, M_DOM_QS, M_DOM_QSA, M_DOM_GETTAG,
    M_DOM_GETCLASS, M_DOM_ADDLISTENER, M_DOM_REMLISTENER, M_DOM_CLICK, M_DOM_FOCUS,
    M_DOM_CONTAINS, M_DOM_CLOSEST, M_DOM_MATCHES, M_DOM_REPLACE_CHILDREN,
    M_DOC_GETID, M_DOC_CREATE, M_DOC_CREATETEXT, M_DOC_WRITE, M_DOC_WRITELN,
    M_CLASS_ADD, M_CLASS_REMOVE, M_CLASS_TOGGLE, M_CLASS_CONTAINS,
    M_WIN_ALERT, M_WIN_SETTIMEOUT, M_WIN_SETINTERVAL, M_WIN_CLEARTIMEOUT,
    M_WIN_CLEARINTERVAL, M_EVENT_PREVENT, M_EVENT_STOP,
    M_G_PARSEINT, M_G_PARSEFLOAT, M_G_ISNAN, M_G_ENCODE, M_G_DECODE,
    M_DOC_ADDLISTENER, M_G_DATE_NOW, M_G_STRING, M_G_NUMBER, M_G_BOOLEAN, M_G_ARRAY
};

static JVal js_native_dispatch(JObj *f, JVal thisv, JVal *args, int nargs);

static JObj *js_make_native(int id)
{
    JObj *o = js_new_obj(JK_NATIVE);

    if (!o) return 0;
    o->native = js_native_dispatch;
    o->native_id = id;
    return o;
}

static JVal js_call_val(JVal fn, JVal thisv, JVal *args, int nargs);

static JVal js_get_prop(JVal obj, const char *name);
static void js_set_prop(JVal obj, const char *name, JVal val);

static JObj *js_dom_wrapper(BNode *n)
{
    if (!n) return 0;
    if (n->js_wrapper) return (JObj *)n->js_wrapper;
    JObj *o = js_new_obj(n->type == NODE_DOC ? JK_DOC : JK_DOM);

    if (!o) return 0;
    o->node = n;
    n->js_wrapper = (void *)o;
    return o;
}

static JVal js_dom_val(BNode *n)
{
    if (!n) return jv_null();
    return jv_obj(js_dom_wrapper(n));
}

static JVal js_to_string(JVal v);
static JVal js_str_concat(JVal a, JVal b);
static INT64 js_to_number(JVal v);
static int js_truthy(JVal v);

static JVal js_array_new(int cap)
{
    JObj *a = js_new_obj(JK_ARRAY);

    if (!a) return jv_undef();
    if (cap < 4) cap = 4;
    a->items = (JVal *)b_arena_alloc((UINT32)cap * sizeof(JVal));
    if (!a->items) return jv_undef();
    a->cap = cap;
    a->len = 0;
    return jv_obj(a);
}

static void js_array_push(JVal av, JVal v)
{
    if (av.k != 5) return;
    JObj *a = (JObj *)av.p;

    if (a->kind != JK_ARRAY) return;
    if (a->len >= a->cap) {
        int ncap = a->cap * 2;
        JVal *ni = (JVal *)b_arena_alloc((UINT32)ncap * sizeof(JVal));

        if (!ni) return;
        for (int i = 0; i < a->len; i++) ni[i] = a->items[i];
        a->items = ni;
        a->cap = ncap;
    }
    a->items[a->len++] = v;
}

static JProp *js_prop_find(JObj *o, const char *name)
{
    for (JProp *p = o ? o->props : 0; p; p = p->next) {
        if (b_streq(p->name, name)) return p;
    }
    return 0;
}

static void js_prop_set(JObj *o, const char *name, JVal v)
{
    if (!o) return;
    JProp *p = js_prop_find(o, name);

    if (p) { p->v = v; return; }
    p = (JProp *)b_arena_alloc(sizeof(JProp));
    if (!p) return;
    p->name = b_strdup(name);
    p->v = v;
    p->next = o->props;
    o->props = p;
}

static void js_prop_del(JObj *o, const char *name)
{
    JProp **pp = &o->props;

    while (*pp) {
        if (b_streq((*pp)->name, name)) { *pp = (*pp)->next; return; }
        pp = &(*pp)->next;
    }
}

static int js_str_eq(JStr *a, JStr *b)
{
    if (!a || !b) return a == b;
    if (a->len != b->len) return 0;
    for (UINT32 i = 0; i < a->len; i++) if (a->s[i] != b->s[i]) return 0;
    return 1;
}

static int js_str_cmp(JStr *a, JStr *b)
{
    UINT32 n = a->len < b->len ? a->len : b->len;

    for (UINT32 i = 0; i < n; i++) {
        unsigned char x = (unsigned char)a->s[i], y = (unsigned char)b->s[i];

        if (x != y) return (int)x - (int)y;
    }
    return (int)a->len - (int)b->len;
}

static INT64 js_to_number(JVal v)
{
    if (v.k == 3) return v.num;
    if (v.k == 2) return v.num ? 1 : 0;
    if (v.k == 1) return 0;
    if (v.k == 4) {
        JStr *st = (JStr *)v.p;
        const char *s = st->s;
        UINT32 i = 0;
        int neg = 0;

        while (i < st->len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n')) i++;
        if (i < st->len && s[i] == '-') { neg = 1; i++; }
        else if (i < st->len && s[i] == '+') i++;
        INT64 n = 0;
        int got = 0;

        while (i < st->len && s[i] >= '0' && s[i] <= '9') { n = n * 10 + (s[i] - '0'); i++; got = 1; }
        if (!got) return 0;
        return neg ? -n : n;
    }
    return 0;
}

static JVal js_to_string(JVal v)
{
    if (v.k == 4) return v;
    if (v.k == 0) return jv_cstr("undefined");
    if (v.k == 1) return jv_cstr("null");
    if (v.k == 2) return jv_cstr(v.num ? "true" : "false");
    if (v.k == 3) {
        char buf[32];

        js_num_str(v.num, buf);
        return jv_cstr(buf);
    }
    if (v.k == 5) {
        JObj *o = (JObj *)v.p;

        if (o->kind == JK_ARRAY) {
            JVal r = jv_cstr("");

            for (int i = 0; i < o->len; i++) {
                if (i) r = js_str_concat(r, jv_cstr(","));
                r = js_str_concat(r, o->items[i]);
            }
            return r;
        }
        if (o->kind == JK_FUNC || o->kind == JK_NATIVE) return jv_cstr("function () { [native code] }");
        return jv_cstr("[object Object]");
    }
    return jv_cstr("");
}

static int js_truthy(JVal v)
{
    if (v.k == 0 || v.k == 1) return 0;
    if (v.k == 2) return v.num != 0;
    if (v.k == 3) return v.num != 0;
    if (v.k == 4) return ((JStr *)v.p)->len != 0;
    return 1;
}

static JVal js_str_concat(JVal a, JVal b)
{
    JVal sa = js_to_string(a), sb = js_to_string(b);
    JStr *x = (JStr *)sa.p, *y = (JStr *)sb.p;
    JStr *r = js_mkstr("", 0);

    if (!r) return jv_undef();
    char *buf = (char *)b_arena_alloc(x->len + y->len + 1);

    if (!buf) return jv_undef();
    for (UINT32 i = 0; i < x->len; i++) buf[i] = x->s[i];
    for (UINT32 i = 0; i < y->len; i++) buf[x->len + i] = y->s[i];
    buf[x->len + y->len] = 0;
    r->s = buf;
    r->len = x->len + y->len;
    JVal rv = jv_undef();

    rv.k = 4; rv.p = r;
    return rv;
}

/* CSS property names for style object */
static const char *js_style_prop(const char *name, char *out, UINT32 cap)
{
    if (b_streq(name, "backgroundColor")) return "background-color";
    if (b_streq(name, "fontSize")) return "font-size";
    if (b_streq(name, "fontWeight")) return "font-weight";
    if (b_streq(name, "fontStyle")) return "font-style";
    if (b_streq(name, "textAlign")) return "text-align";
    if (b_streq(name, "textDecoration")) return "text-decoration";
    if (b_streq(name, "marginTop")) return "margin-top";
    if (b_streq(name, "marginBottom")) return "margin-bottom";
    if (b_streq(name, "paddingLeft")) return "padding-left";
    if (b_streq(name, "paddingRight")) return "padding-right";
    if (b_streq(name, "whiteSpace")) return "white-space";
    if (b_streq(name, "width")) return "width";
    if (b_streq(name, "height")) return "height";
    if (b_streq(name, "color")) return "color";
    if (b_streq(name, "display")) return "display";
    if (b_streq(name, "visibility")) return "visibility";
    if (b_streq(name, "opacity")) return "opacity";
    if (b_streq(name, "margin")) return "margin";
    if (b_streq(name, "padding")) return "padding";
    return 0;
}

static void js_style_set(BNode *n, const char *prop, const char *val)
{
    if (!n) return;
    BDecl *d = n->js_style;

    while (d) {
        if (b_streq(d->prop, prop)) { d->val = b_strdup(val); return; }
        d = d->next;
    }
    d = (BDecl *)b_arena_alloc(sizeof(BDecl));
    if (!d) return;
    d->prop = b_strdup(prop);
    d->val = b_strdup(val);
    d->next = n->js_style;
    n->js_style = d;
}

static const char *js_style_get(BNode *n, const char *prop)
{
    for (BDecl *d = n ? n->js_style : 0; d; d = d->next) {
        if (b_streq(d->prop, prop)) return d->val;
    }
    return "";
}


static void js_collect_tag(BNode *root, const char *tag, JVal arr)
{
    for (BNode *c = root ? root->first : 0; c; c = c->next) {
        if (c->type == NODE_ELEM) {
            if (b_streq(tag, "*") || b_streq(c->tag, tag)) js_array_push(arr, js_dom_val(c));
            js_collect_tag(c, tag, arr);
        }
    }
}

static void js_collect_class(BNode *root, const char *cls, JVal arr)
{
    for (BNode *c = root ? root->first : 0; c; c = c->next) {
        if (c->type == NODE_ELEM) {
            if (css_class_has(c, cls)) js_array_push(arr, js_dom_val(c));
            js_collect_class(c, cls, arr);
        }
    }
}

static BNode *js_qs_walk(BNode *n, BRule *r)
{
    for (BNode *c = n ? n->first : 0; c; c = c->next) {
        if (c->type == NODE_ELEM) {
            if (css_match_rule(c, r)) return c;
            BNode *hit = js_qs_walk(c, r);

            if (hit) return hit;
        }
    }
    return 0;
}

static void js_qsa_walk(BNode *n, BRule *r, JVal arr)
{
    for (BNode *c = n ? n->first : 0; c; c = c->next) {
        if (c->type == NODE_ELEM) {
            if (css_match_rule(c, r)) js_array_push(arr, js_dom_val(c));
            js_qsa_walk(c, r, arr);
        }
    }
}

static BNode *js_query_one(BNode *root, const char *sel)
{
    BRule r;
    UINT32 len = b_strlen(sel);

    b_zero(&r, sizeof r);
    if (!css_parse_selector(sel, len, &r)) return 0;
    return js_qs_walk(root, &r);
}

static JVal js_query_all(BNode *root, const char *sel)
{
    JVal arr = js_array_new(8);
    BRule r;
    UINT32 len = b_strlen(sel);

    b_zero(&r, sizeof r);
    if (css_parse_selector(sel, len, &r)) js_qsa_walk(root, &r, arr);
    return arr;
}

static void js_append_dom(BNode *parent, BNode *child)
{
    if (!parent || !child) return;
    if (child->parent) dom_remove(child);
    dom_append(parent, child);
}

/* listeners */
typedef struct BListener {
    BNode *node;
    UINT8 target;                /* 0 node, 1 document, 2 window */
    char event[20];
    JVal fn;
    struct BListener *next;
} BListener;

static BListener *js_listeners;

static void js_add_listener(BNode *node, UINT8 target, const char *ev, JVal fn)
{
    BListener *l = js_listeners;

    while (l) {
        if (l->node == node && l->target == target && b_streq(l->event, ev) &&
            l->fn.k == fn.k && l->fn.p == fn.p)
            return;
        l = l->next;
    }
    l = (BListener *)b_arena_alloc(sizeof(BListener));
    if (!l) return;
    l->node = node;
    l->target = target;
    int i = 0;

    for (; ev && ev[i] && i < 19; i++) l->event[i] = ev[i];
    l->event[i] = 0;
    l->fn = fn;
    l->next = js_listeners;
    js_listeners = l;
}

static void js_remove_listener(BNode *node, UINT8 target, const char *ev, JVal fn)
{
    BListener **pp = &js_listeners;

    while (*pp) {
        BListener *l = *pp;

        if (l->node == node && l->target == target && b_streq(l->event, ev) &&
            l->fn.k == fn.k && l->fn.p == fn.p) {
            *pp = l->next;
            return;
        }
        pp = &l->next;
    }
}

/* timers */
typedef struct BTimer {
    UINT8 active, interval;
    UINT64 due, period;
    JVal fn;
    JVal args[3];
    int nargs;
    int id;
} BTimer;

static BTimer btims[32];
static int btimer_next_id = 1;

static int js_process_timers(void);

/* ---- expression evaluation ---- */

static JVal js_eval_expr(AST *e);
static int js_exec_list(AST *list, JScope *sc);

static JScope *js_scope_new(JScope *parent)
{
    JScope *s = (JScope *)b_arena_alloc(sizeof(JScope));

    if (s) s->parent = parent;
    return s;
}

static JBinding *js_bind_find(JScope *sc, const char *name)
{
    for (JScope *s = sc; s; s = s->parent) {
        for (JBinding *b = s->vars; b; b = b->next) {
            if (b_streq(b->name, name)) return b;
        }
    }
    return 0;
}

static void js_bind_local(JScope *sc, const char *name, JVal v)
{
    for (JBinding *b = sc->vars; b; b = b->next) {
        if (b_streq(b->name, name)) { b->v = v; return; }
    }
    JBinding *b = (JBinding *)b_arena_alloc(sizeof(JBinding));

    if (!b) return;
    b->name = b_strdup(name);
    b->v = v;
    b->next = sc->vars;
    sc->vars = b;
}

static void js_define_var(JScope *sc, const char *name, JVal v)
{
    js_bind_local(sc, name, v);
    if (sc == js_global_scope && js_global_obj) js_prop_set(js_global_obj, name, v);
}


static void js_assign_var(const char *name, JVal v)
{
    for (JScope *s = js_cur_scope; s; s = s->parent) {
        for (JBinding *b = s->vars; b; b = b->next) {
            if (b_streq(b->name, name)) {
                b->v = v;
                if (s == js_global_scope && js_global_obj) js_prop_set(js_global_obj, name, v);
                return;
            }
        }
    }
    js_define_var(js_global_scope, name, v);
}

static void js_hoist(AST *list, JScope *sc)
{
    for (AST *s = list; s; s = s->next) {
        if (s->t == A_FUNC && s->name) {
            JObj *f = js_new_obj(JK_FUNC);

            f->body = s->a;
            f->nparams = s->nparams;
            for (int i = 0; i < s->nparams; i++) f->params[i] = s->params[i];
            f->name = s->name;
            f->closure = sc;
            js_define_var(sc, s->name, jv_obj(f));
        } else if (s->t == A_VAR) {
            for (AST *d = s->a; d; d = d->next) {
                if (d->name && !js_bind_find(sc, d->name)) js_define_var(sc, d->name, jv_undef());
            }
        } else if (s->t == A_BLOCK) {
            js_hoist(s->a, sc);
        } else if (s->t == A_IF) {
            js_hoist(s->b, sc);
            js_hoist(s->c, sc);
        }
    }
}

/* returns 0 normal, 1 return, 2 break, 3 continue */
static JVal js_last_ret;
static int js_completion;

static JVal js_call_val(JVal fn, JVal thisv, JVal *args, int nargs)
{
    if (fn.k != 5) { js_set_err("not a function"); return jv_undef(); }
    JObj *f = (JObj *)fn.p;

    if (f->kind == JK_NATIVE) return f->native(f, thisv, args, nargs);
    if (f->kind != JK_FUNC) { js_set_err("not a function"); return jv_undef(); }
    if (js_depth > 40) { js_set_err("stack overflow"); return jv_undef(); }
    js_depth++;
    JScope *sc = js_scope_new(f->closure ? f->closure : js_global_scope);

    for (int i = 0; i < f->nparams; i++) {
        js_bind_local(sc, f->params[i], i < nargs ? args[i] : jv_undef());
    }
    js_bind_local(sc, "arguments", js_array_new(nargs + 1));
    JBinding *ab = js_bind_find(sc, "arguments");

    if (ab && ab->v.k == 5) for (int i = 0; i < nargs; i++) js_array_push(ab->v, args[i]);
    if (f->name && js_bind_find(sc, f->name) == 0) js_bind_local(sc, f->name, fn);
    JVal saved_this = js_this_cur;
    int saved_comp = js_completion;
    JVal saved_ret = js_last_ret;
    JScope *saved_scope = js_cur_scope;

    js_this_cur = thisv;
    js_cur_scope = sc;
    js_completion = 0;
    js_last_ret = jv_undef();
    if (f->arrow) js_this_cur = saved_this;
    js_hoist(f->body && f->body->t == A_BLOCK ? f->body->a : f->body, sc);
    if (f->body) {
        if (f->body->t == A_BLOCK) js_exec_list(f->body->a, sc);
        else {
            JVal r = js_eval_expr(f->body);

            js_last_ret = r;
            js_completion = 1;
        }
    }
    JVal ret = js_completion == 1 ? js_last_ret : jv_undef();

    js_this_cur = saved_this;
    js_cur_scope = saved_scope;
    js_completion = saved_comp;
    js_last_ret = saved_ret;
    js_depth--;
    return ret;
}

static int js_equal(JVal a, JVal b, int strict)
{
    if (strict) {
        if (a.k != b.k) return 0;
        if (a.k == 0 || a.k == 1) return 1;
        if (a.k == 2 || a.k == 3) return a.num == b.num;
        if (a.k == 4) return js_str_eq((JStr *)a.p, (JStr *)b.p);
        return a.p == b.p;
    }
    if (a.k == b.k) return js_equal(a, b, 1);
    if ((a.k == 0 && b.k == 1) || (a.k == 1 && b.k == 0)) return 1;
    if (a.k == 2 || a.k == 3 || b.k == 2 || b.k == 3 || a.k == 4 || b.k == 4) {
        if (a.k == 4 && b.k == 4) return js_str_eq((JStr *)a.p, (JStr *)b.p);
        return js_to_number(a) == js_to_number(b);
    }
    return 0;
}

static JVal js_eval_bin_op(int op, JVal a, JVal b)
{
    switch (op) {
    case OP_ADD:
        if (a.k == 4 || b.k == 4) return js_str_concat(a, b);
        return jv_num(js_to_number(a) + js_to_number(b));
    case OP_SUB: return jv_num(js_to_number(a) - js_to_number(b));
    case OP_MUL: return jv_num(js_to_number(a) * js_to_number(b));
    case OP_DIV: { INT64 d = js_to_number(b); INT64 n = js_to_number(a); return jv_num(d ? n / d : 0); }
    case OP_MOD: { INT64 d = js_to_number(b); INT64 n = js_to_number(a); return jv_num(d ? n % d : 0); }
    case OP_EQ: return jv_bool(js_equal(a, b, 0));
    case OP_NE: return jv_bool(!js_equal(a, b, 0));
    case OP_SEQ: return jv_bool(js_equal(a, b, 1));
    case OP_SNE: return jv_bool(!js_equal(a, b, 1));
    case OP_LT:
    case OP_GT:
    case OP_LE:
    case OP_GE: {
        int c;

        if (a.k == 4 && b.k == 4) c = js_str_cmp((JStr *)a.p, (JStr *)b.p);
        else {
            INT64 x = js_to_number(a), y = js_to_number(b);

            c = x < y ? -1 : x > y ? 1 : 0;
        }
        if (op == OP_LT) return jv_bool(c < 0);
        if (op == OP_GT) return jv_bool(c > 0);
        if (op == OP_LE) return jv_bool(c <= 0);
        return jv_bool(c >= 0);
    }
    default: return jv_undef();
    }
}

static int js_num_arg(JVal *args, int nargs, int idx, int def, int *ok)
{
    if (idx >= nargs) { if (ok) *ok = 0; return def; }
    if (ok) *ok = 1;
    return (int)js_to_number(args[idx]);
}

static JVal js_builtin_math(JVal *args, int nargs, int id)
{
    INT64 a = nargs > 0 ? js_to_number(args[0]) : 0;
    INT64 b = nargs > 1 ? js_to_number(args[1]) : 0;

    switch (id) {
    case M_MATH_FLOOR: return jv_num(a);
    case M_MATH_CEIL: return jv_num(a);
    case M_MATH_ROUND: return jv_num(a);
    case M_MATH_ABS: return jv_num(a < 0 ? -a : a);
    case M_MATH_MIN: {
        INT64 m = nargs > 0 ? js_to_number(args[0]) : 0;

        for (int i = 1; i < nargs; i++) { INT64 v = js_to_number(args[i]); if (v < m) m = v; }
        return jv_num(m);
    }
    case M_MATH_MAX: {
        INT64 m = nargs > 0 ? js_to_number(args[0]) : 0;

        for (int i = 1; i < nargs; i++) { INT64 v = js_to_number(args[i]); if (v > m) m = v; }
        return jv_num(m);
    }
    case M_MATH_POW: {
        INT64 r = 1;

        if (b < 0) return jv_num(0);
        for (INT64 i = 0; i < b && i < 64; i++) r *= a;
        return jv_num(r);
    }
    case M_MATH_SQRT: {
        if (a <= 0) return jv_num(0);
        INT64 r = 0;

        while ((r + 1) * (r + 1) <= a && r < 100000) r++;
        return jv_num(r);
    }
    case M_MATH_RANDOM: return jv_num((ticks * 1103515245u + 12345u) % 100);
    }
    return jv_undef();
}

static JVal js_str_method(JStr *st, int id, JVal *args, int nargs)
{
    const char *s = st->s;
    UINT32 len = st->len;

    switch (id) {
    case M_CHARAT: { int i = js_num_arg(args, nargs, 0, 0, 0); return (i >= 0 && (UINT32)i < len) ? jv_str(s + i, 1) : jv_cstr(""); }
    case M_CHARCODEAT: { int i = js_num_arg(args, nargs, 0, 0, 0); return jv_num((i >= 0 && (UINT32)i < len) ? (UINT8)s[i] : 0); }
    case M_INDEXOF: {
        if (nargs < 1) return jv_num(-1);
        JVal sv = js_to_string(args[0]);
        JStr *needle = (JStr *)sv.p;

        for (UINT32 i = 0; i + needle->len <= len; i++) {
            if (b_strncmp(s + i, needle->s, needle->len) == 0) return jv_num((INT64)i);
        }
        return jv_num(-1);
    }
    case M_SUBSTRING:
    case M_SUBSTR:
    case M_SLICE: {
        int start = js_num_arg(args, nargs, 0, 0, 0);
        int end = nargs > 1 ? (int)js_to_number(args[1]) : (int)len;

        if (start < 0) start = (int)len + start;
        if (end < 0) end = (int)len + end;
        if (start < 0) start = 0;
        if (start > (int)len) start = (int)len;
        if (end < start) end = start;
        if (end > (int)len) end = (int)len;
        return jv_str(s + start, (UINT32)(end - start));
    }
    case M_TOUPPER:
    case M_TOLOWER: {
        char *buf = (char *)b_arena_alloc(len + 1);

        if (!buf) return jv_cstr("");
        for (UINT32 i = 0; i < len; i++) {
            char c = s[i];

            if (id == M_TOUPPER && c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (id == M_TOLOWER && c >= 'A' && c <= 'Z') c = (char)(c + 32);
            buf[i] = c;
        }
        buf[len] = 0;
        return jv_str(buf, len);
    }
    case M_TRIM: {
        UINT32 a = 0, b = len;

        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r')) b--;
        return jv_str(s + a, b - a);
    }
    case M_SPLIT: {
        JVal arr = js_array_new(8);

        if (nargs < 1) { js_array_push(arr, jv_str(s, len)); return arr; }
        JVal sv = js_to_string(args[0]);
        JStr *sep = (JStr *)sv.p;

        if (sep->len == 0) { js_array_push(arr, jv_str(s, len)); return arr; }
        UINT32 start = 0;

        for (UINT32 i = 0; i + sep->len <= len;) {
            if (b_strncmp(s + i, sep->s, sep->len) == 0) {
                js_array_push(arr, jv_str(s + start, i - start));
                i += sep->len;
                start = i;
            } else i++;
        }
        js_array_push(arr, jv_str(s + start, len - start));
        return arr;
    }
    case M_INCLUDES:
    case M_STARTSWITH:
    case M_ENDSWITH: {
        if (nargs < 1) return jv_bool(0);
        JVal sv = js_to_string(args[0]);
        JStr *n = (JStr *)sv.p;

        if (id == M_STARTSWITH) return jv_bool(n->len <= len && b_strncmp(s, n->s, n->len) == 0);
        if (id == M_ENDSWITH) return jv_bool(n->len <= len && b_strncmp(s + len - n->len, n->s, n->len) == 0);
        for (UINT32 i = 0; i + n->len <= len; i++) if (b_strncmp(s + i, n->s, n->len) == 0) return jv_bool(1);
        return jv_bool(0);
    }
    case M_REPLACE: {
        if (nargs < 2) return jv_str(s, len);
        JVal fv = js_to_string(args[0]), tv = js_to_string(args[1]);
        JStr *f = (JStr *)fv.p, *t = (JStr *)tv.p;
        const char *pos = 0;

        for (UINT32 i = 0; i + f->len <= len; i++) {
            if (b_strncmp(s + i, f->s, f->len) == 0) { pos = s + i; break; }
        }
        if (!pos) return jv_str(s, len);
        UINT32 pre = (UINT32)(pos - s);
        UINT32 total = pre + t->len + (len - pre - f->len);
        char *buf = (char *)b_arena_alloc(total + 1);

        if (!buf) return jv_str(s, len);
        for (UINT32 i = 0; i < pre; i++) buf[i] = s[i];
        for (UINT32 i = 0; i < t->len; i++) buf[pre + i] = t->s[i];
        for (UINT32 i = pre + f->len; i < len; i++) buf[pre + t->len + (i - pre - f->len)] = s[i];
        buf[total] = 0;
        return jv_str(buf, total);
    }
    case M_REPEAT: {
        int n = js_num_arg(args, nargs, 0, 0, 0);

        if (n <= 0) return jv_cstr("");
        if ((UINT64)n * len > 65536) n = (int)(65536 / (len ? len : 1));
        char *buf = (char *)b_arena_alloc((UINT32)n * len + 1);

        if (!buf) return jv_cstr("");
        for (int k = 0; k < n; k++) for (UINT32 i = 0; i < len; i++) buf[k * (int)len + (int)i] = s[i];
        buf[(UINT32)n * len] = 0;
        return jv_str(buf, (UINT32)n * len);
    }
    }
    return jv_undef();
}



static JVal js_arr_index(JVal av, int idx)
{
    if (av.k != 5) return jv_undef();
    JObj *a = (JObj *)av.p;

    if (a->kind != JK_ARRAY || idx < 0 || idx >= a->len) return jv_undef();
    return a->items[idx];
}

static void js_arr_set_index(JVal av, int idx, JVal v)
{
    if (av.k != 5) return;
    JObj *a = (JObj *)av.p;

    if (a->kind != JK_ARRAY) return;
    if (idx < 0) return;
    while (a->len <= idx) js_array_push(av, jv_undef());
    a->items[idx] = v;
}

static const char *js_tag_upper(BNode *n, char *buf)
{
    int i = 0;

    for (; n && n->tag && n->tag[i] && i < 30; i++) {
        char c = n->tag[i];

        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        buf[i] = c;
    }
    buf[i] = 0;
    return buf;
}

static int js_is_digits(const char *s)
{
    if (!s || !*s) return 0;
    for (int i = 0; s[i]; i++) if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

static int js_method_for_string(const char *name)
{
    if (b_streq(name, "charAt")) return M_CHARAT;
    if (b_streq(name, "charCodeAt")) return M_CHARCODEAT;
    if (b_streq(name, "indexOf")) return M_INDEXOF;
    if (b_streq(name, "substring")) return M_SUBSTRING;
    if (b_streq(name, "substr")) return M_SUBSTR;
    if (b_streq(name, "slice")) return M_SLICE;
    if (b_streq(name, "toUpperCase")) return M_TOUPPER;
    if (b_streq(name, "toLowerCase")) return M_TOLOWER;
    if (b_streq(name, "trim")) return M_TRIM;
    if (b_streq(name, "split")) return M_SPLIT;
    if (b_streq(name, "includes")) return M_INCLUDES;
    if (b_streq(name, "startsWith")) return M_STARTSWITH;
    if (b_streq(name, "endsWith")) return M_ENDSWITH;
    if (b_streq(name, "replace")) return M_REPLACE;
    if (b_streq(name, "repeat")) return M_REPEAT;
    return 0;
}

static int js_method_for_array(const char *name)
{
    if (b_streq(name, "push")) return M_PUSH;
    if (b_streq(name, "pop")) return M_POP;
    if (b_streq(name, "shift")) return M_SHIFT;
    if (b_streq(name, "unshift")) return M_UNSHIFT;
    if (b_streq(name, "join")) return M_JOIN;
    if (b_streq(name, "indexOf")) return M_INDEXOF;
    if (b_streq(name, "forEach")) return M_FOREACH;
    if (b_streq(name, "map")) return M_MAP;
    if (b_streq(name, "filter")) return M_FILTER;
    if (b_streq(name, "slice")) return M_SLICE;
    if (b_streq(name, "concat")) return M_CONCAT;
    if (b_streq(name, "reverse")) return M_REVERSE;
    if (b_streq(name, "sort")) return M_SORT;
    return 0;
}

static int js_method_for_dom(const char *name)
{
    if (b_streq(name, "appendChild")) return M_DOM_APPEND;
    if (b_streq(name, "removeChild")) return M_DOM_REMOVE_CHILD;
    if (b_streq(name, "insertBefore")) return M_DOM_INSERT_BEFORE;
    if (b_streq(name, "remove")) return M_DOM_REMOVE;
    if (b_streq(name, "getAttribute")) return M_DOM_GETATTR;
    if (b_streq(name, "setAttribute")) return M_DOM_SETATTR;
    if (b_streq(name, "removeAttribute")) return M_DOM_REMATTR;
    if (b_streq(name, "querySelector")) return M_DOM_QS;
    if (b_streq(name, "querySelectorAll")) return M_DOM_QSA;
    if (b_streq(name, "getElementsByTagName")) return M_DOM_GETTAG;
    if (b_streq(name, "getElementsByClassName")) return M_DOM_GETCLASS;
    if (b_streq(name, "addEventListener")) return M_DOM_ADDLISTENER;
    if (b_streq(name, "removeEventListener")) return M_DOM_REMLISTENER;
    if (b_streq(name, "click")) return M_DOM_CLICK;
    if (b_streq(name, "focus")) return M_DOM_FOCUS;
    if (b_streq(name, "blur")) return M_DOM_FOCUS; /* handled by arg? simple no-op-ish */
    if (b_streq(name, "contains")) return M_DOM_CONTAINS;
    if (b_streq(name, "closest")) return M_DOM_CLOSEST;
    if (b_streq(name, "matches")) return M_DOM_MATCHES;
    if (b_streq(name, "replaceChildren")) return M_DOM_REPLACE_CHILDREN;
    return 0;
}

static int js_method_for_classlist(const char *name)
{
    if (b_streq(name, "add")) return M_CLASS_ADD;
    if (b_streq(name, "remove")) return M_CLASS_REMOVE;
    if (b_streq(name, "toggle")) return M_CLASS_TOGGLE;
    if (b_streq(name, "contains")) return M_CLASS_CONTAINS;
    return 0;
}

static int js_method_for_window(const char *name)
{
    if (b_streq(name, "alert")) return M_WIN_ALERT;
    if (b_streq(name, "setTimeout")) return M_WIN_SETTIMEOUT;
    if (b_streq(name, "setInterval")) return M_WIN_SETINTERVAL;
    if (b_streq(name, "clearTimeout")) return M_WIN_CLEARTIMEOUT;
    if (b_streq(name, "clearInterval")) return M_WIN_CLEARINTERVAL;
    if (b_streq(name, "parseInt")) return M_G_PARSEINT;
    if (b_streq(name, "parseFloat")) return M_G_PARSEFLOAT;
    if (b_streq(name, "isNaN")) return M_G_ISNAN;
    if (b_streq(name, "encodeURIComponent") || b_streq(name, "encodeURI")) return M_G_ENCODE;
    if (b_streq(name, "decodeURIComponent") || b_streq(name, "decodeURI")) return M_G_DECODE;
    return 0;
}

static JObj *js_style_obj(BNode *n)
{
    if (!n) return 0;
    if (n->js_style_obj) return (JObj *)n->js_style_obj;
    JObj *o = js_new_obj(JK_STYLE);

    if (!o) return 0;
    o->node = n;
    n->js_style_obj = (void *)o;
    return o;
}

static JObj *js_classlist_obj(BNode *n)
{
    if (!n) return 0;
    if (n->js_classlist_obj) return (JObj *)n->js_classlist_obj;
    JObj *o = js_new_obj(JK_CLASSLIST);

    if (!o) return 0;
    o->node = n;
    n->js_classlist_obj = (void *)o;
    return o;
}

static JVal js_dom_get(BNode *n, const char *name)
{
    if (!n) return jv_null();
    char up[32];
    const char *av;

    if (b_streq(name, "id")) return jv_cstr(dom_attr_val(n, "id") ? dom_attr_val(n, "id") : "");
    if (b_streq(name, "className") || b_streq(name, "class")) return jv_cstr(dom_attr_val(n, "class") ? dom_attr_val(n, "class") : "");
    if (b_streq(name, "classList")) return jv_obj(js_classlist_obj(n));
    if (b_streq(name, "tagName") || b_streq(name, "nodeName")) return jv_cstr(js_tag_upper(n, up));
    if (b_streq(name, "textContent") || b_streq(name, "innerText") || b_streq(name, "text")) {
        char *t = dom_text_content(n);

        return jv_cstr(t ? t : "");
    }
    if (b_streq(name, "innerHTML")) {
        char *h = dom_inner_html(n);

        return jv_cstr(h ? h : "");
    }
    if (b_streq(name, "value")) {
        if (n->has_input_val) return jv_cstr(n->input_val);
        av = dom_attr_val(n, "value");
        return jv_cstr(av ? av : "");
    }
    if (b_streq(name, "checked")) return jv_bool((n->checked || dom_attr(n, "checked")) ? 1 : 0);
    if (b_streq(name, "disabled")) return jv_bool(dom_attr(n, "disabled") ? 1 : 0);
    if (b_streq(name, "hidden")) return jv_bool(dom_attr(n, "hidden") ? 1 : 0);
    if (b_streq(name, "href")) return jv_cstr(dom_attr_val(n, "href") ? dom_attr_val(n, "href") : "");
    if (b_streq(name, "src")) return jv_cstr(dom_attr_val(n, "src") ? dom_attr_val(n, "src") : "");
    if (b_streq(name, "title")) return jv_cstr(dom_attr_val(n, "title") ? dom_attr_val(n, "title") : "");
    if (b_streq(name, "type")) return jv_cstr(dom_attr_val(n, "type") ? dom_attr_val(n, "type") : "");
    if (b_streq(name, "name")) return jv_cstr(dom_attr_val(n, "name") ? dom_attr_val(n, "name") : "");
    if (b_streq(name, "placeholder")) return jv_cstr(dom_attr_val(n, "placeholder") ? dom_attr_val(n, "placeholder") : "");
    if (b_streq(name, "alt")) return jv_cstr(dom_attr_val(n, "alt") ? dom_attr_val(n, "alt") : "");
    if (b_streq(name, "style")) return jv_obj(js_style_obj(n));
    if (b_streq(name, "parentNode") || b_streq(name, "parentElement")) {
        if (!n->parent) return jv_null();
        if (b_streq(name, "parentElement") && n->parent->type != NODE_ELEM) return jv_null();
        return js_dom_val(n->parent);
    }
    if (b_streq(name, "children") || b_streq(name, "childNodes")) {
        JVal arr = js_array_new(4);
        int elements = b_streq(name, "children");

        for (BNode *c = n->first; c; c = c->next) {
            if (elements && c->type != NODE_ELEM) continue;
            js_array_push(arr, js_dom_val(c));
        }
        return arr;
    }
    if (b_streq(name, "firstChild") || b_streq(name, "firstElementChild")) {
        BNode *c = n->first;
        int elem = b_streq(name, "firstElementChild");

        while (c && elem && c->type != NODE_ELEM) c = c->next;
        return c ? js_dom_val(c) : jv_null();
    }
    if (b_streq(name, "lastChild")) return n->last ? js_dom_val(n->last) : jv_null();
    if (b_streq(name, "nextSibling") || b_streq(name, "nextElementSibling")) {
        BNode *c = n->next;
        int elem = b_streq(name, "nextElementSibling");

        while (c && elem && c->type != NODE_ELEM) c = c->next;
        return c ? js_dom_val(c) : jv_null();
    }
    if (b_streq(name, "onclick")) return jv_cstr(dom_attr_val(n, "onclick") ? dom_attr_val(n, "onclick") : "");
    if (b_streq(name, "onchange")) return jv_cstr(dom_attr_val(n, "onchange") ? dom_attr_val(n, "onchange") : "");
    if (b_streq(name, "oninput")) return jv_cstr(dom_attr_val(n, "oninput") ? dom_attr_val(n, "oninput") : "");
    if (b_streq(name, "onsubmit")) return jv_cstr(dom_attr_val(n, "onsubmit") ? dom_attr_val(n, "onsubmit") : "");
    if (b_streq(name, "onload")) return jv_cstr(dom_attr_val(n, "onload") ? dom_attr_val(n, "onload") : "");
    int mid = js_method_for_dom(name);

    if (mid) return jv_obj(js_make_native(mid));
    if (b_streq(name, "dataset") || b_streq(name, "offsetWidth") || b_streq(name, "offsetHeight")) {
        if (b_streq(name, "dataset")) return jv_obj(js_new_obj(JK_PLAIN));
        return jv_num(0);
    }
    return jv_undef();
}

static void js_dom_set(BNode *n, const char *name, JVal val)
{
    if (!n) return;
    if (b_streq(name, "style")) {
        JVal sv = js_to_string(val);

        dom_set_attr(n, "style", ((JStr *)sv.p)->s);
        return;
    }
    if (b_streq(name, "textContent") || b_streq(name, "innerText")) {
        JVal sv = js_to_string(val);

        dom_set_text_content(n, ((JStr *)sv.p)->s);
        return;
    }
    if (b_streq(name, "innerHTML")) {
        JVal sv = js_to_string(val);
        JStr *st = (JStr *)sv.p;

        dom_clear_children(n);
        html_parse_fragment(n, st->s, st->len);
        return;
    }
    if (b_streq(name, "value")) {
        JVal sv = js_to_string(val);
        JStr *st = (JStr *)sv.p;
        UINT32 ln = st->len < 127 ? st->len : 127;

        for (UINT32 i = 0; i < ln; i++) n->input_val[i] = st->s[i];
        n->input_val[ln] = 0;
        n->has_input_val = 1;
        return;
    }
    if (b_streq(name, "checked")) { n->checked = js_truthy(val) ? 1 : 0; if (n->checked) dom_set_attr(n, "checked", "checked"); else dom_remove_attr(n, "checked"); return; }
    if (b_streq(name, "disabled")) { if (js_truthy(val)) dom_set_attr(n, "disabled", "disabled"); else dom_remove_attr(n, "disabled"); return; }
    if (b_streq(name, "hidden")) { if (js_truthy(val)) dom_set_attr(n, "hidden", "hidden"); else dom_remove_attr(n, "hidden"); return; }
    if (name[0] == 'o' && name[1] == 'n' && name[2]) {
        if (val.k == 5) {
            int k = ((JObj *)val.p)->kind;

            if (k == JK_FUNC || k == JK_NATIVE) {
                js_add_listener(n, 0, name + 2, val);
                return;
            }
        }
        if (val.k == 0 || val.k == 1) {
            js_remove_listener(n, 0, name + 2, jv_undef());
            return;
        }
    }
    if (b_streq(name, "id") || b_streq(name, "className") || b_streq(name, "class") ||
        b_streq(name, "href") || b_streq(name, "src") || b_streq(name, "title") ||
        b_streq(name, "type") || b_streq(name, "name") || b_streq(name, "placeholder") ||
        b_streq(name, "alt") || b_streq(name, "onclick") || b_streq(name, "onchange") ||
        b_streq(name, "oninput") || b_streq(name, "onsubmit") || b_streq(name, "onload")) {
        JVal sv = js_to_string(val);
        const char *attr = b_streq(name, "className") ? "class" : name;

        dom_set_attr(n, attr, ((JStr *)sv.p)->s);
        return;
    }
    return;
}

static void js_console_print(JVal *args, int nargs)
{
    js_log_str("[js] ");

    for (int i = 0; i < nargs; i++) {
        if (i) js_log_str(" ");
        JVal sv = js_to_string(args[i]);

        if (sv.k == 4) {
            JStr *st = (JStr *)sv.p;
            char tmp[128];
            UINT32 n = st->len < 127 ? st->len : 127;

            for (UINT32 k = 0; k < n; k++) tmp[k] = st->s[k];
            tmp[n] = 0;
            js_log_str(tmp);
        }
    }
    js_log_str("\n");
}

static JVal js_doc_get(BNode *root, const char *name)
{
    if (b_streq(name, "body")) return js_body_node ? js_dom_val(js_body_node) : jv_null();
    if (b_streq(name, "head")) {
        BNode *h = root ? root->first : 0;

        while (h && !dom_is_tag(h, "head")) h = h->next;
        return h ? js_dom_val(h) : jv_null();
    }
    if (b_streq(name, "documentElement")) return js_html_node ? js_dom_val(js_html_node) : jv_null();
    if (b_streq(name, "title")) {
        BNode *t = 0;
        for (BNode *h = js_html_node ? js_html_node->first : 0; h && !t; h = h->next) {
            if (dom_is_tag(h, "head")) {
                for (BNode *c = h->first; c; c = c->next) if (dom_is_tag(c, "title")) { t = c; break; }
            }
        }
        return t ? jv_cstr(dom_text_content(t)) : jv_cstr("");
    }
    if (b_streq(name, "readyState")) return jv_cstr("complete");
    if (b_streq(name, "location")) return jv_obj(js_location_obj);
    if (b_streq(name, "URL")) return jv_cstr(js_page_url);
    if (b_streq(name, "cookie")) return jv_cstr("");
    if (b_streq(name, "getElementById")) return jv_obj(js_make_native(M_DOC_GETID));
    if (b_streq(name, "createElement")) return jv_obj(js_make_native(M_DOC_CREATE));
    if (b_streq(name, "createTextNode")) return jv_obj(js_make_native(M_DOC_CREATETEXT));
    if (b_streq(name, "write")) return jv_obj(js_make_native(M_DOC_WRITE));
    if (b_streq(name, "writeln")) return jv_obj(js_make_native(M_DOC_WRITELN));
    if (b_streq(name, "querySelector")) return jv_obj(js_make_native(M_DOM_QS));
    if (b_streq(name, "querySelectorAll")) return jv_obj(js_make_native(M_DOM_QSA));
    if (b_streq(name, "getElementsByTagName")) return jv_obj(js_make_native(M_DOM_GETTAG));
    if (b_streq(name, "getElementsByClassName")) return jv_obj(js_make_native(M_DOM_GETCLASS));
    if (b_streq(name, "addEventListener")) return jv_obj(js_make_native(M_DOC_ADDLISTENER));
    if (b_streq(name, "removeEventListener")) return jv_obj(js_make_native(M_DOC_ADDLISTENER));
    return jv_undef();
}

static JVal js_get_prop(JVal obj, const char *name)
{
    if (obj.k != 5) {
        if (obj.k == 4) {
            JStr *st = (JStr *)obj.p;

            if (b_streq(name, "length")) return jv_num((INT64)st->len);
            if (js_is_digits(name)) {
                int idx = 0;
                for (int i = 0; name[i]; i++) idx = idx * 10 + (name[i] - '0');
                if (idx >= 0 && (UINT32)idx < st->len) return jv_str(st->s + idx, 1);
            }
            int mid = js_method_for_string(name);

            if (mid) return jv_obj(js_make_native(mid));
        }
        if (obj.k == 2 || obj.k == 3) {
            if (b_streq(name, "toString")) {
                JVal sv = js_to_string(obj);

                return sv;
            }
        }
        return jv_undef();
    }
    JObj *o = (JObj *)obj.p;

    if (o->kind == JK_ARRAY) {
        if (b_streq(name, "length")) return jv_num(o->len);
        if (js_is_digits(name)) {
            int idx = 0;
            for (int i = 0; name[i]; i++) idx = idx * 10 + (name[i] - '0');
            return js_arr_index(obj, idx);
        }
        int mid = js_method_for_array(name);

        if (mid) return jv_obj(js_make_native(mid));
    }
    if (o->kind == JK_STYLE) {
        char pb[32];
        const char *prop = js_style_prop(name, pb, sizeof pb);

        if (prop) return jv_cstr(js_style_get(o->node, prop));
        if (name[0] == '-') return jv_cstr(js_style_get(o->node, name));
        return jv_cstr("setProperty" /* not a string? handled below */);
    }
    if (o->kind == JK_CLASSLIST) {
        int mid = js_method_for_classlist(name);

        if (mid) return jv_obj(js_make_native(mid));
        return jv_undef();
    }
    if (o->kind == JK_DOM) return js_dom_get(o->node, name);
    if (o->kind == JK_DOC) return js_doc_get(o->node, name);
    if (o->kind == JK_CONSOLE) {
        if (b_streq(name, "log") || b_streq(name, "info") || b_streq(name, "warn")) return jv_obj(js_make_native(M_CONSOLE_LOG));
        if (b_streq(name, "error")) return jv_obj(js_make_native(M_CONSOLE_ERR));
        return jv_undef();
    }
    if (o->kind == JK_MATH) {
        if (b_streq(name, "floor")) return jv_obj(js_make_native(M_MATH_FLOOR));
        if (b_streq(name, "ceil")) return jv_obj(js_make_native(M_MATH_CEIL));
        if (b_streq(name, "round")) return jv_obj(js_make_native(M_MATH_ROUND));
        if (b_streq(name, "abs")) return jv_obj(js_make_native(M_MATH_ABS));
        if (b_streq(name, "min")) return jv_obj(js_make_native(M_MATH_MIN));
        if (b_streq(name, "max")) return jv_obj(js_make_native(M_MATH_MAX));
        if (b_streq(name, "pow")) return jv_obj(js_make_native(M_MATH_POW));
        if (b_streq(name, "sqrt")) return jv_obj(js_make_native(M_MATH_SQRT));
        if (b_streq(name, "random")) return jv_obj(js_make_native(M_MATH_RANDOM));
        if (b_streq(name, "PI")) return jv_num(3);
        return jv_undef();
    }
    if (o->kind == JK_LOCATION) {
        if (b_streq(name, "href")) return jv_cstr(js_page_url);
        if (b_streq(name, "protocol")) return jv_cstr("http:");
        if (b_streq(name, "pathname") || b_streq(name, "hash") || b_streq(name, "search")) {
            const char *p = js_page_url;
            while (*p && *p != ':') p++;
            if (*p == ':') p++;
            if (*p == '/' && p[1] == '/') { p += 2; while (*p && *p != '/') p++; }
            return jv_cstr(b_streq(name, "pathname") ? (*p ? p : "/") : "");
        }
        return jv_undef();
    }
    if (o->kind == JK_WINDOW) {
        if (b_streq(name, "document")) return jv_obj(js_doc_obj);
        if (b_streq(name, "console")) return jv_obj(js_console_obj);
        if (b_streq(name, "Math")) return jv_obj(js_math_obj);
        if (b_streq(name, "location")) return jv_obj(js_location_obj);
        if (b_streq(name, "window") || b_streq(name, "self") || b_streq(name, "globalThis") || b_streq(name, "top") || b_streq(name, "parent"))
            return jv_obj(js_global_obj);
        if (b_streq(name, "addEventListener")) return jv_obj(js_make_native(M_DOC_ADDLISTENER));
        if (b_streq(name, "removeEventListener")) return jv_obj(js_make_native(M_DOM_REMLISTENER));
        if (b_streq(name, "alert")) return jv_obj(js_make_native(M_WIN_ALERT));
        if (b_streq(name, "setTimeout")) return jv_obj(js_make_native(M_WIN_SETTIMEOUT));
        if (b_streq(name, "setInterval")) return jv_obj(js_make_native(M_WIN_SETINTERVAL));
        if (b_streq(name, "clearTimeout")) return jv_obj(js_make_native(M_WIN_CLEARTIMEOUT));
        if (b_streq(name, "clearInterval")) return jv_obj(js_make_native(M_WIN_CLEARINTERVAL));
        if (b_streq(name, "parseInt")) return jv_obj(js_make_native(M_G_PARSEINT));
        if (b_streq(name, "parseFloat")) return jv_obj(js_make_native(M_G_PARSEFLOAT));
        if (b_streq(name, "isNaN")) return jv_obj(js_make_native(M_G_ISNAN));
        if (b_streq(name, "encodeURIComponent")) return jv_obj(js_make_native(M_G_ENCODE));
        if (b_streq(name, "decodeURIComponent")) return jv_obj(js_make_native(M_G_DECODE));
        if (b_streq(name, "Date")) return jv_undef(); /* Date.now handled below via Date object */
    }
    if (o->kind == JK_EVENT) {
        if (b_streq(name, "preventDefault")) return jv_obj(js_make_native(M_EVENT_PREVENT));
        if (b_streq(name, "stopPropagation")) return jv_obj(js_make_native(M_EVENT_STOP));
    }
    JProp *p = js_prop_find(o, name);

    if (p) return p->v;
    if (o->kind == JK_WINDOW) {
        int mid = js_method_for_window(name);

        if (mid) return jv_obj(js_make_native(mid));
        if (b_streq(name, "Date")) {
            JObj *dob = js_new_obj(JK_PLAIN);

            js_prop_set(dob, "now", jv_obj(js_make_native(M_G_DATE_NOW)));
            js_prop_set(o, "Date", jv_obj(dob));
            return jv_obj(dob);
        }
        if (b_streq(name, "String")) return jv_obj(js_make_native(M_G_STRING));
        if (b_streq(name, "Number")) return jv_obj(js_make_native(M_G_NUMBER));
        if (b_streq(name, "Boolean")) return jv_obj(js_make_native(M_G_BOOLEAN));
        if (b_streq(name, "Array")) return jv_obj(js_make_native(M_G_ARRAY));
        return jv_undef();
    }
    if (o->kind == JK_PLAIN) {
        (void)0;
    }
    return jv_undef();
}

static void js_set_prop(JVal obj, const char *name, JVal val)
{
    if (obj.k != 5) return;
    JObj *o = (JObj *)obj.p;

    if (o->kind == JK_ARRAY) {
        if (b_streq(name, "length")) {
            int n = (int)js_to_number(val);

            if (n < 0) n = 0;
            if (n < o->len) o->len = n;
            else while (o->len < n) js_array_push(obj, jv_undef());
            return;
        }
        if (js_is_digits(name)) {
            int idx = 0;
            for (int i = 0; name[i]; i++) idx = idx * 10 + (name[i] - '0');
            js_arr_set_index(obj, idx, val);
            return;
        }
    }
    if (o->kind == JK_STYLE) {
        char pb[32];
        const char *prop = js_style_prop(name, pb, sizeof pb);

        if (!prop && name[0] == '-') prop = name;
        if (prop) {
            JVal sv = js_to_string(val);
            JStr *st = (JStr *)sv.p;

            js_style_set(o->node, prop, st->s);
        }
        return;
    }
    if (o->kind == JK_DOM) { js_dom_set(o->node, name, val); return; }
    if (o->kind == JK_DOC) {
        if (b_streq(name, "title") && js_html_node) {
            (void)val;
        }
        return;
    }
    if (o->kind == JK_LOCATION) {
        if (b_streq(name, "href")) {
            JVal sv = js_to_string(val);
            JStr *st = (JStr *)sv.p;
            UINT32 n = st->len < BROW_URL_MAX - 1 ? st->len : BROW_URL_MAX - 1;

            for (UINT32 i = 0; i < n; i++) js_page_url[i] = st->s[i];
            js_page_url[n] = 0;
        }
        return;
    }
    js_prop_set(o, name, val);
}

static int js_class_contains(BNode *n, const char *cls)
{
    return css_class_has(n, cls);
}

static void js_class_set_token(BNode *n, const char *cls, int add, int toggle, int *result)
{
    if (!n) return;
    const char *cur = dom_attr_val(n, "class");
    if (!cur) cur = "";
    int has = js_class_contains(n, cls);

    if (toggle) add = has ? 0 : 1;
    if (result) *result = add ? 1 : has;
    if ((add && has) || (!add && !has)) return;
    UINT32 cap = b_strlen(cur) + b_strlen(cls) + 4;
    char *buf = (char *)b_arena_alloc(cap);
    UINT32 o = 0;

    if (!buf) return;
    if (add) {
        UINT32 l = b_strlen(cur);

        for (UINT32 i = 0; i < l; i++) buf[o++] = cur[i];
        if (l) buf[o++] = ' ';
        UINT32 cl = b_strlen(cls);

        for (UINT32 i = 0; i < cl; i++) buf[o++] = cls[i];
    } else {
        UINT32 i = 0;
        UINT32 cl = b_strlen(cls);

        while (cur[i]) {
            while (cur[i] == ' ' || cur[i] == '\t') i++;
            UINT32 st = i;

            while (cur[i] && cur[i] != ' ' && cur[i] != '\t') i++;
            UINT32 tl = i - st;

            if (tl == cl && b_strieq_n(cur + st, cls, cl)) continue;
            if (o) buf[o++] = ' ';
            for (UINT32 k = 0; k < tl; k++) buf[o++] = cur[st + k];
        }
    }
    buf[o] = 0;
    dom_set_attr(n, "class", buf);
}

static void js_dispatch_event(BNode *target, const char *type);

static JVal js_native_dispatch(JObj *f, JVal thisv, JVal *args, int nargs)
{
    int id = f->native_id;

    JObj *to = (thisv.k == 5) ? (JObj *)thisv.p : 0;
    BNode *node = to ? to->node : 0;

    switch (id) {
    /* console */
    case M_CONSOLE_LOG:
    case M_CONSOLE_ERR:
        js_console_print(args, nargs);
        return jv_undef();

    /* Math */
    case M_MATH_FLOOR:
    case M_MATH_CEIL:
    case M_MATH_ROUND:
    case M_MATH_ABS:
    case M_MATH_MIN:
    case M_MATH_MAX:
    case M_MATH_POW:
    case M_MATH_SQRT:
    case M_MATH_RANDOM:
        return js_builtin_math(args, nargs, id);
    case M_G_DATE_NOW:
        return jv_num((INT64)(ticks * 10));

    /* globals */
    case M_WIN_ALERT:
        js_log_str("[js] alert: ");
        if (nargs > 0) {
            JVal sv = js_to_string(args[0]);
            JStr *st = (JStr *)sv.p;

            js_log_str(st->s);
        }
        js_log_str("\n");
        return jv_undef();
    case M_G_PARSEINT:
    case M_G_PARSEFLOAT: {
        if (nargs < 1) return jv_num(0);
        JVal sv = js_to_string(args[0]);
        JStr *st = (JStr *)sv.p;
        const char *s = st->s;
        UINT32 i = 0;
        int neg = 0;

        while (i < st->len && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i < st->len && s[i] == '-') { neg = 1; i++; }
        else if (i < st->len && s[i] == '+') i++;
        INT64 v = 0;
        int radix = (id == M_G_PARSEINT && nargs > 1) ? (int)js_to_number(args[1]) : 10;

        if (radix == 0) radix = 10;
        if (radix == 16 && i + 1 < st->len && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) i += 2;
        while (i < st->len) {
            char c = s[i];
            int d = -1;

            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
            if (d < 0 || d >= radix) break;
            v = v * radix + d;
            i++;
        }
        return jv_num(neg ? -v : v);
    }
    case M_G_ISNAN:
        return jv_bool(0);
    case M_G_ENCODE:
    case M_G_DECODE: {
        JVal sv = nargs > 0 ? js_to_string(args[0]) : jv_cstr("");

        return sv;
    }
    case M_G_STRING:
        return nargs > 0 ? js_to_string(args[0]) : jv_cstr("");
    case M_G_NUMBER:
        return jv_num(nargs > 0 ? js_to_number(args[0]) : 0);
    case M_G_BOOLEAN:
        return jv_bool(nargs > 0 ? js_truthy(args[0]) : 0);
    case M_G_ARRAY: {
        JVal arr = js_array_new(4);

        for (int i = 0; i < nargs; i++) js_array_push(arr, args[i]);
        return arr;
    }

    /* string methods */
    case M_CHARAT: case M_CHARCODEAT: case M_INDEXOF: case M_SUBSTRING:
    case M_SUBSTR: case M_SLICE:
    case M_TOUPPER: case M_TOLOWER: case M_TRIM: case M_SPLIT:
    case M_INCLUDES: case M_STARTSWITH: case M_ENDSWITH: case M_REPLACE: case M_REPEAT:
        if (thisv.k == 4) return js_str_method((JStr *)thisv.p, id, args, nargs);
        if (thisv.k == 5 && to->kind == JK_ARRAY) {
            if (id == M_SLICE) {
                int n = to->len;
                int start = js_num_arg(args, nargs, 0, 0, 0);
                int end = nargs > 1 ? (int)js_to_number(args[1]) : n;

                if (start < 0) start = n + start;
                if (end < 0) end = n + end;
                if (start < 0) start = 0;
                if (end > n) end = n;
                if (end < start) end = start;
                JVal out = js_array_new(end - start + 1);

                for (int i = start; i < end; i++) js_array_push(out, to->items[i]);
                return out;
            }
            if (id == M_INDEXOF) {
                if (nargs < 1) return jv_num(-1);
                for (int i = 0; i < to->len; i++) if (js_equal(to->items[i], args[0], 1)) return jv_num(i);
                return jv_num(-1);
            }
        }
        return jv_undef();

    /* array methods */
    case M_PUSH:
        if (thisv.k == 5 && to->kind == JK_ARRAY) {
            for (int i = 0; i < nargs; i++) js_array_push(thisv, args[i]);
            return jv_num(to->len);
        }
        return jv_undef();
    case M_POP:
        if (thisv.k == 5 && to->kind == JK_ARRAY && to->len > 0) return to->items[--to->len];
        return jv_undef();
    case M_SHIFT:
        if (thisv.k == 5 && to->kind == JK_ARRAY && to->len > 0) {
            JVal v = to->items[0];

            for (int i = 1; i < to->len; i++) to->items[i - 1] = to->items[i];
            to->len--;
            return v;
        }
        return jv_undef();
    case M_UNSHIFT:
        if (thisv.k == 5 && to->kind == JK_ARRAY) {
            for (int k = nargs - 1; k >= 0; k--) {
                js_array_push(thisv, jv_undef());
                for (int i = to->len - 1; i > 0; i--) to->items[i] = to->items[i - 1];
                to->items[0] = args[k];
            }
            return jv_num(to->len);
        }
        return jv_undef();
    case M_JOIN:
        if (thisv.k == 5 && to->kind == JK_ARRAY) {
            JVal sep = nargs > 0 ? js_to_string(args[0]) : jv_cstr(",");
            JVal res = jv_cstr("");

            for (int i = 0; i < to->len; i++) {
                if (i) res = js_str_concat(res, sep);
                res = js_str_concat(res, to->items[i]);
            }
            return res;
        }
        return jv_undef();
    case M_FOREACH:
    case M_MAP:
    case M_FILTER:
        if (thisv.k == 5 && to->kind == JK_ARRAY && nargs > 0) {
            JVal fn = args[0];
            JVal out = (id == M_MAP) ? js_array_new(to->len + 1) : jv_undef();

            for (int i = 0; i < to->len; i++) {
                JVal ca[3];

                ca[0] = to->items[i]; ca[1] = jv_num(i); ca[2] = thisv;
                JVal r = js_call_val(fn, thisv, ca, 3);

                if (id == M_MAP) js_array_push(out, r);
                else if (id == M_FILTER) { if (js_truthy(r)) js_array_push(out, to->items[i]); }
            }
            return id == M_MAP || id == M_FILTER ? out : jv_undef();
        }
        return (id == M_MAP || id == M_FILTER) ? js_array_new(1) : jv_undef();
    case M_REVERSE:
        if (thisv.k == 5 && to->kind == JK_ARRAY) {
            for (int i = 0, j = to->len - 1; i < j; i++, j--) {
                JVal t = to->items[i]; to->items[i] = to->items[j]; to->items[j] = t;
            }
            return thisv;
        }
        return jv_undef();
    case M_SORT:
        if (thisv.k == 5 && to->kind == JK_ARRAY) {
            for (int i = 0; i < to->len; i++) for (int j = i + 1; j < to->len; j++) {
                int swap = 0;

                if (nargs > 0 && args[0].k == 5) {
                    JVal ca[2];

                    ca[0] = to->items[i]; ca[1] = to->items[j];
                    swap = js_to_number(js_call_val(args[0], thisv, ca, 2)) > 0;
                } else {
                    JVal a = js_to_string(to->items[i]), b = js_to_string(to->items[j]);

                    swap = js_str_cmp((JStr *)a.p, (JStr *)b.p) > 0;
                }
                if (swap) { JVal t = to->items[i]; to->items[i] = to->items[j]; to->items[j] = t; }
            }
            return thisv;
        }
        return jv_undef();
    case M_CONCAT:
        if (thisv.k == 5 && to->kind == JK_ARRAY) {
            JVal out = js_array_new(to->len + nargs + 1);

            for (int i = 0; i < to->len; i++) js_array_push(out, to->items[i]);
            for (int a = 0; a < nargs; a++) {
                if (args[a].k == 5 && ((JObj *)args[a].p)->kind == JK_ARRAY) {
                    JObj *ao = (JObj *)args[a].p;
                    for (int i = 0; i < ao->len; i++) js_array_push(out, ao->items[i]);
                } else js_array_push(out, args[a]);
            }
            return out;
        }
        return js_array_new(1);

    /* DOM methods */
    case M_DOM_APPEND: {
        BNode *child = (nargs > 0 && args[0].k == 5 && to && node) ? ((JObj *)args[0].p)->node : 0;

        if (child && node) {
            if (child == node || (child->parent == node)) return nargs > 0 ? args[0] : jv_null();
            js_append_dom(node, child);
            return args[0];
        }
        return jv_null();
    }
    case M_DOM_REMOVE_CHILD: {
        BNode *child = (nargs > 0 && args[0].k == 5) ? ((JObj *)args[0].p)->node : 0;

        if (child) dom_remove(child);
        return nargs > 0 ? args[0] : jv_null();
    }
    case M_DOM_INSERT_BEFORE: {
        BNode *child = (nargs > 0 && args[0].k == 5) ? ((JObj *)args[0].p)->node : 0;
        BNode *ref = (nargs > 1 && args[1].k == 5) ? ((JObj *)args[1].p)->node : 0;

        if (child && node) {
            if (child->parent) dom_remove(child);
            dom_insert_before(node, child, ref);
            return args[0];
        }
        return jv_null();
    }
    case M_DOM_REMOVE:
        if (node) dom_remove(node);
        return jv_undef();
    case M_DOM_REPLACE_CHILDREN:
        if (node) {
            dom_clear_children(node);
            for (int i = 0; i < nargs; i++) {
                if (args[i].k == 5) {
                    BNode *child = ((JObj *)args[i].p)->node;

                    if (child) dom_append(node, child);
                } else {
                    JVal sv = js_to_string(args[i]);
                    JStr *st = (JStr *)sv.p;

                    dom_append(node, dom_text_node(st->s, st->len));
                }
            }
        }
        return jv_undef();
    case M_DOM_GETATTR: {
        if (!node || nargs < 1) return jv_null();
        JVal sv = js_to_string(args[0]);
        const char *v = dom_attr_val(node, ((JStr *)sv.p)->s);

        return v ? jv_cstr(v) : jv_null();
    }
    case M_DOM_SETATTR: {
        if (!node || nargs < 2) return jv_undef();
        JVal nv = js_to_string(args[0]), vv = js_to_string(args[1]);

        dom_set_attr(node, ((JStr *)nv.p)->s, ((JStr *)vv.p)->s);
        return jv_undef();
    }
    case M_DOM_REMATTR:
        if (node && nargs > 0) {
            JVal nv = js_to_string(args[0]);

            dom_remove_attr(node, ((JStr *)nv.p)->s);
        }
        return jv_undef();
    case M_DOM_QS: {
        if (nargs < 1) return jv_null();
        JVal sv = js_to_string(args[0]);
        BNode *root = node ? node : js_doc_root;
        BNode *hit = js_query_one(root, ((JStr *)sv.p)->s);

        return hit ? js_dom_val(hit) : jv_null();
    }
    case M_DOM_QSA: {
        if (nargs < 1) return js_array_new(1);
        JVal sv = js_to_string(args[0]);

        return js_query_all(node ? node : js_doc_root, ((JStr *)sv.p)->s);
    }
    case M_DOM_GETTAG: {
        if (nargs < 1) return js_array_new(1);
        JVal sv = js_to_string(args[0]);
        JVal arr = js_array_new(4);

        js_collect_tag(node ? node : js_doc_root, ((JStr *)sv.p)->s, arr);
        return arr;
    }
    case M_DOM_GETCLASS: {
        if (nargs < 1) return js_array_new(1);
        JVal sv = js_to_string(args[0]);
        JVal arr = js_array_new(4);

        js_collect_class(node ? node : js_doc_root, ((JStr *)sv.p)->s, arr);
        return arr;
    }
    case M_DOM_ADDLISTENER:
    case M_DOC_ADDLISTENER:
        if (nargs >= 2) {
            JVal ev = js_to_string(args[0]);
            UINT8 tk = (to && to->kind == JK_DOC) ? 1 : (to && to->kind == JK_WINDOW) ? 2 : 0;

            js_add_listener(node, tk, ((JStr *)ev.p)->s, args[1]);
        }
        return jv_undef();
    case M_DOM_REMLISTENER:
        if (nargs >= 2) {
            JVal ev = js_to_string(args[0]);

            js_remove_listener(node, to && to->kind == JK_DOC ? 1 : 0, ((JStr *)ev.p)->s, args[1]);
        }
        return jv_undef();
    case M_DOM_CLICK:
        if (node) js_dispatch_event(node, "click");
        return jv_undef();
    case M_DOM_FOCUS:
        return jv_undef();
    case M_DOM_CONTAINS: {
        BNode *other = (nargs > 0 && args[0].k == 5) ? ((JObj *)args[0].p)->node : 0;
        BNode *p = other;

        while (p) { if (p == node) return jv_bool(1); p = p->parent; }
        return jv_bool(0);
    }
    case M_DOM_CLOSEST:
    case M_DOM_MATCHES: {
        if (nargs < 1) return id == M_DOM_CLOSEST ? jv_null() : jv_bool(0);
        JVal sv = js_to_string(args[0]);
        BNode *p = id == M_DOM_CLOSEST ? node : node;
        BRule r;
        UINT32 sl = ((JStr *)sv.p)->len;

        b_zero(&r, sizeof r);
        if (!css_parse_selector(((JStr *)sv.p)->s, sl, &r)) return id == M_DOM_CLOSEST ? jv_null() : jv_bool(0);
        if (id == M_DOM_MATCHES) return jv_bool(node && css_match_rule(node, &r));
        while (p) { if (p->type == NODE_ELEM && css_match_rule(p, &r)) return js_dom_val(p); p = p->parent; }
        return jv_null();
    }
    case M_DOC_GETID: {
        if (nargs < 1) return jv_null();
        JVal sv = js_to_string(args[0]);
        BNode *hit = dom_find_by_id(js_doc_root, ((JStr *)sv.p)->s);

        return hit ? js_dom_val(hit) : jv_null();
    }
    case M_DOC_CREATE: {
        if (nargs < 1) return jv_null();
        JVal sv = js_to_string(args[0]);
        BNode *el = dom_create_element(((JStr *)sv.p)->s);

        return js_dom_val(el);
    }
    case M_DOC_CREATETEXT: {
        JVal sv = nargs > 0 ? js_to_string(args[0]) : jv_cstr("");
        JStr *st = (JStr *)sv.p;

        return js_dom_val(dom_text_node(st->s, st->len));
    }
    case M_DOC_WRITE:
    case M_DOC_WRITELN: {
        JVal sv = nargs > 0 ? js_to_string(args[0]) : jv_cstr("");
        JStr *st = (JStr *)sv.p;
        BNode *body = js_body_node ? js_body_node : js_doc_root;

        if (body) html_parse_fragment(body, st->s, st->len);
        if (id == M_DOC_WRITELN) {
            char nl[2] = "\n";

            html_parse_fragment(body, nl, 1);
        }
        return jv_undef();
    }
    case M_CLASS_ADD:
    case M_CLASS_REMOVE:
    case M_CLASS_TOGGLE:
    case M_CLASS_CONTAINS: {
        if (!node || nargs < 1) return jv_undef();
        JVal sv = js_to_string(args[0]);
        const char *cls = ((JStr *)sv.p)->s;
        int res = 0;

        if (id == M_CLASS_CONTAINS) return jv_bool(js_class_contains(node, cls));
        js_class_set_token(node, cls, id == M_CLASS_ADD, id == M_CLASS_TOGGLE, &res);
        return id == M_CLASS_TOGGLE ? jv_bool(res) : jv_undef();
    }

    /* style */
    case M_WIN_SETTIMEOUT:
    case M_WIN_SETINTERVAL: {
        if (nargs < 1) return jv_num(0);
        int slot = -1;

        for (int i = 0; i < 32; i++) if (!btims[i].active) { slot = i; break; }
        if (slot < 0) return jv_num(0);
        BTimer *t = &btims[slot];

        b_zero(t, sizeof *t);
        t->active = 1;
        t->interval = (id == M_WIN_SETINTERVAL);
        t->fn = args[0];
        INT64 ms = nargs > 1 ? js_to_number(args[1]) : 0;

        if (ms < 0) ms = 0;
        t->period = (UINT64)(ms / 10) + 1;
        t->due = ticks + t->period;
        t->id = btimer_next_id++;
        t->nargs = 0;
        for (int i = 2; i < nargs && t->nargs < 3; i++) t->args[t->nargs++] = args[i];
        return jv_num(t->id);
    }
    case M_WIN_CLEARTIMEOUT:
    case M_WIN_CLEARINTERVAL: {
        int tid = nargs > 0 ? (int)js_to_number(args[0]) : 0;

        for (int i = 0; i < 32; i++) if (btims[i].active && btims[i].id == tid) btims[i].active = 0;
        return jv_undef();
    }
    case M_EVENT_PREVENT:
        if (to) js_prop_set(to, "__prevented", jv_bool(1));
        return jv_undef();
    case M_EVENT_STOP:
        if (to) js_prop_set(to, "__stopped", jv_bool(1));
        return jv_undef();
    }
    return jv_undef();
}

/* ---- evaluator ---- */

static JVal js_eval_lvalue_store(AST *l, JVal val)
{
    if (!l) return val;
    if (l->t == A_IDENT) {
        js_assign_var(l->s, val);
        return val;
    }
    if (l->t == A_MEMBER) {
        JVal base = js_eval_expr(l->a);

        if (base.k == 5) js_set_prop(base, l->s, val);
        return val;
    }
    if (l->t == A_INDEX) {
        JVal base = js_eval_expr(l->a);
        JVal key = js_eval_expr(l->b);

        if (base.k == 5) {
            JObj *o = (JObj *)base.p;

            if (o->kind == JK_ARRAY) {
                int idx = (int)js_to_number(key);

                js_arr_set_index(base, idx, val);
            } else {
                JVal ks = js_to_string(key);

                js_set_prop(base, ((JStr *)ks.p)->s, val);
            }
        }
        return val;
    }
    js_set_err("bad assignment");
    return val;
}

static JVal js_eval_expr(AST *e)
{
    if (!e || js_parse_err) return jv_undef();
    if (++js_steps > 600000) { js_set_err("script too long"); return jv_undef(); }
    switch (e->t) {
    case A_NUM: return jv_num(e->num);
    case A_STR: return jv_str(e->s, (UINT32)e->num);
    case A_BOOL: return jv_bool((int)e->num);
    case A_NULL: return jv_null();
    case A_UNDEF: return jv_undef();
    case A_THIS: return js_this_cur;
    case A_IDENT: {
        JBinding *b = js_cur_scope ? js_bind_find(js_cur_scope, e->s) : 0;

        if (!b) b = js_bind_find(js_global_scope, e->s);
        if (b) return b->v;
        if (js_global_obj) {
            JProp *p = js_prop_find(js_global_obj, e->s);

            if (p) return p->v;
        }
        if (js_global_obj) {
            int mid = js_method_for_window(e->s);
            if (mid) return jv_obj(js_make_native(mid));
            if (b_streq(e->s, "document")) return jv_obj(js_doc_obj);
            if (b_streq(e->s, "console")) return jv_obj(js_console_obj);
            if (b_streq(e->s, "Math")) return jv_obj(js_math_obj);
            if (b_streq(e->s, "window") || b_streq(e->s, "self") || b_streq(e->s, "globalThis")) return jv_obj(js_global_obj);
            if (b_streq(e->s, "location")) return jv_obj(js_location_obj);
        }
        return jv_undef();
    }
    case A_ARRAY: {
        JVal arr = js_array_new(4);

        for (AST *x = e->a; x; x = x->next) js_array_push(arr, js_eval_expr(x));
        return arr;
    }
    case A_OBJECT: {
        JObj *o = js_new_obj(JK_PLAIN);

        for (AST *x = e->a; x; x = x->next) {
            JVal v = js_eval_expr(x);

            if (x->name) js_prop_set(o, x->name, v);
        }
        return jv_obj(o);
    }
    case A_FUNC: {
        JObj *f = js_new_obj(JK_FUNC);

        f->body = e->a;
        f->nparams = e->nparams;
        for (int i = 0; i < e->nparams; i++) f->params[i] = e->params[i];
        f->name = e->name;
        f->closure = js_global_scope;
        f->arrow = e->flag;
        /* closure is current scope chain? We don't track current scope here; use global.
         * For scripts inside functions creating callbacks, capture via js_cur_scope set in exec. */
        if (js_cur_scope) f->closure = js_cur_scope;
        return jv_obj(f);
    }
    case A_MEMBER: {
        JVal base = js_eval_expr(e->a);

        return js_get_prop(base, e->s);
    }
    case A_INDEX: {
        JVal base = js_eval_expr(e->a);
        JVal key = js_eval_expr(e->b);

        if (base.k == 4) {
            JVal ks = js_to_string(key);
            JStr *st = (JStr *)base.p;
            JStr *kst = (JStr *)ks.p;

            if (b_streq(kst->s, "length")) return jv_num((INT64)st->len);
            int idx = (int)js_to_number(key);

            if (idx >= 0 && (UINT32)idx < st->len) return jv_str(st->s + idx, 1);
            int mid = js_method_for_string(kst->s);

            if (mid) return jv_obj(js_make_native(mid));
            return jv_undef();
        }
        if (base.k == 5) {
            JObj *o = (JObj *)base.p;

            if (o->kind == JK_ARRAY) {
                JVal ks = js_to_string(key);

                if (b_streq(((JStr *)ks.p)->s, "length")) return jv_num(o->len);
                if (js_is_digits(((JStr *)ks.p)->s)) return js_arr_index(base, (int)js_to_number(key));
                int mid = js_method_for_array(((JStr *)ks.p)->s);

                if (mid) return jv_obj(js_make_native(mid));
                return jv_undef();
            }
            JVal ks = js_to_string(key);

            return js_get_prop(base, ((JStr *)ks.p)->s);
        }
        return jv_undef();
    }
    case A_CALL: {
        JVal thisv = jv_undef();
        JVal callee;

        if (e->a->t == A_MEMBER) {
            JVal base = js_eval_expr(e->a->a);

            thisv = base;
            callee = js_get_prop(base, e->a->s);
        } else if (e->a->t == A_INDEX) {
            JVal base = js_eval_expr(e->a->a);
            JVal key = js_eval_expr(e->a->b);
            JVal ks = js_to_string(key);

            thisv = base;
            callee = js_get_prop(base, ((JStr *)ks.p)->s);
            if (base.k == 5 && ((JObj *)base.p)->kind == JK_ARRAY) {
                JStr *kst = (JStr *)ks.p;
                int mid = js_method_for_array(kst->s);

                if (mid) callee = jv_obj(js_make_native(mid));
                else callee = js_arr_index(base, (int)js_to_number(key));
            }
        } else {
            callee = js_eval_expr(e->a);
        }
        JVal args[16];
        int nargs = 0;

        for (AST *x = e->b; x && nargs < 16; x = x->next) args[nargs++] = js_eval_expr(x);
        return js_call_val(callee, thisv, args, nargs);
    }
    case A_BIN: {
        if (e->op == OP_AND) {
            JVal a = js_eval_expr(e->a);

            return js_truthy(a) ? js_eval_expr(e->b) : a;
        }
        if (e->op == OP_OR) {
            JVal a = js_eval_expr(e->a);

            return js_truthy(a) ? a : js_eval_expr(e->b);
        }
        JVal a = js_eval_expr(e->a);
        JVal b = js_eval_expr(e->b);

        return js_eval_bin_op(e->op, a, b);
    }
    case A_UN: {
        if (e->op == OP_TYPEOF) {
            if (e->a && e->a->t == A_IDENT) {
                JBinding *b = js_bind_find(js_global_scope, e->a->s);

                if (!b && !(js_global_obj && js_prop_find(js_global_obj, e->a->s))) return jv_cstr("undefined");
            }
            JVal v = js_eval_expr(e->a);

            if (v.k == 0) return jv_cstr("undefined");
            if (v.k == 1) return jv_cstr("object");
            if (v.k == 2) return jv_cstr("boolean");
            if (v.k == 3) return jv_cstr("number");
            if (v.k == 4) return jv_cstr("string");
            if (v.k == 5) {
                JObj *o = (JObj *)v.p;

                if (o->kind == JK_FUNC || o->kind == JK_NATIVE) return jv_cstr("function");
            }
            return jv_cstr("object");
        }
        if (e->op == OP_DELETE) {
            if (e->a->t == A_MEMBER) {
                JVal base = js_eval_expr(e->a->a);

                if (base.k == 5) { js_prop_del((JObj *)base.p, e->a->s); return jv_bool(1); }
            } else if (e->a->t == A_INDEX) {
                JVal base = js_eval_expr(e->a->a);
                JVal key = js_eval_expr(e->a->b);

                if (base.k == 5 && ((JObj *)base.p)->kind == JK_ARRAY) {
                    js_arr_set_index(base, (int)js_to_number(key), jv_undef());
                    return jv_bool(1);
                }
                if (base.k == 5) { JVal ks = js_to_string(key); js_prop_del((JObj *)base.p, ((JStr *)ks.p)->s); return jv_bool(1); }
            }
            return jv_bool(1);
        }
        JVal v = js_eval_expr(e->a);

        if (e->op == OP_NOT) return jv_bool(!js_truthy(v));
        if (e->op == OP_NEG) return jv_num(-js_to_number(v));
        if (e->op == OP_POS) return jv_num(js_to_number(v));
        return v;
    }
    case A_ASSIGN: {
        if (!e->a) return jv_undef();
        if (e->op == OP_ASSIGN) {
            JVal v = js_eval_expr(e->b);

            return js_eval_lvalue_store(e->a, v);
        }
        JVal oldv;

        if (e->a->t == A_IDENT) oldv = js_eval_expr(e->a);
        else if (e->a->t == A_MEMBER) oldv = js_get_prop(js_eval_expr(e->a->a), e->a->s);
        else if (e->a->t == A_INDEX) {
            JVal base = js_eval_expr(e->a->a);
            JVal key = js_eval_expr(e->a->b);
            JVal ks = js_to_string(key);

            oldv = (base.k == 5 && ((JObj *)base.p)->kind == JK_ARRAY && js_is_digits(((JStr *)ks.p)->s))
                   ? js_arr_index(base, (int)js_to_number(key)) : js_get_prop(base, ((JStr *)ks.p)->s);
        } else oldv = jv_undef();
        JVal rhs = js_eval_expr(e->b);
        int op = e->op == OP_ADDEQ ? OP_ADD : e->op == OP_SUBEQ ? OP_SUB : e->op == OP_MULEQ ? OP_MUL :
                 e->op == OP_DIVEQ ? OP_DIV : OP_MOD;
        JVal v = js_eval_bin_op(op, oldv, rhs);

        return js_eval_lvalue_store(e->a, v);
    }
    case A_UPDATE: {
        JVal oldv;

        if (e->a->t == A_IDENT) oldv = js_eval_expr(e->a);
        else if (e->a->t == A_MEMBER) oldv = js_get_prop(js_eval_expr(e->a->a), e->a->s);
        else if (e->a->t == A_INDEX) {
            JVal base = js_eval_expr(e->a->a);
            JVal key = js_eval_expr(e->a->b);
            JVal ks = js_to_string(key);

            oldv = (base.k == 5 && ((JObj *)base.p)->kind == JK_ARRAY && js_is_digits(((JStr *)ks.p)->s))
                   ? js_arr_index(base, (int)js_to_number(key)) : js_get_prop(base, ((JStr *)ks.p)->s);
        } else oldv = jv_num(0);
        INT64 n = js_to_number(oldv) + (e->op == OP_INC ? 1 : -1);

        js_eval_lvalue_store(e->a, jv_num(n));
        return e->flag ? oldv : jv_num(n);
    }
    case A_COND: {
        JVal c = js_eval_expr(e->a);

        return js_truthy(c) ? js_eval_expr(e->b) : js_eval_expr(e->c);
    }
    case A_SEQ: {
        JVal v = jv_undef();

        v = js_eval_expr(e->a);
        for (AST *x = e->b; x; x = x->next) v = js_eval_expr(x);
        return v;
    }
    }
    return jv_undef();
}

static JScope *js_cur_scope;

static int js_exec_list(AST *list, JScope *sc)
{
    for (AST *s = list; s; s = s->next) {
        if (js_parse_err || js_completion) break;
        if (++js_steps > 600000) { js_set_err("script too long"); break; }
        switch (s->t) {
        case A_EMPTY: break;
        case A_BLOCK:
            if (js_exec_list(s->a, sc)) return 1;
            break;
        case A_VAR:
            for (AST *d = s->a; d; d = d->next) {
                JVal v = d->a ? js_eval_expr(d->a) : jv_undef();

                if (d->a || !js_bind_find(sc, d->name)) js_define_var(sc, d->name, v);
                if (js_parse_err) break;
            }
            break;
        case A_FUNC:
            if (s->name) {
                JObj *f = js_new_obj(JK_FUNC);

                f->body = s->a;
                f->nparams = s->nparams;
                for (int i = 0; i < s->nparams; i++) f->params[i] = s->params[i];
                f->name = s->name;
                f->closure = sc;
                js_define_var(sc, s->name, jv_obj(f));
            }
            break;
        case A_EXPR:
            (void)js_eval_expr(s->a);
            break;
        case A_IF: {
            JVal c = js_eval_expr(s->a);

            if (js_truthy(c)) {
                if (s->b) if (js_exec_list(s->b, sc)) return 1;
            } else if (s->c) {
                if (js_exec_list(s->c, sc)) return 1;
            }
            break;
        }
        case A_WHILE: {
            int guard = 0;

            while (!js_parse_err && !js_completion) {
                JVal c = js_eval_expr(s->a);

                if (!js_truthy(c)) break;
                if (s->b) js_exec_list(s->b, sc);
                if (js_completion == 2) { js_completion = 0; break; }
                if (js_completion == 3) { js_completion = 0; continue; }
                if (js_completion == 1) return 1;
                if (++guard > 200000) { js_set_err("loop limit"); break; }
            }
            break;
        }
        case A_FOR: {
            int guard = 0;

            if (s->a) {
                if (s->a->t == A_VAR) {
                    AST tmp = *s->a;

                    tmp.next = 0;
                    js_exec_list(&tmp, sc);
                } else (void)js_eval_expr(s->a);
            }
            while (!js_parse_err && !js_completion) {
                if (s->b) {
                    JVal c = js_eval_expr(s->b);

                    if (!js_truthy(c)) break;
                }
                if (s->d) js_exec_list(s->d, sc);
                if (js_completion == 2) { js_completion = 0; break; }
                if (js_completion == 3) { js_completion = 0; }
                if (js_completion == 1) return 1;
                if (s->c) (void)js_eval_expr(s->c);
                if (++guard > 200000) { js_set_err("loop limit"); break; }
            }
            break;
        }
        case A_RETURN:
            js_last_ret = s->a ? js_eval_expr(s->a) : jv_undef();
            js_completion = 1;
            return 1;
        case A_BREAK:
            js_completion = 2;
            return 1;
        case A_CONTINUE:
            js_completion = 3;
            return 1;
        default:
            (void)js_eval_expr(s);
            break;
        }
    }
    return js_completion != 0;
}


/* ---- events / timers / script entry ---- */

static void js_eval_code_in_scope(const char *code, JScope *sc, JVal thisv, JVal *args, int nargs)
{
    int save_err = js_parse_err;
    int save_steps = js_steps;

    js_parse_err = 0;
    js_errmsg[0] = 0;
    js_steps = 0;
    AST *prog = js_parse_program(code, (UINT32)b_strlen(code));

    if (js_parse_err) {
        slog("[js] error: ");
        slog(js_errmsg);
        slog("\n");
    } else {
        JScope *callsc = js_scope_new(js_global_scope);

        for (int i = 2; i < nargs && args; i++) (void)i;
        if (args && nargs >= 1) {
            js_bind_local(callsc, "event", args[0]);
        }
        JVal saved_this = js_this_cur;
        JScope *saved_scope = js_cur_scope;
        int saved_comp = js_completion;
        JVal saved_ret = js_last_ret;

        js_this_cur = thisv;
        js_cur_scope = callsc;
        js_completion = 0;
        js_last_ret = jv_undef();
        js_hoist(prog, callsc);
        js_exec_list(prog, callsc);
        if (js_parse_err) {
            slog("[js] error: ");
            slog(js_errmsg);
            slog("\n");
        }
        js_this_cur = saved_this;
        js_cur_scope = saved_scope;
        js_completion = saved_comp;
        js_last_ret = saved_ret;
    }
    js_parse_err = save_err;
    js_steps = save_steps;
    (void)sc;
}

static void js_run_script(const char *code, UINT32 len)
{
    if (!code || !len) return;
    js_parse_err = 0;
    js_errmsg[0] = 0;
    js_steps = 0;
    AST *prog = js_parse_program(code, len);

    if (js_parse_err) {
        slog("[js] syntax error: ");
        slog(js_errmsg);
        slog("\n");
        return;
    }
    js_hoist(prog, js_global_scope);
    js_completion = 0;
    js_last_ret = jv_undef();
    js_this_cur = jv_obj(js_global_obj);
    js_cur_scope = js_global_scope;
    js_exec_list(prog, js_global_scope);
    js_cur_scope = 0;
    if (js_parse_err) {
        slog("[js] error: ");
        slog(js_errmsg);
        slog("\n");
    }
    js_completion = 0;
}

static void js_dispatch_event(BNode *target, const char *type)
{
    if (!target) return;
    JObj *ev = js_new_obj(JK_EVENT);
    JVal evv = jv_obj(ev);

    js_prop_set(ev, "type", jv_cstr(type));
    js_prop_set(ev, "target", js_dom_val(target));
    js_prop_set(ev, "currentTarget", jv_obj(js_global_obj));
    char attr[32];
    int ai = 0;

    attr[ai++] = 'o'; attr[ai++] = 'n';
    for (int i = 0; type[i] && ai < 30; i++) attr[ai++] = type[i];
    attr[ai] = 0;
    for (BNode *n = target; n; n = n->parent) {
        if (n->type == NODE_ELEM) {
            const char *code = dom_attr_val(n, attr);

            if (code) {
                js_prop_set(ev, "currentTarget", js_dom_val(n));
                js_eval_code_in_scope(code, 0, js_dom_val(n), &evv, 1);
            }
        }
        for (BListener *l = js_listeners; l; l = l->next) {
            if (!b_streq(l->event, type)) continue;
            int match = (l->target == 0 && l->node == n) || (l->target == 1 && n == js_doc_root);

            if (match) {
                js_prop_set(ev, "currentTarget", js_dom_val(n));
                JVal a[1];

                a[0] = evv;
                (void)js_call_val(l->fn, js_dom_val(n), a, 1);
            }
        }
        JProp *st = js_prop_find(ev, "__stopped");

        if (st && js_truthy(st->v)) return;
    }
    for (BListener *l = js_listeners; l; l = l->next) {
        if (l->target == 2 && b_streq(l->event, type)) {
            JVal a[1];

            a[0] = evv;
            js_prop_set(ev, "currentTarget", jv_obj(js_global_obj));
            (void)js_call_val(l->fn, jv_obj(js_global_obj), a, 1);
            JProp *st = js_prop_find(ev, "__stopped");

            if (st && js_truthy(st->v)) return;
        }
    }
}

static void js_fire_doc_event(const char *type)
{
    if (js_doc_root) js_dispatch_event(js_doc_root, type);
}

static int js_process_timers(void)
{
    int ran = 0;

    for (int i = 0; i < 32; i++) {
        BTimer *t = &btims[i];

        if (!t->active || t->due > ticks) continue;
        JVal fn = t->fn;
        JVal args[3];
        int nargs = t->nargs;

        for (int k = 0; k < nargs; k++) args[k] = t->args[k];
        if (t->interval) t->due = ticks + t->period;
        else t->active = 0;
        js_parse_err = 0;
        js_steps = 0;
        js_completion = 0;
        (void)js_call_val(fn, jv_obj(js_global_obj), args, nargs);
        ran = 1;
        if (js_parse_err) {
            slog("[js] error: ");
            slog(js_errmsg);
            slog("\n");
        }
    }
    return ran;
}

static void js_reset(BNode *docroot, const char *url)
{
    js_parse_err = 0;
    js_errmsg[0] = 0;
    js_steps = 0;
    js_completion = 0;
    js_last_ret = jv_undef();
    js_listeners = 0;
    b_zero(btims, sizeof btims);
    btimer_next_id = 1;
    js_doc_root = docroot;
    js_html_node = 0;
    js_body_node = 0;
    js_global_scope = 0;
    js_global_obj = 0;
    js_doc_obj = 0;
    js_console_obj = 0;
    js_math_obj = 0;
    js_location_obj = 0;
    js_cur_scope = 0;
    js_depth = 0;
    int n = 0;

    while (url && url[n] && n < BROW_URL_MAX - 1) { js_page_url[n] = url[n]; n++; }
    js_page_url[n] = 0;

    for (BNode *c = docroot ? docroot->first : 0; c; c = c->next) {
        if (dom_is_tag(c, "html")) {
            js_html_node = c;
            for (BNode *h = c->first; h; h = h->next) {
                if (dom_is_tag(h, "body")) js_body_node = h;
            }
            if (!js_body_node) js_body_node = c;
        }
    }
    js_global_obj = js_new_obj(JK_WINDOW);
    js_global_scope = js_scope_new(0);
    js_console_obj = js_new_obj(JK_CONSOLE);
    js_math_obj = js_new_obj(JK_MATH);
    js_location_obj = js_new_obj(JK_LOCATION);
    js_doc_obj = docroot ? js_dom_wrapper(docroot) : 0;
    if (js_doc_obj) js_doc_obj->kind = JK_DOC;
}
