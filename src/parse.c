/* Pattern -> HIR.
 *
 * Upstream does this in two passes, a parser that builds an AST and a translator that turns it into
 * HIR. Flags are lexically scoped and the translator walks in source order, so one pass gives the same
 * result. The AST can still be had, as a by-product. That also serves to report the same error as
 * upstream when there are several: see rx_parse.
 *
 * Recursion happens per group and per nested class, and both are bounded by the nest limit. */
#include "rx_int.h"

#define EOFC UINT32_MAX

typedef struct { rx_hir *h; rx_ast *a; uint32_t depth; bool flags; } item;
typedef struct { item *v; size_t n, cap; } items;

typedef struct {
    rx_ctx *x;
    const uint8_t *s;
    size_t   n, i;
    uint32_t c, clen;           /* the character at i, EOFC at the end */
    uint32_t flags;
    uint32_t nest_limit, open;  /* open: groups and classes being parsed */
    uint8_t  term;
    uint32_t ngroups;
    rx_name *names;
    size_t   nnames, names_cap;
    rx_ast_out *ast;            /* NULL: not wanted */
    size_t   comments_cap;
} P;

/* ---- cursor --------------------------------------------------------------------------------- */

static void load(P *p)
{
    if (p->i >= p->n) { p->c = EOFC; p->clen = 0; return; }
    p->clen = (uint32_t)rx_utf8_decode(p->s + p->i, p->n - p->i, &p->c);  /* validated: never 0 */
}
static void seek(P *p, size_t i) { p->i = i; load(p); }
static bool is_eof(const P *p) { return p->c == EOFC; }
static bool bump(P *p) { p->i += p->clen; load(p); return !is_eof(p); }
/* White_Space, which is too small and too stable to need a table. */
static bool is_space(uint32_t c)
{
    if (c < 0x80) return c == ' ' || (c >= 9 && c <= 13);
    return c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

static void bump_space(P *p)
{
    if (!(p->flags & RX_EXTENDED)) return;
    while (!is_eof(p)) {
        if (is_space(p->c)) bump(p);
        else if (p->c == '#') {
            size_t start = p->i;
            while (!is_eof(p) && p->c != '\n') bump(p);
            rx_ast_out *a = p->ast;
            if (a && (!a->ncomments || a->comments[a->ncomments - 1].start < start)) {      /* not seen before a seek back */
                if (a->ncomments >= p->comments_cap) a->comments = rx_grow(p->x, a->comments, a->ncomments, &p->comments_cap, sizeof *a->comments);
                a->comments[a->ncomments++] = (rx_span){start, p->i};
            }
            bump(p);
        } else break;
    }
}
static bool bump_bump_space(P *p) { if (!bump(p)) return false; bump_space(p); return !is_eof(p); }

static bool bump_if(P *p, const char *prefix)
{
    size_t n = strlen(prefix);
    if (p->n - p->i < n || memcmp(p->s + p->i, prefix, n) != 0) return false;
    seek(p, p->i + n);
    return true;
}

static uint32_t char_at(const P *p, size_t i, size_t *len)
{
    uint32_t c = EOFC;
    if (i >= p->n) { *len = 0; return EOFC; }
    *len = rx_utf8_decode(p->s + i, p->n - i, &c);
    return c;
}
static uint32_t peek(const P *p) { size_t l; return char_at(p, p->i + p->clen, &l); }

/* The next character past whitespace and, as upstream has it, past the '#' that opens a comment. */
static uint32_t peek_space(const P *p)
{
    if (!(p->flags & RX_EXTENDED)) return peek(p);
    size_t start = p->i + p->clen, len;
    bool comment = false;
    for (size_t i = start;; i += len) {
        uint32_t c = char_at(p, i, &len);
        if (c == EOFC) return char_at(p, start, &len);
        if (is_space(c)) continue;
        if (!comment && c == '#') comment = true;
        else return c;
    }
}

static _Noreturn void fail(P *p, rx_status e, size_t start, size_t end) { rx_fail(p->x, e, start, end); }
static _Noreturn void fail_here(P *p, rx_status e) { rx_fail(p->x, e, p->i, p->i + p->clen); }

/* Adds the case variants, for RX_ICASE. */
static void fold(P *p, rx_class *c, bool unicode, size_t start, size_t end)
{
    if (!RX_WITH_UNICODE_CASE && unicode && c->n) fail(p, RX_E_CASE_UNAVAILABLE, start, end);
    rx_class_fold(p->x, c, unicode);
}

static uint32_t deeper(P *p, uint32_t depth, size_t start)
{
    if (depth >= p->nest_limit) fail(p, RX_E_NEST_LIMIT, start, p->i);
    return depth + 1;
}
static void enter(P *p, size_t start) { p->open = deeper(p, p->open, start); }

/* ---- AST ------------------------------------------------------------------------------------ */

/* The AST is a by-product of parsing, made only on request: NULL wherever it is not wanted. */
static rx_ast *ast_new(P *p, rx_akind k, size_t start, size_t end)
{
    if (!p->ast) return NULL;
    rx_ast *a = rx_alloc(p->x, sizeof *a);
    memset(a, 0, sizeof *a);
    a->kind = (uint8_t)k;
    a->span = (rx_span){start, end};
    return a;
}

static void ast_subs(P *p, rx_ast *a, const item *v, size_t n)
{
    if (!a) return;
    a->subs = rx_alloc(p->x, n * sizeof *a->subs);
    a->n = (uint32_t)n;
    for (size_t i = 0; i < n; i++) a->subs[i] = v[i].a;
}

static void push(P *p, items *v, rx_hir *h, rx_ast *a, uint32_t depth, bool flags)
{
    if (v->n >= v->cap) v->v = rx_grow(p->x, v->v, v->n, &v->cap, sizeof *v->v);
    v->v[v->n++] = (item){h, a, depth, flags};
}
static void push_ast(P *p, items *v, rx_ast *a) { if (p->ast) push(p, v, NULL, a, 0, false); }

/* None: empty. One: itself. More: a node of kind k around them. */
static rx_ast *ast_join(P *p, rx_akind k, const items *v, size_t start)
{
    if (!p->ast) return NULL;
    if (!v->n) return ast_new(p, RX_A_EMPTY, start, start);
    if (v->n == 1) return v->v[0].a;
    rx_ast *a = ast_new(p, k, v->v[0].a->span.start, v->v[v->n - 1].a->span.end);
    ast_subs(p, a, v->v, v->n);
    return a;
}

static rx_str text_of(const P *p, size_t start, size_t end) { return (rx_str){(const char *)p->s + start, end - start}; }

static rx_hir **hirs_of(P *p, const items *v)
{
    rx_hir **h = rx_alloc(p->x, v->n * sizeof *h);
    for (size_t i = 0; i < v->n; i++) h[i] = v->v[i].h;
    return h;
}

/* ---- escapes and primitives ----------------------------------------------------------------- */

typedef enum { PR_LIT, PR_LOOK, PR_DOT, PR_PERL, PR_UNICODE } prim_kind;
typedef struct {
    prim_kind kind;
    size_t    start, end;
    uint32_t  c;                /* PR_LIT: the codepoint. PR_PERL: the letter */
    bool      hex2;             /* PR_LIT: written \xNN, which names a byte when Unicode is off */
    rx_look   look;
    rx_class  cls;              /* PR_UNICODE */
    uint8_t   form;             /* these are for the AST, see rx_ast */
    bool      negated;
    uint32_t  word;             /* PR_LOOK: which one, as in rx_ast.c */
    rx_str    name, value;
} prim;

static rx_ast *ast_prim(P *p, const prim *pr)
{
    static const uint8_t kinds[] = {[PR_LIT] = RX_A_LITERAL, [PR_LOOK] = RX_A_LOOK, [PR_DOT] = RX_A_DOT, [PR_PERL] = RX_A_PERL, [PR_UNICODE] = RX_A_UNICODE};
    rx_ast *a = ast_new(p, (rx_akind)kinds[pr->kind], pr->start, pr->end);
    if (!a) return NULL;
    a->form = pr->form;
    a->negated = pr->kind == PR_PERL ? pr->c < 'a' : pr->negated;
    a->c = pr->kind == PR_PERL ? pr->c | 32 : pr->kind == PR_LOOK ? pr->word : pr->c;
    a->name = pr->name;
    a->value = pr->value;
    return a;
}

/* An AST does not care what a pattern means, so for one everything is allowed. */
static bool uni(const P *p) { return p->ast || !(p->flags & RX_NO_UNICODE); }

static int hex_val(uint32_t c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    c |= 32;
    return c < 0x80 && c >= 'a' && c <= 'f' ? (int)(c - 'a' + 10) : -1;
}

static uint32_t parse_hex(P *p, bool *hex2, uint8_t *form)
{
    int digits = p->c == 'x' ? 2 : p->c == 'u' ? 4 : 8;
    *hex2 = false;
    *form = p->c == 'x' ? RX_LIT_X2 : p->c == 'u' ? RX_LIT_U4 : RX_LIT_U8;
    if (!bump_bump_space(p)) fail_here(p, RX_E_ESCAPE_EOF);
    uint64_t v = 0;
    size_t start = p->i, end;
    if (p->c == '{') {
        bool any = false;
        *form += RX_LIT_X - RX_LIT_X2;
        while (bump_bump_space(p) && p->c != '}') {
            int d = hex_val(p->c);
            if (d < 0) fail_here(p, RX_E_ESCAPE_HEX_DIGIT);
            if (v <= UINT32_MAX) v = v << 4 | (uint64_t)d;
            any = true;
        }
        if (is_eof(p)) fail(p, RX_E_ESCAPE_EOF, start, p->i);
        end = p->i;
        bump_bump_space(p);
        if (!any) fail(p, RX_E_ESCAPE_HEX_EMPTY, start, p->i);
        start++;
    } else {
        for (int k = 0; k < digits; k++) {
            if (k && !bump_bump_space(p)) fail_here(p, RX_E_ESCAPE_EOF);
            int d = hex_val(p->c);
            if (d < 0) fail_here(p, RX_E_ESCAPE_HEX_DIGIT);
            v = v << 4 | (uint64_t)d;
        }
        bump_bump_space(p);
        end = p->i;
        *hex2 = digits == 2;
    }
    if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) fail(p, RX_E_ESCAPE_HEX_INVALID, start, end);
    return (uint32_t)v;
}

/* \pL, \p{Greek}, \p{sc=Greek}, \P{...}. Entered on the p. */
static void parse_unicode_class(P *p, prim *pr)
{
    bool negated = pr->negated = p->c == 'P';
    if (!bump_bump_space(p)) fail_here(p, RX_E_ESCAPE_EOF);
    char *name = rx_alloc(p->x, p->n - p->i + 4);
    size_t n = 0, nlen, voff = 0;
    if (p->c == '{') {
        while (bump_bump_space(p) && p->c != '}') { memcpy(name + n, p->s + p->i, p->clen); n += p->clen; }
        if (is_eof(p)) fail_here(p, RX_E_ESCAPE_EOF);
        bump(p);
        nlen = n;
        /* != first, then :, then = */
        pr->form = 'n';
        for (size_t i = 0; !voff && i + 1 < n; i++) if (name[i] == '!' && name[i + 1] == '=') { nlen = i; voff = i + 2; negated = !negated; pr->form = '!'; }
        for (size_t i = 0; !voff && i < n; i++) if (name[i] == ':') { nlen = i; voff = i + 1; pr->form = ':'; }
        for (size_t i = 0; !voff && i < n; i++) if (name[i] == '=') { nlen = i; voff = i + 1; pr->form = '='; }
    } else {
        if (p->c == '\\') fail_here(p, RX_E_UNICODE_CLASS_INVALID);
        memcpy(name, p->s + p->i, p->clen);
        nlen = p->clen;
        bump_bump_space(p);
    }
    pr->kind = PR_UNICODE;
    pr->name = (rx_str){name, nlen};
    if (voff) pr->value = (rx_str){name + voff, n - voff};
    if (p->ast) return;                 /* whether there is such a property is not our business */
    if (!uni(p)) fail(p, RX_E_UNICODE_NOT_ALLOWED, pr->start, p->i);
    int r = rx_uni_lookup(p->x, name, nlen, voff ? name + voff : NULL, voff ? n - voff : 0, &pr->cls);
    if (r) fail(p, r == 1 ? RX_E_PROPERTY_NOT_FOUND : RX_E_PROPERTY_VALUE_NOT_FOUND, pr->start, p->i);
    if (p->flags & RX_ICASE) fold(p, &pr->cls, true, pr->start, p->i);
    if (negated) rx_class_negate(p->x, &pr->cls, 0x10FFFF);
}

/* \b{start} and friends. Entered on the {; leaves the cursor there if it is a repetition instead. */
static bool parse_special_word(P *p, size_t wb_start, rx_look *look, uint32_t *word)
{
    size_t start = p->i;
#define WORD_CHAR(c) (((c) >= 'A' && (c) <= 'Z') || ((c) >= 'a' && (c) <= 'z') || (c) == '-')
    if (!bump_bump_space(p)) fail(p, RX_E_WORD_EOF, wb_start, p->i);
    size_t contents = p->i, n = 0;
    if (!WORD_CHAR(p->c)) { seek(p, start); return false; }
    char buf[16];
    while (!is_eof(p) && WORD_CHAR(p->c)) {
        if (n < sizeof buf - 1) buf[n++] = (char)p->c;
        bump_bump_space(p);
    }
#undef WORD_CHAR
    buf[n] = 0;
    if (p->c != '}') fail(p, RX_E_WORD_UNCLOSED, start, p->i);
    size_t end = p->i;
    bump(p);
    if (!strcmp(buf, "start")) { *look = RX_L_WSTART_A; *word = 's'; }
    else if (!strcmp(buf, "end")) { *look = RX_L_WEND_A; *word = 'e'; }
    else if (!strcmp(buf, "start-half")) { *look = RX_L_WSTART_HALF_A; *word = 'S'; }
    else if (!strcmp(buf, "end-half")) { *look = RX_L_WEND_HALF_A; *word = 'E'; }
    else fail(p, RX_E_WORD_UNRECOGNIZED, contents, end);
    return true;
}

static prim parse_escape(P *p)
{
    prim pr = {.kind = PR_LIT, .start = p->i};
    if (!bump(p)) fail(p, RX_E_ESCAPE_EOF, pr.start, p->i);
    uint32_t c = p->c;
    if ((p->flags & RX_OCTAL) && c >= '0' && c <= '7') {
        /* up to three digits; always a codepoint, never a byte as \xNN can be */
        pr.c = 0;
        for (int k = 0; k < 3 && p->c >= '0' && p->c <= '7'; k++) { pr.c = pr.c * 8 + (p->c - '0'); bump(p); }
        pr.end = p->i;
        pr.form = RX_LIT_OCTAL;
        return pr;
    }
    if (c >= '0' && c <= '9' && !(p->flags & RX_OCTAL)) fail(p, RX_E_BACKREFERENCE, pr.start, p->i + 1);
    if (c == 'x' || c == 'u' || c == 'U') { pr.c = parse_hex(p, &pr.hex2, &pr.form); pr.end = p->i; return pr; }
    if (c == 'p' || c == 'P') { parse_unicode_class(p, &pr); pr.end = p->i; return pr; }
    bump(p);
    pr.end = p->i;
    pr.c = pr.word = c;
    pr.form = RX_LIT_SPECIAL;
    rx_look look;
    switch (c) {
    case 'd': case 's': case 'w': case 'D': case 'S': case 'W': pr.kind = PR_PERL; return pr;
    case 'a': pr.c = 7; return pr;
    case 'f': pr.c = 12; return pr;
    case 't': pr.c = 9; return pr;
    case 'n': pr.c = 10; return pr;
    case 'r': pr.c = 13; return pr;
    case 'v': pr.c = 11; return pr;
    case 'A': pr.kind = PR_LOOK; pr.look = RX_L_START; return pr;
    case 'z': pr.kind = PR_LOOK; pr.look = RX_L_END; return pr;
    case 'b':
        look = RX_L_WORD_A;
        if (p->c == '{' && parse_special_word(p, pr.start, &look, &pr.word)) pr.end = p->i;
        break;
    case 'B': look = RX_L_NWORD_A; break;
    case '<': look = RX_L_WSTART_A; break;
    case '>': look = RX_L_WEND_A; break;
    default:
        /* any other ASCII punctuation or space escapes itself; letters are reserved */
        if (c >= 0x80 || (c | 32) - 'a' < 26 || c - '0' < 10) fail(p, RX_E_ESCAPE_UNRECOGNIZED, pr.start, pr.end);
        pr.form = rx_is_meta(c) ? RX_LIT_META : RX_LIT_SUPERFLUOUS;
        return pr;
    }
    pr.kind = PR_LOOK;
    pr.look = uni(p) ? look + (RX_L_WORD_U - RX_L_WORD_A) : look;
    return pr;
}

/* A literal is a codepoint, except that with Unicode off \xNN above 7F is that byte. */
static bool lit_is_byte(P *p, const prim *pr)
{
    if (uni(p) || !pr->hex2 || pr->c < 0x80) return false;
    if (!(p->flags & RX_BYTES)) fail(p, RX_E_INVALID_UTF8, pr->start, pr->end);
    return true;
}

static void add_perl(P *p, uint32_t letter, size_t start, size_t end, rx_class *out)
{
    rx_class c = {0};
    uint32_t k = letter | 32;
    bool u = uni(p);
    if (u) {
        if (!rx_uni_perl(p->x, k, &c)) fail(p, RX_E_PERL_UNAVAILABLE, start, end);
    } else if (k == 's') {
        rx_class_push(p->x, &c, 9, 13);
        rx_class_push(p->x, &c, ' ', ' ');
    } else {
        rx_class_push(p->x, &c, '0', '9');
        if (k == 'w') {
            rx_class_push(p->x, &c, 'A', 'Z');
            rx_class_push(p->x, &c, '_', '_');
            rx_class_push(p->x, &c, 'a', 'z');
        }
    }
    if (letter != k) {
        if (!u && !(p->flags & RX_BYTES)) fail(p, RX_E_INVALID_UTF8, start, end);
        rx_class_negate(p->x, &c, u ? 0x10FFFF : 0xFF);
    }
    rx_class_union(p->x, out, &c);
}

static void fold_and_negate(P *p, rx_class *c, bool negated, size_t start)
{
    if (p->flags & RX_ICASE) fold(p, c, uni(p), start, p->i);
    if (negated) rx_class_negate(p->x, c, uni(p) ? 0x10FFFF : 0xFF);
    if (!uni(p) && !(p->flags & RX_BYTES) && c->n && c->r[c->n - 1].hi > 0x7F)
        fail(p, RX_E_INVALID_UTF8, start, p->i);
}

static rx_hir *hir_dot(P *p, size_t start)
{
    bool u = uni(p);
    if (!(p->flags & RX_BYTES) && (!u || p->term > 0x7F)) fail(p, RX_E_INVALID_UTF8, start, p->i);
    rx_class c = {0};
    if (!(p->flags & RX_DOTALL)) {
        if (p->flags & RX_CRLF) { rx_class_push(p->x, &c, '\n', '\n'); rx_class_push(p->x, &c, '\r', '\r'); }
        else {
            if (u && p->term > 0x7F) fail(p, RX_E_LINE_TERMINATOR, start, p->i);
            rx_class_push(p->x, &c, p->term, p->term);
        }
    }
    rx_class_negate(p->x, &c, u ? 0x10FFFF : 0xFF);
    return rx_mk_class(p->x, &c, u);
}

static rx_hir *prim_hir(P *p, prim *pr)
{
    rx_class c = {0};
    uint8_t buf[4];
    switch (pr->kind) {
    case PR_LOOK: return rx_mk_look(p->x, pr->look);
    case PR_DOT: return hir_dot(p, pr->start);
    case PR_UNICODE: return rx_mk_class(p->x, &pr->cls, true);
    case PR_PERL: add_perl(p, pr->c, pr->start, pr->end, &c); return rx_mk_class(p->x, &c, uni(p));
    default: break;
    }
    if (lit_is_byte(p, pr)) { buf[0] = (uint8_t)pr->c; return rx_mk_lit(p->x, buf, 1); }
    if ((p->flags & RX_ICASE) && (uni(p) ? !RX_WITH_UNICODE_CASE || rx_uni_has_fold(pr->c) : pr->c < 0x80 && (pr->c | 32) - 'a' < 26)) {
        rx_class_push(p->x, &c, pr->c, pr->c);
        fold(p, &c, uni(p), pr->start, pr->end);
        return rx_mk_class(p->x, &c, uni(p));
    }
    return rx_mk_lit(p->x, buf, rx_utf8_encode(pr->c, buf));
}

/* ---- bracketed classes ---------------------------------------------------------------------- */

static const struct { char name[8]; uint8_t n, r[8]; } ascii_classes[] = {
    {"alnum", 3, {'0', '9', 'A', 'Z', 'a', 'z'}}, {"alpha", 2, {'A', 'Z', 'a', 'z'}},
    {"ascii", 1, {0, 0x7F}},                      {"blank", 2, {'\t', '\t', ' ', ' '}},
    {"cntrl", 2, {0, 0x1F, 0x7F, 0x7F}},          {"digit", 1, {'0', '9'}},
    {"graph", 1, {'!', '~'}},                     {"lower", 1, {'a', 'z'}},
    {"print", 1, {' ', '~'}},                     {"punct", 4, {'!', '/', ':', '@', '[', '`', '{', '~'}},
    {"space", 2, {9, 13, ' ', ' '}},              {"upper", 1, {'A', 'Z'}},
    {"word", 4, {'0', '9', 'A', 'Z', '_', '_', 'a', 'z'}},
    {"xdigit", 3, {'0', '9', 'A', 'F', 'a', 'f'}},
};

/* [:name:] or [:^name:]; anything else leaves the cursor alone and is an ordinary nested class. */
static bool parse_ascii_class(P *p, rx_class *out, items *list)
{
    size_t i = p->i + 1, start = p->i;
    if (i >= p->n || p->s[i] != ':') return false;
    bool negated = ++i < p->n && p->s[i] == '^';
    if (negated) i++;
    size_t name = i;
    while (i < p->n && p->s[i] != ':') i++;
    if (i + 1 >= p->n || p->s[i + 1] != ']') return false;
    for (size_t k = 0; k < sizeof ascii_classes / sizeof *ascii_classes; k++) {
        if (strlen(ascii_classes[k].name) != i - name || memcmp(ascii_classes[k].name, p->s + name, i - name)) continue;
        rx_class c = {0};
        for (size_t r = 0; r < ascii_classes[k].n; r++)
            rx_class_push(p->x, &c, ascii_classes[k].r[2 * r], ascii_classes[k].r[2 * r + 1]);
        seek(p, i + 2);
        fold_and_negate(p, &c, negated, start);
        rx_class_union(p->x, out, &c);
        rx_ast *a = ast_new(p, RX_A_ASCII, start, p->i);
        if (a) { a->name = text_of(p, name, i); a->negated = negated; }
        push_ast(p, list, a);
        return true;
    }
    return false;
}

static prim parse_class_item(P *p)
{
    if (p->c == '\\') return parse_escape(p);
    prim pr = {.kind = PR_LIT, .start = p->i, .c = p->c};
    bump(p);
    pr.end = p->i;
    return pr;
}

static uint32_t class_lit(P *p, const prim *pr)
{
    if (!uni(p) && !lit_is_byte(p, pr) && pr->c > 0x7F) fail(p, RX_E_UNICODE_NOT_ALLOWED, pr->start, pr->end);
    return pr->c;
}

static void parse_class_range(P *p, size_t open, size_t opened, rx_class *out, items *list)
{
    prim a = parse_class_item(p);
    bump_space(p);
    if (is_eof(p)) fail(p, RX_E_CLASS_UNCLOSED, open, opened);
    uint32_t next;
    if (p->c != '-' || (next = peek_space(p)) == ']' || next == '-') {
        switch (a.kind) {
        case PR_LIT: { uint32_t c = class_lit(p, &a); rx_class_push(p->x, out, c, c); break; }
        case PR_PERL: add_perl(p, a.c, a.start, a.end, out); break;
        case PR_UNICODE: rx_class_union(p->x, out, &a.cls); break;
        default: fail(p, RX_E_CLASS_ESCAPE_INVALID, a.start, a.end);
        }
        push_ast(p, list, ast_prim(p, &a));
        return;
    }
    if (!bump_bump_space(p)) fail(p, RX_E_CLASS_UNCLOSED, open, opened);
    prim b = parse_class_item(p);
    if (a.kind != PR_LIT) fail(p, RX_E_CLASS_RANGE_LITERAL, a.start, a.end);
    if (b.kind != PR_LIT) fail(p, RX_E_CLASS_RANGE_LITERAL, b.start, b.end);
    if (a.c > b.c) fail(p, RX_E_CLASS_RANGE_INVALID, a.start, b.end);
    uint32_t lo = class_lit(p, &a), hi = class_lit(p, &b);
    rx_class_push(p->x, out, lo, hi);
    if (p->ast) {
        item ends[2] = {{.a = ast_prim(p, &a)}, {.a = ast_prim(p, &b)}};
        rx_ast *r = ast_new(p, RX_A_RANGE, a.start, b.end);
        ast_subs(p, r, ends, 2);
        push_ast(p, list, r);
    }
}

static void class_op(P *p, uint32_t op, rx_class *lhs, rx_class *rhs, size_t start)
{
    uint32_t max = uni(p) ? 0x10FFFF : 0xFF;
    rx_class_canon(lhs);
    rx_class_canon(rhs);
    if (p->flags & RX_ICASE) { fold(p, lhs, uni(p), start, p->i); fold(p, rhs, uni(p), start, p->i); }
    if (op == '&') rx_class_intersect(p->x, lhs, rhs);
    else if (op == '-') rx_class_difference(p->x, lhs, rhs, max);
    else rx_class_symdiff(p->x, lhs, rhs, max);
}

/* Entered on the [. Returns the nesting depth, counted the way upstream's AST does. */
static uint32_t parse_class(P *p, rx_class *out, rx_ast **ast)
{
    size_t open = p->i;
    enter(p, open);
    if (!bump_bump_space(p)) fail(p, RX_E_CLASS_UNCLOSED, open, p->i);
    bool negated = p->c == '^';
    if (negated && !bump_bump_space(p)) fail(p, RX_E_CLASS_UNCLOSED, open, p->i);

    rx_class cur = {0}, lhs = {0};
    size_t   nitems = 0;                /* in cur */
    uint32_t depth = 0, lhs_depth = 0, op = 0;
    items    list = {0};                /* cur, for the AST */
    item     tree[2] = {0};             /* lhs and rhs */
    while (p->c == '-') {
        rx_class_push(p->x, &cur, '-', '-');
        push_ast(p, &list, ast_prim(p, &(prim){.kind = PR_LIT, .start = p->i, .end = p->i + 1, .c = '-'}));
        nitems++;
        if (!bump_bump_space(p)) fail(p, RX_E_CLASS_UNCLOSED, open, open);
    }
    if (!nitems && p->c == ']') {
        rx_class_push(p->x, &cur, ']', ']');
        push_ast(p, &list, ast_prim(p, &(prim){.kind = PR_LIT, .start = p->i, .end = p->i + 1, .c = ']'}));
        nitems++;
        if (!bump_bump_space(p)) fail(p, RX_E_CLASS_UNCLOSED, open, p->i);
    }
    const size_t opened = p->i;         /* errors show all of [^ */
    for (;;) {
        bump_space(p);
        if (is_eof(p)) fail(p, RX_E_CLASS_UNCLOSED, open, opened);
        uint32_t c = p->c;
        bool is_op = (c == '&' || c == '-' || c == '~') && peek(p) == c;
        if (c == '[') {
            if (!parse_ascii_class(p, &cur, &list)) {
                rx_class sub = {0};
                rx_ast *a = NULL;
                uint32_t d = parse_class(p, &sub, &a);
                push_ast(p, &list, a);
                if (d > depth) depth = d;
                rx_class_union(p->x, &cur, &sub);
            }
            nitems++;
        } else if (is_op || c == ']') {
            if (nitems > 1) depth = deeper(p, depth, open);     /* a union node */
            tree[1].a = ast_join(p, RX_A_UNION, &list, p->i);
            list.n = 0;
            if (op) {
                class_op(p, op, &lhs, &cur, open);
                depth = deeper(p, depth > lhs_depth ? depth : lhs_depth, open);
            } else {
                rx_class_canon(&cur);
                lhs = cur;
            }
            if (p->ast && op) {
                rx_ast *a = ast_new(p, RX_A_OP, tree[0].a->span.start, tree[1].a->span.end);
                a->c = op;
                ast_subs(p, a, tree, 2);
                tree[0].a = a;
            } else tree[0].a = tree[1].a;
            bump(p);
            if (c == ']') break;
            bump(p);
            op = c;
            lhs_depth = depth;
            cur = (rx_class){0};
            nitems = 0;
            depth = 0;
        } else {
            parse_class_range(p, open, opened, &cur, &list);
            nitems++;
        }
    }
    fold_and_negate(p, &lhs, negated, open);
    *out = lhs;
    if ((*ast = ast_new(p, RX_A_CLASS, open, p->i))) { (*ast)->negated = negated; ast_subs(p, *ast, tree, 1); }
    p->open--;
    return deeper(p, depth, open);
}

/* ---- groups and repetition ------------------------------------------------------------------ */

/* Folds a run of items into one; an empty run is the empty regex. */
static item finish_cat(P *p, const items *v, size_t start)
{
    uint32_t depth = 0;
    for (size_t i = 0; i < v->n; i++) if (v->v[i].depth > depth) depth = v->v[i].depth;
    if (v->n > 1) depth = deeper(p, depth, start);
    return (item){rx_mk_cat(p->x, hirs_of(p, v), v->n), ast_join(p, RX_A_CAT, v, start), depth, false};
}

/* Entered just past the "(?"; returns on the ':' or ')'. */
static size_t parse_flags(P *p, uint32_t *flags)
{
    static const char letters[] = "imsUxRu";
    static const uint32_t bits[] = {RX_ICASE, RX_MULTILINE, RX_DOTALL, RX_SWAP_GREED, RX_EXTENDED, RX_CRLF, RX_NO_UNICODE};
    uint32_t seen = 0;
    bool neg = false, dangling = false;
    size_t n = 0, neg_at = 0, at[7] = {0};
#define FIRST_AT(i) (p->x->err.has_other = true, p->x->err.other.start = (i), p->x->err.other.end = (i) + 1)
    for (; p->c != ':' && p->c != ')'; n++) {
        if (p->c == '-') {
            if (neg) { FIRST_AT(neg_at); fail_here(p, RX_E_FLAG_REPEATED_NEGATION); }
            neg = dangling = true;
            neg_at = p->i;
        } else {
            const char *l = p->c < 0x80 && p->c ? strchr(letters, (int)p->c) : NULL;
            if (!l) fail_here(p, RX_E_FLAG_UNRECOGNIZED);
            uint32_t bit = bits[l - letters];
            if (seen & bit) { FIRST_AT(at[l - letters]); fail_here(p, RX_E_FLAG_DUPLICATE); }
            at[l - letters] = p->i;
            seen |= bit;
            dangling = false;
            if (neg != (bit == RX_NO_UNICODE)) *flags &= ~bit; else *flags |= bit;
        }
        if (!bump(p)) fail_here(p, RX_E_FLAG_EOF);
    }
#undef FIRST_AT
    if (dangling) fail(p, RX_E_FLAG_DANGLING_NEGATION, neg_at, neg_at + 1);
    return n;
}

static bool is_name_char(uint32_t c, bool first)
{
    if (c < 0x80) {
        if (c == '_' || (c | 32) - 'a' < 26) return true;
        return !first && (c == '.' || c == '[' || c == ']' || (c >= '0' && c <= '9'));
    }
    return rx_uni_in_set(rx_uni_alpha, c) || (!first && rx_uni_in_set(rx_uni_number, c));
}

static void parse_group_name(P *p, uint32_t group)
{
    if (is_eof(p)) fail_here(p, RX_E_GROUP_NAME_EOF);
    size_t start = p->i;
    while (p->c != '>') {
        if (!is_name_char(p->c, p->i == start)) fail_here(p, RX_E_GROUP_NAME_INVALID);
        if (!bump(p)) fail_here(p, RX_E_GROUP_NAME_EOF);
    }
    size_t len = p->i - start;
    bump(p);
    if (!len) fail(p, RX_E_GROUP_NAME_EMPTY, start, start);
    for (size_t i = 0; i < p->nnames; i++)
        if (p->names[i].len == len && !memcmp(p->s + p->names[i].off, p->s + start, len)) {
            p->x->err.has_other = true;
            p->x->err.other.start = p->names[i].off;
            p->x->err.other.end = p->names[i].off + len;
            fail(p, RX_E_GROUP_NAME_DUPLICATE, start, start + len);
        }
    if (p->nnames >= p->names_cap) p->names = rx_grow(p->x, p->names, p->nnames, &p->names_cap, sizeof *p->names);
    p->names[p->nnames++] = (rx_name){group, start, len};
}

static item parse_body(P *p, uint32_t level);

/* Entered on the (. */
static void parse_group(P *p, uint32_t level, items *cat)
{
    size_t open = p->i;
    uint32_t outer = p->flags, group = 0;
    bump(p);
    bump_space(p);
    if (bump_if(p, "?=") || bump_if(p, "?!") || bump_if(p, "?<=") || bump_if(p, "?<!"))
        fail(p, RX_E_LOOKAROUND, open, p->i);
    size_t inner = p->i;
    bool with_p = false;
    rx_str name = {0}, flag_text = {0};
    if ((with_p = bump_if(p, "?P<")) || bump_if(p, "?<")) {
        group = ++p->ngroups;
        size_t at = p->i;
        parse_group_name(p, group);
        name = text_of(p, at, at + p->names[p->nnames - 1].len);
    } else if (bump_if(p, "?")) {
        if (is_eof(p)) fail(p, RX_E_GROUP_UNCLOSED, open, open + 1);
        uint32_t flags = p->flags;
        size_t at = p->i, nflags = parse_flags(p, &flags);
        flag_text = text_of(p, at, p->i);
        bool only_flags = p->c == ')';
        bump(p);
        p->flags = flags;
        if (only_flags) {
            if (!nflags) fail(p, RX_E_REP_MISSING, inner, inner);       /* "(?)" */
            rx_ast *a = ast_new(p, RX_A_FLAGS, open, p->i);
            if (a) a->value = flag_text;
            push(p, cat, rx_mk(p->x, RX_H_EMPTY), a, 0, true);
            return;                     /* in force until the enclosing group closes */
        }
    } else group = ++p->ngroups;

    enter(p, open);
    item body = parse_body(p, level + 1);
    if (is_eof(p)) fail(p, RX_E_GROUP_UNCLOSED, open, open + 1);
    p->flags = outer;
    bump(p);
    p->open--;
    if (group) body.h = rx_mk_cap(p->x, body.h, group, name);
    rx_ast *a = ast_new(p, RX_A_GROUP, open, p->i);
    if (a) {
        a->group = group;
        a->name = name;
        a->value = flag_text;
        a->form = with_p ? 'P' : 0;
        ast_subs(p, a, &body, 1);
    }
    push(p, cat, body.h, a, deeper(p, body.depth, open), false);
}

/* A decimal with optional surrounding whitespace, and where it starts. False if there are no digits. */
static bool parse_decimal(P *p, uint32_t *out, size_t *where)
{
    while (!is_eof(p) && is_space(p->c)) bump(p);
    size_t start = *where = p->i;
    uint64_t v = 0;
    bool any = false;
    while (p->c >= '0' && p->c <= '9') {
        if (v <= UINT32_MAX) v = v * 10 + (p->c - '0');
        any = true;
        bump_bump_space(p);
    }
    size_t end = p->i;
    while (!is_eof(p) && is_space(p->c)) bump_bump_space(p);
    if (v > UINT32_MAX) fail(p, RX_E_DECIMAL_INVALID, start, end);
    *out = (uint32_t)v;
    return any;
}

static void parse_repetition(P *p, items *cat)
{
    size_t start = p->i;
    uint8_t form = (uint8_t)p->c;
    if (!cat->n || cat->v[cat->n - 1].flags) fail(p, RX_E_REP_MISSING, start, start);
    uint32_t min = p->c == '+', max = p->c == '?' ? 1 : RX_INF;
    bool more, unbounded = p->c != '?';
    if (p->c == '{') {
        if (!bump_bump_space(p)) fail(p, RX_E_REP_COUNT_UNCLOSED, start, p->i);
        size_t num;
        bool has_min = parse_decimal(p, &min, &num);
        if (is_eof(p)) fail(p, RX_E_REP_COUNT_UNCLOSED, start, p->i);
        max = min;
        unbounded = false;
        if (p->c == ',') {
            if (!bump_bump_space(p)) fail(p, RX_E_REP_COUNT_UNCLOSED, start, p->i);
            if (!has_min && (!(p->flags & RX_EMPTY_MIN) || p->c == '}')) fail(p, RX_E_REP_COUNT_EMPTY, num, num);
            if (p->c != '}') {
                form = ',';
                if (!parse_decimal(p, &max, &num)) fail(p, RX_E_REP_COUNT_EMPTY, num, num);
            } else unbounded = true;
        } else if (!has_min) fail(p, RX_E_REP_COUNT_EMPTY, num, num);
        if (p->c != '}') fail(p, RX_E_REP_COUNT_UNCLOSED, start, p->i);
        more = bump_bump_space(p);
    } else more = bump(p);
    bool greedy = !(more && p->c == '?');
    if (!greedy) bump(p);
    if (unbounded) max = RX_INF;
    else if (min > max) fail(p, RX_E_REP_COUNT_INVALID, start, p->i);
    /* UINT32_MAX doubles as "unbounded", so an exact count that large has to be refused here; no
     * size limit would let it through anyway. */
    else if (max == RX_INF) fail(p, RX_E_TOO_BIG, start, p->i);
    item *last = &cat->v[cat->n - 1];
    if (p->ast) {
        rx_ast *a = ast_new(p, RX_A_REP, last->a->span.start, p->i);
        a->form = form;
        a->greedy = greedy;
        a->min = min;
        a->max = max;
        ast_subs(p, a, last, 1);
        last->a = a;
    }
    if (p->flags & RX_SWAP_GREED) greedy = !greedy;
    last->h = rx_mk_rep(p->x, last->h, min, max, greedy);
    last->depth = deeper(p, last->depth, start);
}

/* Everything up to the closing ) of the current group, or the end of the pattern. */
static item parse_body(P *p, uint32_t level)
{
    items cat = {0}, alts = {0};
    const size_t body = p->i;
    size_t start = p->i;                /* of the current branch */
    for (;;) {
        bump_space(p);
        if (is_eof(p)) break;
        switch (p->c) {
        case '(': parse_group(p, level, &cat); continue;
        case ')':
            if (!level) fail_here(p, RX_E_GROUP_UNOPENED);
            break;
        case '|': {
            item it = finish_cat(p, &cat, start);
            push(p, &alts, it.h, it.a, it.depth, false);
            cat.n = 0;
            bump(p);
            start = p->i;
            continue;
        }
        case '[': {
            rx_class c = {0};
            rx_ast *a = NULL;
            uint32_t depth = parse_class(p, &c, &a);
            push(p, &cat, rx_mk_class(p->x, &c, uni(p)), a, depth, false);
            continue;
        }
        case '?': case '*': case '+': case '{': parse_repetition(p, &cat); continue;
        case '\\': { prim pr = parse_escape(p); push(p, &cat, prim_hir(p, &pr), ast_prim(p, &pr), 0, false); continue; }
        default: {
            prim pr = {.kind = PR_LIT, .start = p->i, .c = p->c, .word = p->c};
            bool ml = p->flags & RX_MULTILINE, crlf = p->flags & RX_CRLF;
            if (p->c == '.') pr.kind = PR_DOT;
            else if (p->c == '^') { pr.kind = PR_LOOK; pr.look = !ml ? RX_L_START : crlf ? RX_L_START_CRLF : RX_L_START_LF; }
            else if (p->c == '$') { pr.kind = PR_LOOK; pr.look = !ml ? RX_L_END : crlf ? RX_L_END_CRLF : RX_L_END_LF; }
            bump(p);
            pr.end = p->i;
            push(p, &cat, prim_hir(p, &pr), ast_prim(p, &pr), 0, false);
            continue;
        }
        }
        break;
    }
    item it = finish_cat(p, &cat, start);
    if (!alts.n) return it;
    push(p, &alts, it.h, it.a, it.depth, false);
    uint32_t depth = 0;
    for (size_t i = 0; i < alts.n; i++) if (alts.v[i].depth > depth) depth = alts.v[i].depth;
    rx_ast *a = ast_new(p, RX_A_ALT, body, p->i);
    ast_subs(p, a, alts.v, alts.n);
    return (item){rx_mk_alt(p->x, hirs_of(p, &alts), alts.n), a, deeper(p, depth, body), false};
}

static rx_parsed parse(rx_ctx *x, const uint8_t *pat, size_t len, const rx_options *opt, uint32_t nest_limit, rx_ast_out *ast)
{
    P p = {.x = x, .s = pat, .n = len, .flags = opt->flags, .nest_limit = nest_limit,
           .term = opt->has_line_terminator ? opt->line_terminator : '\n'};
    if (ast) { p.ast = ast; p.flags |= RX_BYTES; p.term = '\n'; }
    load(&p);
    item it = parse_body(&p, 0);
    if (ast) ast->root = it.a;
    return (rx_parsed){it.h, p.names, p.nnames, p.ngroups + 1};
}

/* The same, but returns false on errors, which are left in x->err. */
static bool try_parse(rx_ctx *x, const uint8_t *pat, size_t len, const rx_options *opt, uint32_t nest_limit, rx_ast_out *ast, rx_parsed *out)
{
    rx_jmp outer;
    memcpy(&outer, &x->fail, sizeof outer);
    bool ok = !rx_setjmp(x->fail);
    if (ok) *out = parse(x, pat, len, opt, nest_limit, ast);
    memcpy(&x->fail, &outer, sizeof outer);
    return ok;
}

/* The first node, from the outside in and left to right, that is nested too deeply. */
static const rx_ast *too_deep(const rx_ast *a, uint32_t left)
{
    switch (a->kind) {
    case RX_A_CLASS: case RX_A_REP: case RX_A_GROUP: case RX_A_ALT: case RX_A_CAT: case RX_A_UNION: case RX_A_OP:
        if (!left--) return a;
        break;
    default: break;
    }
    for (uint32_t i = 0; i < a->n; i++) { const rx_ast *t = too_deep(a->subs[i], left); if (t) return t; }
    return NULL;
}

/* Upstream first checks the grammar of the whole pattern, then nesting, then what the pattern means.
 * With one pass, an error of the later kinds can hide one that comes first there. So on such an error
 * the grammar is checked again by itself. Depth is still limited there, as this parser is recursive. */
rx_parsed rx_parse(rx_ctx *x, const uint8_t *pat, size_t len, const rx_options *opt, rx_ast_out *ast)
{
    const uint32_t limit = opt->nest_limit ? opt->nest_limit : 250;
    rx_parsed r = {0};
    for (size_t i = 0, l; i < len; i += l) {
        uint32_t c;
        l = rx_utf8_decode(pat + i, len - i, &c);
        if (!l) rx_fail(x, RX_E_PATTERN_UTF8, i, i + 1);
    }
    if (len >= UINT32_MAX) rx_fail(x, RX_E_TOO_BIG, 0, 0);
    if (try_parse(x, pat, len, opt, limit, ast, &r)) return r;
    rx_error e = x->err;
    if (e.code == RX_E_NEST_LIMIT || (e.code >= RX_E_UNICODE_NOT_ALLOWED && e.code <= RX_E_CASE_UNAVAILABLE)) {
        rx_ast_out grammar = {0};
        parse(x, pat, len, opt, limit > 1000 ? limit : 1000, &grammar);
        const rx_ast *deep = too_deep(grammar.root, limit);
        if (deep) rx_fail(x, RX_E_NEST_LIMIT, deep->span.start, deep->span.end);
    }
    x->err = e;
    rx_rethrow(x);
}
