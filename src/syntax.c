/* HIR construction, properties and printing; AST printing; the public face of the parser. */
#include "rx_int.h"

struct rx_syntax {
    rx_ctx  ctx;                        /* owns everything, this struct included */
    rx_hir *hir, **hirs;                /* hir: the first of hirs */
    size_t  nhirs;
    rx_ast_out ast;
};

/* ---- HIR constructors ----------------------------------------------------------------------- */

static uint32_t sat_add(uint32_t a, uint32_t b) { return a > RX_INF - b ? RX_INF : a + b; }
static uint32_t sat_mul(uint32_t a, uint32_t b) { return a && b > RX_INF / a ? RX_INF : a * b; }

rx_hir *rx_mk(rx_ctx *x, rx_hkind k)
{
    rx_hir *h = rx_alloc(x, sizeof *h);
    memset(h, 0, sizeof *h);
    h->kind = (uint8_t)k;
    return h;
}

rx_hir *rx_mk_lit(rx_ctx *x, const uint8_t *b, size_t n)
{
    uint8_t *copy = rx_alloc(x, n);
    memcpy(copy, b, n);
    rx_hir *h = rx_mk(x, RX_H_LIT);
    h->u.bytes = copy;
    h->n = h->minlen = h->maxlen = (uint32_t)n;
    return h;
}

rx_hir *rx_mk_look(rx_ctx *x, rx_look l) { rx_hir *h = rx_mk(x, RX_H_LOOK); h->look = (uint8_t)l; return h; }

rx_hir *rx_mk_class(rx_ctx *x, const rx_class *c, bool unicode)
{
    uint8_t buf[4];
    uint32_t n = 0;
    rx_range *r = c->r;
    if (!unicode) n = (uint32_t)c->n;
    else for (size_t i = 0; i < c->n; i++) {            /* negation leaves surrogates in; take them out */
        uint32_t lo = r[i].lo, hi = r[i].hi;
        if (lo >= 0xD800 && lo <= 0xDFFF) lo = 0xE000;
        if (hi >= 0xD800 && hi <= 0xDFFF) hi = 0xD7FF;
        if (lo <= hi) r[n++] = (rx_range){lo, hi};
    }
    if (n == 1 && r[0].lo == r[0].hi) {
        if (unicode) return rx_mk_lit(x, buf, rx_utf8_encode(r[0].lo, buf));
        buf[0] = (uint8_t)r[0].lo;
        return rx_mk_lit(x, buf, 1);
    }
    rx_hir *h = rx_mk(x, RX_H_CLASS);
    h->u.ranges = r;
    h->n = n;
    h->unicode = unicode && n;
    if (!n) { h->minlen = h->maxlen = RX_INF; return h; }           /* matches nothing, not even the empty string */
    h->minlen = unicode ? (uint32_t)rx_utf8_encode(r[0].lo, buf) : 1;
    h->maxlen = unicode ? (uint32_t)rx_utf8_encode(r[n - 1].hi, buf) : 1;
    return h;
}

rx_hir *rx_mk_rep(rx_ctx *x, rx_hir *sub, uint32_t min, uint32_t max, bool greedy)
{
    if (sub->maxlen == 0) {             /* repeating the empty string is the same as matching it once */
        if (min > 1) min = 1;
        if (max > 1) max = 1;
    }
    if (max == 0) return rx_mk(x, RX_H_EMPTY);
    if (min == 1 && max == 1) return sub;
    rx_hir *h = rx_mk(x, RX_H_REP);
    h->min = min; h->max = max; h->greedy = greedy;
    h->u.sub = sub;
    h->minlen = sat_mul(sub->minlen, min);
    h->maxlen = max == RX_INF ? RX_INF : sat_mul(sub->maxlen, max);
    return h;
}

rx_hir *rx_mk_cap(rx_ctx *x, rx_hir *sub, uint32_t group, rx_str name)
{
    rx_hir *h = rx_mk(x, RX_H_CAP);
    h->min = group;
    h->name = name;
    h->u.sub = sub;
    h->minlen = sub->minlen;
    h->maxlen = sub->maxlen;
    return h;
}

/* Flattens nested concatenations and joins adjacent literals. */
rx_hir *rx_mk_cat(rx_ctx *x, rx_hir *const *v, size_t n)
{
    size_t total = 0;
    for (size_t i = 0; i < n; i++) total += v[i]->kind == RX_H_CAT ? v[i]->n : v[i]->kind != RX_H_EMPTY;
    if (!total) return rx_mk(x, RX_H_EMPTY);
    rx_hir **flat = rx_alloc(x, total * sizeof *flat);
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        rx_hir *h = v[i];
        if (h->kind == RX_H_CAT) for (uint32_t k = 0; k < h->n; k++) flat[m++] = h->u.subs[k];
        else if (h->kind != RX_H_EMPTY) flat[m++] = h;
    }
    size_t w = 0;
    for (size_t i = 0; i < m;) {
        size_t j = i, bytes = 0;
        while (j < m && flat[j]->kind == RX_H_LIT) bytes += flat[j++]->n;
        if (j - i > 1) {
            uint8_t *b = rx_alloc(x, bytes);
            size_t at = 0;
            for (size_t k = i; k < j; k++) { memcpy(b + at, flat[k]->u.bytes, flat[k]->n); at += flat[k]->n; }
            rx_hir *h = rx_mk(x, RX_H_LIT);
            h->u.bytes = b;
            h->n = h->minlen = h->maxlen = (uint32_t)bytes;
            flat[w++] = h;
            i = j;
        } else flat[w++] = flat[i++];
    }
    if (w == 1) return flat[0];
    rx_hir *h = rx_mk(x, RX_H_CAT);
    h->u.subs = flat;
    h->n = (uint32_t)w;
    for (size_t i = 0; i < w; i++) {
        h->minlen = sat_add(h->minlen, flat[i]->minlen);
        h->maxlen = sat_add(h->maxlen, flat[i]->maxlen);
    }
    return h;
}

/* If h is of this kind and matches exactly one codepoint (or, with !unicode, one byte), adds what it matches to c. */
static bool add_single(rx_ctx *x, const rx_hir *h, rx_hkind kind, bool unicode, rx_class *c)
{
    uint32_t cp = 0;
    if (h->kind != kind) return false;
    if (kind == RX_H_CLASS) {
        /* ASCII is the same in both */
        if (h->unicode != unicode && h->n && h->u.ranges[h->n - 1].hi > 0x7F) return false;
        for (uint32_t i = 0; i < h->n; i++) rx_class_push(x, c, h->u.ranges[i].lo, h->u.ranges[i].hi);
        return true;
    }
    if (unicode) { if (rx_utf8_decode(h->u.bytes, h->n, &cp) != h->n) return false; }
    else { if (h->n != 1) return false; cp = h->u.bytes[0]; }
    rx_class_push(x, c, cp, cp);
    return true;
}

static bool same_atom(const rx_hir *a, const rx_hir *b)
{
    if (a->kind != b->kind) return false;
    if (a->kind == RX_H_LOOK) return a->look == b->look;
    if (a->n != b->n) return false;
    if (a->kind == RX_H_LIT) return !memcmp(a->u.bytes, b->u.bytes, a->n);
    return a->kind == RX_H_CLASS && a->unicode == b->unicode && (!a->n || !memcmp(a->u.ranges, b->u.ranges, a->n * sizeof *a->u.ranges));
}

/* xya|xyb is xy(?:a|b), if x and y can match in one way only: with repetitions, it could change which
 * branch is preferred. NULL if there is nothing to take out. */
static rx_hir *lift_prefix(rx_ctx *x, rx_hir *const *v, size_t n)
{
    if (v[0]->kind != RX_H_CAT) return NULL;
    size_t len = v[0]->n;
    for (size_t i = 1; i < n; i++) {
        if (v[i]->kind != RX_H_CAT) return NULL;
        size_t k = 0;
        while (k < len && k < v[i]->n && same_atom(v[0]->u.subs[k], v[i]->u.subs[k])) k++;
        if (!(len = k)) return NULL;
    }
    rx_hir **alts = rx_alloc(x, n * sizeof *alts), **cat = rx_alloc(x, (len + 1) * sizeof *cat);
    for (size_t i = 0; i < n; i++) alts[i] = rx_mk_cat(x, v[i]->u.subs + len, v[i]->n - len);
    memcpy(cat, v[0]->u.subs, len * sizeof *cat);
    cat[len] = rx_mk_alt(x, alts, n);
    return rx_mk_cat(x, cat, len + 1);
}

rx_hir *rx_mk_alt(rx_ctx *x, rx_hir *const *v, size_t n)
{
    size_t total = 0, m = 0;
    for (size_t i = 0; i < n; i++) total += v[i]->kind == RX_H_ALT ? v[i]->n : 1;
    rx_hir **subs = rx_alloc(x, total * sizeof *subs);
    for (size_t i = 0; i < n; i++) {
        rx_hir *h = v[i];
        if (h->kind == RX_H_ALT) for (uint32_t k = 0; k < h->n; k++) subs[m++] = h->u.subs[k];
        else subs[m++] = h;
    }
    if (m == 1) return subs[0];
    /* a|b and [ab]|[cd] are classes: it does not matter which branch it is. Like upstream, not a mixture */
    for (int k = 0; k < 4; k++) {
        rx_class c = {0};
        size_t i = 0;
        while (i < m && add_single(x, subs[i], k < 2 ? RX_H_LIT : RX_H_CLASS, !(k & 1), &c)) i++;
        if (i == m) { rx_class_canon(&c); return rx_mk_class(x, &c, !(k & 1)); }
    }
    rx_hir *h = lift_prefix(x, subs, m);
    if (h) return h;
    h = rx_mk(x, RX_H_ALT);
    h->u.subs = subs;
    h->n = (uint32_t)m;
    h->minlen = RX_INF;
    for (size_t i = 0; i < m; i++) {
        if (subs[i]->minlen < h->minlen) h->minlen = subs[i]->minlen;
        if (subs[i]->maxlen > h->maxlen) h->maxlen = subs[i]->maxlen;
    }
    return h;
}

/* ---- public constructors -------------------------------------------------------------------- */

#define BUILD(s, expr) do { if (rx_setjmp((s)->ctx.fail)) return NULL; return (expr); } while (0)

rx_syntax *rx_syntax_new(void)
{
    rx_ctx x;
    memset(&x, 0, sizeof x);
    if (rx_setjmp(x.fail)) return NULL;                    /* the first allocation: nothing to free */
    rx_syntax *s = rx_alloc(&x, sizeof *s);
    memset(s, 0, sizeof *s);
    s->ctx.blocks = x.blocks;
    return s;
}

void rx_syntax_free(rx_syntax *s)
{
    if (!s) return;
    rx_ctx x;
    x.blocks = s->ctx.blocks;                           /* s lives in one of these */
    rx_ctx_free(&x);
}

static bool any_null(rx_hir *const *v, size_t n)
{
    for (size_t i = 0; i < n; i++) if (!v[i]) return true;
    return n >= RX_INF;
}

static rx_hir *build_class(rx_ctx *x, const rx_range *r, size_t n, bool unicode)
{
    rx_class c = {0};
    for (size_t i = 0; i < n; i++) rx_class_push(x, &c, r[i].lo, r[i].hi);
    rx_class_canon(&c);
    return rx_mk_class(x, &c, unicode);
}

static rx_hir *build_group(rx_ctx *x, rx_hir *sub, uint32_t group, const char *name, size_t len)
{
    char *copy = NULL;
    if (name) { copy = rx_alloc(x, len + 1); memcpy(copy, name, len); copy[len] = 0; }
    return rx_mk_cap(x, sub, group, (rx_str){copy, name ? len : 0});
}

rx_hir *rx_hir_empty(rx_syntax *s) { BUILD(s, rx_mk(&s->ctx, RX_H_EMPTY)); }
rx_hir *rx_hir_fail(rx_syntax *s) { return rx_hir_class(s, NULL, 0, true); }
rx_hir *rx_hir_literal(rx_syntax *s, const void *bytes, size_t n)
{
    if (!n) return rx_hir_empty(s);
    if (n >= RX_INF) return NULL;
    BUILD(s, rx_mk_lit(&s->ctx, bytes, n));
}
rx_hir *rx_hir_class(rx_syntax *s, const rx_range *r, size_t n, bool unicode)
{
    for (size_t i = 0; i < n; i++) if (r[i].lo > r[i].hi || r[i].hi > (unicode ? 0x10FFFFu : 0xFFu)) return NULL;
    BUILD(s, build_class(&s->ctx, r, n, unicode));
}
rx_hir *rx_hir_assert(rx_syntax *s, rx_look look)
{
    if ((unsigned)look >= RX_L_COUNT) return NULL;
    BUILD(s, rx_mk_look(&s->ctx, look));
}
static rx_hir *build_dot(rx_ctx *x, bool unicode, const char *except)
{
    rx_class c = {0};
    for (; *except; except++) rx_class_push(x, &c, (uint8_t)*except, (uint8_t)*except);
    rx_class_canon(&c);
    rx_class_negate(x, &c, unicode ? 0x10FFFF : 0xFF);
    return rx_mk_class(x, &c, unicode);
}
rx_hir *rx_hir_dot(rx_syntax *s, bool unicode, const char *except)
{
    for (const char *e = except; unicode && *e; e++) if ((uint8_t)*e > 0x7F) return NULL;
    BUILD(s, build_dot(&s->ctx, unicode, except));
}
rx_hir *rx_hir_repeat(rx_syntax *s, rx_hir *sub, uint32_t min, uint32_t max, bool greedy)
{
    if (!sub || min > max || min == RX_INF) return NULL;
    BUILD(s, rx_mk_rep(&s->ctx, sub, min, max, greedy));
}
rx_hir *rx_hir_group(rx_syntax *s, rx_hir *sub, uint32_t group, const char *name, size_t len)
{
    if (!sub || !group || group >= RX_INF / 4) return NULL;
    BUILD(s, build_group(&s->ctx, sub, group, name, len));
}
rx_hir *rx_hir_concat(rx_syntax *s, rx_hir *const *subs, size_t n)
{
    if (any_null(subs, n)) return NULL;
    BUILD(s, rx_mk_cat(&s->ctx, subs, n));
}
rx_hir *rx_hir_alternate(rx_syntax *s, rx_hir *const *subs, size_t n)
{
    if (!n) return rx_hir_fail(s);
    if (any_null(subs, n)) return NULL;
    BUILD(s, rx_mk_alt(&s->ctx, subs, n));
}

/* ---- parsing -------------------------------------------------------------------------------- */

static rx_status parse_into(const rx_str *pats, size_t n, const rx_options *opt, bool ast, rx_syntax **out, rx_error *err)
{
    static const rx_options defaults = {0};
    rx_syntax *s = *out = rx_syntax_new();
    if (err) *err = (rx_error){0};
    if (!s) { if (err) err->code = RX_E_NOMEM; return RX_E_NOMEM; }
    if (rx_setjmp(s->ctx.fail)) {
        rx_error e = (*out)->ctx.err;
        rx_syntax_free(*out);
        *out = NULL;
        if (err) *err = e;
        return e.code;
    }
    if (n > UINT32_MAX / 4) rx_fail(&s->ctx, RX_E_TOO_BIG, 0, 0);
    s->hirs = rx_alloc(&s->ctx, n * sizeof *s->hirs);
    for (size_t i = 0; i < n; i++) {
        const size_t len = pats[i].len;
        uint8_t *copy = rx_alloc(&s->ctx, len + 1);     /* names in the trees point into this */
        if (len) memcpy(copy, pats[i].ptr, len);
        copy[len] = 0;
        s->ctx.err.pattern = (uint32_t)i;
        s->hirs[i] = rx_parse(&s->ctx, copy, len, opt ? opt : &defaults, ast ? &s->ast : NULL).hir;
    }
    if (!ast) { s->nhirs = n; s->hir = n ? s->hirs[0] : NULL; }
    return RX_OK;
}

rx_status rx_syntax_parse(const char *p, size_t len, const rx_options *opt, rx_syntax **out, rx_error *err) { return parse_into(&(rx_str){p, len}, 1, opt, false, out, err); }
rx_status rx_syntax_parse_many(const rx_str *pats, size_t n, const rx_options *opt, rx_syntax **out, rx_error *err) { return parse_into(pats, n, opt, false, out, err); }
rx_status rx_syntax_parse_ast(const char *p, size_t len, const rx_options *opt, rx_syntax **out, rx_error *err) { return parse_into(&(rx_str){p, len}, 1, opt, true, out, err); }
rx_status rx_syntax_translate(const rx_ast *ast, const rx_options *opt, rx_syntax **out, rx_error *err)
{
    rx_options o = opt ? *opt : (rx_options){0};
    rx_buf b = {0};
    rx_status e = RX_E_NOMEM;
    *out = NULL;
    if (err) *err = (rx_error){.code = e};
    o.nest_limit = 1000;                /* that is for text; a tree has been through it, or needs none */
    o.flags |= RX_OCTAL;
    o.flags &= ~(uint32_t)RX_EXTENDED;  /* the text has no spaces but those that count */
    if (rx_ast_print(ast, &b)) e = rx_syntax_parse(b.ptr ? b.ptr : "", b.len, &o, out, err);
    free(b.ptr);
    return e;
}
const rx_hir *rx_syntax_hir(const rx_syntax *s) { return s->hir; }
const rx_hir *const *rx_syntax_hirs(const rx_syntax *s, size_t *n) { *n = s->nhirs; return (const rx_hir *const *)s->hirs; }
const rx_ast *rx_syntax_ast(const rx_syntax *s) { return s->ast.root; }
const rx_span *rx_syntax_comments(const rx_syntax *s, size_t *n) { *n = s->ast.ncomments; return s->ast.comments; }

void rx_line_column(const char *pattern, size_t len, size_t offset, size_t *line, size_t *column)
{
    *line = *column = 1;
    for (size_t i = 0; i < offset && i < len; i++) {
        if (pattern[i] == '\n') { ++*line; *column = 1; }
        else if (((uint8_t)pattern[i] & 0xC0) != 0x80) ++*column;
    }
}

/* ---- properties ----------------------------------------------------------------------------- */

rx_hir_props rx_hir_properties(const rx_hir *h)
{
    rx_hir_props r = {.utf8 = true}, s;
    switch (h->kind) {
    case RX_H_LIT:
        r.literal = r.literal_alt = true;
        for (size_t i = 0, l; i < h->n; i += l) {
            uint32_t cp;
            l = rx_utf8_decode(h->u.bytes + i, h->n - i, &cp);
            if (!l) { r.utf8 = false; break; }
        }
        return r;
    case RX_H_CLASS: r.utf8 = h->unicode || !h->n || h->u.ranges[h->n - 1].hi < 0x80; return r;
    case RX_H_LOOK:
        r.looks = r.looks_prefix = r.looks_suffix = r.looks_prefix_any = r.looks_suffix_any = 1u << h->look;
        return r;
    case RX_H_REP:
        r = rx_hir_properties(h->u.sub);
        r.literal = r.literal_alt = false;
        if (h->min == 0) {
            r.looks_prefix = r.looks_suffix = 0;
            if (r.static_groups) r.static_groups = RX_INF;
        }
        return r;
    case RX_H_CAP:
        r = rx_hir_properties(h->u.sub);
        r.literal = r.literal_alt = false;
        r.groups = sat_add(r.groups, 1);
        r.static_groups = sat_add(r.static_groups, 1);
        return r;
    case RX_H_CAT: {
        bool pre = true;
        r.literal = r.literal_alt = true;
        for (uint32_t i = 0; i < h->n; i++) {
            s = rx_hir_properties(h->u.subs[i]);
            r.looks |= s.looks;
            r.groups = sat_add(r.groups, s.groups);
            r.static_groups = sat_add(r.static_groups, s.static_groups);
            r.utf8 &= s.utf8; r.literal &= s.literal; r.literal_alt &= s.literal_alt;
            if (pre) { r.looks_prefix |= s.looks_prefix; r.looks_prefix_any |= s.looks_prefix_any; }
            if (h->u.subs[i]->maxlen) pre = false;
        }
        for (uint32_t i = h->n; i-- > 0;) {
            s = rx_hir_properties(h->u.subs[i]);
            r.looks_suffix |= s.looks_suffix;
            r.looks_suffix_any |= s.looks_suffix_any;
            if (h->u.subs[i]->maxlen) break;
        }
        return r;
    }
    case RX_H_ALT:
        r = rx_hir_properties(h->u.subs[0]);
        r.literal = false;
        for (uint32_t i = 1; i < h->n; i++) {
            s = rx_hir_properties(h->u.subs[i]);
            r.looks |= s.looks;
            r.looks_prefix &= s.looks_prefix; r.looks_suffix &= s.looks_suffix;
            r.looks_prefix_any |= s.looks_prefix_any; r.looks_suffix_any |= s.looks_suffix_any;
            r.groups = sat_add(r.groups, s.groups);
            if (r.static_groups != s.static_groups) r.static_groups = RX_INF;
            r.utf8 &= s.utf8; r.literal_alt &= s.literal_alt;
        }
        return r;
    default: return r;
    }
}

rx_hir_props rx_hir_props_union(const rx_hir_props *v, size_t n)
{
    if (!n) return (rx_hir_props){.utf8 = true};
    rx_hir_props r = v[0];
    r.literal = false;
    r.literal_alt = false;
    for (size_t i = 1; i < n; i++) {
        r.looks |= v[i].looks;
        r.looks_prefix &= v[i].looks_prefix; r.looks_suffix &= v[i].looks_suffix;
        r.looks_prefix_any |= v[i].looks_prefix_any; r.looks_suffix_any |= v[i].looks_suffix_any;
        r.groups = sat_add(r.groups, v[i].groups);
        if (r.static_groups != v[i].static_groups) r.static_groups = RX_INF;
        r.utf8 &= v[i].utf8;
    }
    return r;
}

size_t rx_hir_memory(const rx_hir *h)
{
    size_t n = sizeof *h + h->name.len;
    switch (h->kind) {
    case RX_H_LIT: return n + h->n;
    case RX_H_CLASS: return n + h->n * sizeof(rx_range);
    case RX_H_REP: case RX_H_CAP: return n + rx_hir_memory(h->u.sub);
    case RX_H_CAT: case RX_H_ALT: for (uint32_t i = 0; i < h->n; i++) n += sizeof(rx_hir *) + rx_hir_memory(h->u.subs[i]); return n;
    default: return n;
    }
}

/* ---- walking -------------------------------------------------------------------------------- */

static uint32_t ast_nsubs(const rx_ast *a) { return a->n; }
static const rx_ast *ast_sub(const rx_ast *a, uint32_t i) { return a->subs[i]; }
static bool ast_list(const rx_ast *a) { return a->kind == RX_A_CAT || a->kind == RX_A_ALT || a->kind == RX_A_OP; }
static bool hir_list(const rx_hir *h) { return h->kind == RX_H_CAT || h->kind == RX_H_ALT; }
static uint32_t hir_nsubs(const rx_hir *h) { return hir_list(h) ? h->n : h->kind == RX_H_REP || h->kind == RX_H_CAP; }
static const rx_hir *hir_sub(const rx_hir *h, uint32_t i) { return hir_list(h) ? h->u.subs[i] : h->u.sub; }

/* One walk for both kinds of tree. i: the sub to visit next. */
#define WALK(T, nsubs_, sub_, list_)                                                                        \
    struct { const T *t; uint32_t i; } *st = NULL;                                                      \
    size_t n = 0, cap = 0;                                                                              \
    bool ok = true;                                                                                     \
    for (const T *in = root; ok && (in || n);) {                                                        \
        if (in) {                                                                                       \
            if (v->pre && !v->pre(user, in)) { ok = false; break; }                                     \
            if (n == cap) {                                                                             \
                void *p = realloc(st, (cap = cap ? 2 * cap : 32) * sizeof *st);                         \
                if (!p) { ok = false; break; }                                                          \
                st = p;                                                                                 \
            }                                                                                           \
            st[n].t = in;                                                                               \
            st[n++].i = 0;                                                                              \
            in = NULL;                                                                                  \
        }                                                                                               \
        const T *t = st[n - 1].t;                                                                       \
        uint32_t i = st[n - 1].i++;                                                                     \
        if (i < nsubs_(t)) {                                                                             \
            if (i && v->between && list_(t)) ok = v->between(user, t, i);                               \
            in = sub_(t, i);                                                                            \
        } else {                                                                                        \
            if (v->post) ok = v->post(user, t);                                                         \
            n--;                                                                                        \
        }                                                                                               \
    }                                                                                                   \
    free(st);                                                                                           \
    return ok
bool rx_ast_visit(const rx_ast *root, const rx_ast_visitor *v, void *user) { WALK(rx_ast, ast_nsubs, ast_sub, ast_list); }
bool rx_hir_visit(const rx_hir *root, const rx_hir_visitor *v, void *user) { WALK(rx_hir, hir_nsubs, hir_sub, hir_list); }
#undef WALK

/* ---- printing ------------------------------------------------------------------------------- */

/* The varargs are fine: nothing prints patterns in a hot loop. */
static bool put(rx_buf *b, const char *s) { return rx_buf_put(b, s, strlen(s)); }
static RX_PRINTF(2, 3) bool putf(rx_buf *b, const char *fmt, ...)
{
    char tmp[64];
    va_list ap;
    va_start(ap, fmt);
    size_t n = rx_vformat(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    return rx_buf_put(b, tmp, n);
}
static bool put_str(rx_buf *b, rx_str s) { return rx_buf_put(b, s.ptr, s.len); }
static bool put_cp(rx_buf *b, uint32_t c)
{
    uint8_t u[4];
    return rx_buf_put(b, u, rx_utf8_encode(c, u));
}
static bool put_char(rx_buf *b, uint32_t c) { return (!rx_is_meta(c) || put(b, "\\")) && put_cp(b, c); }
static bool put_byte(rx_buf *b, uint32_t c, bool in_class)
{
    if (c > ' ' && c < 0x7F) return put_char(b, c);
    return putf(b, in_class ? "\\x%02X" : "(?-u:\\x%02X)", c);
}

static bool print_class(const rx_hir *h, rx_buf *b)
{
    if (!h->n) return put(b, "[a&&b]");
    if (!put(b, h->unicode ? "[" : "(?-u:[")) return false;
    for (uint32_t i = 0; i < h->n; i++) {
        uint32_t lo = h->u.ranges[i].lo, hi = h->u.ranges[i].hi;
        if (!(h->unicode ? put_char(b, lo) : put_byte(b, lo, true))) return false;
        if (lo == hi) continue;
        if (lo + 1 != hi && !put(b, "-")) return false;
        if (!(h->unicode ? put_char(b, hi) : put_byte(b, hi, true))) return false;
    }
    return put(b, h->unicode ? "]" : "])");
}

static bool print_lit(const rx_hir *h, rx_buf *b)
{
    size_t chars = 0;
    uint32_t cp = 0;
    bool utf8 = true;
    for (size_t i = 0, l; i < h->n && utf8; i += l, chars++) utf8 = (l = rx_utf8_decode(h->u.bytes + i, h->n - i, &cp)) != 0;
    if (!utf8) chars = h->n;
    if (chars > 1 && !put(b, "(?:")) return false;
    for (size_t i = 0, l = 1; i < h->n; i += l) {
        if (utf8) l = rx_utf8_decode(h->u.bytes + i, h->n - i, &cp);
        if (!(utf8 ? put_char(b, cp) : put_byte(b, h->u.bytes[i], false))) return false;
    }
    return chars <= 1 || put(b, ")");
}

bool rx_hir_print(const rx_hir *h, rx_buf *b)
{
    static const char *const looks[RX_L_COUNT] = {
        "\\A", "\\z", "(?m:^)", "(?m:$)", "(?mR:^)", "(?mR:$)",
        "(?-u:\\b)", "(?-u:\\B)", "(?-u:\\b{start})", "(?-u:\\b{end})", "(?-u:\\b{start-half})", "(?-u:\\b{end-half})",
        "\\b", "\\B", "\\b{start}", "\\b{end}", "\\b{start-half}", "\\b{end-half}" };
    switch (h->kind) {
    case RX_H_LIT: return print_lit(h, b);
    case RX_H_CLASS: return print_class(h, b);
    case RX_H_LOOK: return put(b, looks[h->look]);
    case RX_H_REP: {
        bool nested = h->u.sub->kind == RX_H_REP;       /* or a{2} and then ? would read as lazy */
        if ((nested && !put(b, "(?:")) || !rx_hir_print(h->u.sub, b) || (nested && !put(b, ")"))) return false;
        bool ok;
        if (h->max == 1) ok = put(b, "?");
        else if (h->max == RX_INF && h->min < 2) ok = put(b, h->min ? "+" : "*");
        else if (h->max == RX_INF) ok = putf(b, "{%u,}", h->min);
        else if (h->min == h->max) return putf(b, "{%u}", h->min);
        else ok = putf(b, "{%u,%u}", h->min, h->max);
        return ok && (h->greedy || put(b, "?"));
    }
    case RX_H_CAP:
        if (!put(b, "(")) return false;
        if (h->name.ptr && !(put(b, "?P<") && put_str(b, h->name) && put(b, ">"))) return false;
        return rx_hir_print(h->u.sub, b) && put(b, ")");
    case RX_H_CAT: case RX_H_ALT:
        if (!put(b, "(?:")) return false;
        for (uint32_t i = 0; i < h->n; i++) {
            if (i && h->kind == RX_H_ALT && !put(b, "|")) return false;
            if (!rx_hir_print(h->u.subs[i], b)) return false;
        }
        return put(b, ")");
    default: return put(b, "(?:)");
    }
}

/* What upstream prints: each line of the pattern, with ^^^ under the part that is wrong. */
bool rx_error_print(const rx_error *err, const char *pattern, size_t len, rx_buf *b)
{
    struct { size_t line, col, line2, col2; } sp[2];
    size_t nsp = 1 + err->has_other, lines = 1, width = 0;
    if (!err->code || err->code < RX_E_CLASS_ESCAPE_INVALID || err->code > RX_E_PROPERTY_VALUE_NOT_FOUND)
        return put(b, "regex error: ") && put(b, rx_strerror(err->code));
    rx_line_column(pattern, len, err->start, &sp[0].line, &sp[0].col);
    rx_line_column(pattern, len, err->end, &sp[0].line2, &sp[0].col2);
    if (nsp == 2) {
        rx_line_column(pattern, len, err->other.start, &sp[1].line, &sp[1].col);
        rx_line_column(pattern, len, err->other.end, &sp[1].line2, &sp[1].col2);
        if (err->other.start < err->start) { __typeof__(sp[0]) t = sp[0]; sp[0] = sp[1]; sp[1] = t; }
    }
    for (size_t i = 0; i < len; i++) lines += pattern[i] == '\n';
    if (lines > 1) for (size_t n = lines; n; n /= 10) width++;
    char rule[81];
    memset(rule, '~', 79);
    memcpy(rule + 79, "\n", 2);
    if (!put(b, "regex parse error:\n") || (width && !put(b, rule))) return false;
    for (size_t at = 0, l = 1; l <= lines; l++) {
        const char *nl = memchr(pattern + at, '\n', len - at);
        size_t end = nl ? (size_t)(nl - pattern) : len, pos = 1;
        if (l == lines && at == len && lines > 1) break;                    /* nothing after the last \n */
        if (!(width ? putf(b, "%*u: ", (int)width, (uint32_t)l) : put(b, "    "))) return false;
        if (!rx_buf_put(b, pattern + at, end - at - (nl && end > at && pattern[end - 1] == '\r')) || !put(b, "\n")) return false;
        at = end + 1 <= len ? end + 1 : len;
        bool any = false;
        for (size_t k = 0; k < nsp; k++) {
            if (sp[k].line != l || sp[k].line2 != l) continue;
            if (!any) for (size_t i = 0; i < (width ? width + 2 : 4); i++) if (!put(b, " ")) return false;
            any = true;
            for (; pos < sp[k].col; pos++) if (!put(b, " ")) return false;
            size_t n = sp[k].col2 > sp[k].col ? sp[k].col2 - sp[k].col : 1;
            for (; n; n--, pos++) if (!put(b, "^")) return false;
        }
        if (any && !put(b, "\n")) return false;
    }
    if (width && !put(b, rule)) return false;
    for (size_t k = 0; k < nsp; k++)
        if (sp[k].line != sp[k].line2 && !(putf(b, "on line %u (column %u) ", (uint32_t)sp[k].line, (uint32_t)sp[k].col)
                                           && putf(b, "through line %u (column %u)\n", (uint32_t)sp[k].line2, (uint32_t)sp[k].col2 - 1))) return false;
    return put(b, "error: ") && put(b, rx_strerror(err->code));
}

static bool print_ast_literal(const rx_ast *a, rx_buf *b)
{
    switch (a->form) {
    case RX_LIT_VERBATIM: return put_cp(b, a->c);
    case RX_LIT_META: case RX_LIT_SUPERFLUOUS: return put(b, "\\") && put_cp(b, a->c);
    case RX_LIT_OCTAL: return putf(b, "\\%o", a->c);
    case RX_LIT_SPECIAL: return putf(b, "\\%c", "atnvfr"[a->c == 7 ? 0 : a->c - 8]);
    case RX_LIT_X2: return putf(b, "\\x%02X", a->c);
    case RX_LIT_U4: return putf(b, "\\u%04X", a->c);
    case RX_LIT_U8: return putf(b, "\\U%08X", a->c);
    default: return putf(b, "\\%c{%X}", a->form == RX_LIT_X ? 'x' : a->form == RX_LIT_U ? 'u' : 'U', a->c);
    }
}

bool rx_ast_print(const rx_ast *a, rx_buf *b)
{
#define SUB(i) rx_ast_print(a->subs[i], b)
    switch (a->kind) {
    case RX_A_FLAGS: return put(b, "(?") && put_str(b, a->value) && put(b, ")");
    case RX_A_LITERAL: return print_ast_literal(a, b);
    case RX_A_DOT: return put(b, ".");
    case RX_A_LOOK:
        switch (a->c) {
        case '^': return put(b, "^");
        case '$': return put(b, "$");
        case 's': return put(b, "\\b{start}");
        case 'e': return put(b, "\\b{end}");
        case 'S': return put(b, "\\b{start-half}");
        case 'E': return put(b, "\\b{end-half}");
        default: return putf(b, "\\%c", (int)a->c);
        }
    case RX_A_PERL: return putf(b, "\\%c", (int)(a->negated ? a->c - 32 : a->c));
    case RX_A_UNICODE:
        if (!put(b, a->negated ? "\\P" : "\\p")) return false;
        if (!a->form) return put_str(b, a->name);
        if (!put(b, "{") || !put_str(b, a->name)) return false;
        if (a->form != 'n' && !(put(b, a->form == '!' ? "!=" : a->form == ':' ? ":" : "=") && put_str(b, a->value))) return false;
        return put(b, "}");
    case RX_A_ASCII: return put(b, a->negated ? "[:^" : "[:") && put_str(b, a->name) && put(b, ":]");
    case RX_A_CLASS: return put(b, a->negated ? "[^" : "[") && SUB(0) && put(b, "]");
    case RX_A_RANGE: return SUB(0) && put(b, "-") && SUB(1);
    case RX_A_OP: return SUB(0) && putf(b, "%c%c", (int)a->c, (int)a->c) && SUB(1);
    case RX_A_REP:
        if (!SUB(0)) return false;
        if (a->form == ',') { if (!putf(b, "{%u,%u}", a->min, a->max)) return false; }
        else if (a->form != '{') { if (!putf(b, "%c", a->form)) return false; }
        else if (!(a->max == RX_INF ? putf(b, "{%u,}", a->min) : a->min == a->max ? putf(b, "{%u}", a->min) : putf(b, "{%u,%u}", a->min, a->max))) return false;
        return a->greedy || put(b, "?");
    case RX_A_GROUP:
        if (!a->group) { if (!(put(b, "(?") && put_str(b, a->value) && put(b, ":"))) return false; }
        else if (a->name.ptr) { if (!(put(b, a->form == 'P' ? "(?P<" : "(?<") && put_str(b, a->name) && put(b, ">"))) return false; }
        else if (!put(b, "(")) return false;
        return SUB(0) && put(b, ")");
    case RX_A_CAT: case RX_A_UNION: case RX_A_ALT:
        for (uint32_t i = 0; i < a->n; i++) if ((i && a->kind == RX_A_ALT && !put(b, "|")) || !SUB(i)) return false;
        return true;
    default: return true;
    }
#undef SUB
}

/* ---- assertions ----------------------------------------------------------------------------- */

rx_look rx_look_reversed(rx_look l)
{
    switch (l) {
    case RX_L_WORD_A: case RX_L_NWORD_A: case RX_L_WORD_U: case RX_L_NWORD_U: return l;
    default: return (rx_look)(l ^ 1);   /* all others come in pairs */
    }
}
uint32_t rx_look_char(rx_look l)
{
    static const uint32_t ch[RX_L_COUNT] = {'A', 'z', '^', '$', 'r', 'R', 'b', 'B', '<', '>', 0x25C1, 0x25B7,
                                            0x1D6C3, 0x1D6A9, 0x3008, 0x3009, 0x25C0, 0x25B6};
    return (unsigned)l < RX_L_COUNT ? ch[l] : 0;
}

/* ---- Unicode -------------------------------------------------------------------------------- */

bool rx_is_word_char(uint32_t cp) { return rx_uni_is_word(cp); }
bool rx_is_meta(uint32_t c) { return c && c < 0x80 && strchr("\\.+*?()|[]{}^$#&-~", (int)c); }
bool rx_is_escapable(uint32_t c)
{
    if (rx_is_meta(c)) return true;
    return c < 0x80 && !((c | 32) - 'a' < 26 || c - '0' < 10 || c == '<' || c == '>');
}

static rx_status ranges_out(rx_ctx *x, const rx_class *c, rx_ranges *out)
{
    rx_range *v = malloc((c->n + 1) * sizeof *v);
    if (!v) { rx_ctx_free(x); return RX_E_NOMEM; }
    if (c->n) memcpy(v, c->r, c->n * sizeof *v);
    *out = (rx_ranges){v, c->n};
    rx_ctx_free(x);
    return RX_OK;
}

rx_status rx_unicode_class(const char *name, const char *value, rx_ranges *out)
{
    rx_ctx x;
    memset(&x, 0, sizeof x);
    *out = (rx_ranges){0};
    if (rx_setjmp(x.fail)) { rx_ctx_free(&x); return x.err.code; }
    rx_class c = {0};
    if (name[0] == '\\' && name[1] && strchr("dsw", name[1]) && !name[2]) {
        if (!rx_uni_perl(&x, (uint8_t)name[1], &c)) { rx_ctx_free(&x); return RX_E_PERL_UNAVAILABLE; }
        rx_class_canon(&c);
    } else {
        int r = rx_uni_lookup(&x, name, strlen(name), value, value ? strlen(value) : 0, &c);
        if (r) { rx_ctx_free(&x); return r == 1 ? RX_E_PROPERTY_NOT_FOUND : RX_E_PROPERTY_VALUE_NOT_FOUND; }
    }
    return ranges_out(&x, &c, out);
}

rx_status rx_class_op(char op, const rx_range *ra, size_t na, const rx_range *rb, size_t nb, bool bytes, rx_ranges *out)
{
    rx_ctx x;
    memset(&x, 0, sizeof x);
    *out = (rx_ranges){0};
    if (rx_setjmp(x.fail)) { rx_ctx_free(&x); return x.err.code; }
    const uint32_t max = bytes ? 0xFF : 0x10FFFF;
    rx_class a = {0}, b = {0};
    for (size_t i = 0; i < na; i++) if (ra[i].lo <= ra[i].hi && ra[i].hi <= max) rx_class_push(&x, &a, ra[i].lo, ra[i].hi);
    for (size_t i = 0; i < nb; i++) if (rb[i].lo <= rb[i].hi && rb[i].hi <= max) rx_class_push(&x, &b, rb[i].lo, rb[i].hi);
    rx_class_canon(&a);
    rx_class_canon(&b);
    switch (op) {
    case '|': rx_class_union(&x, &a, &b); rx_class_canon(&a); break;
    case '&': rx_class_intersect(&x, &a, &b); break;
    case '-': rx_class_difference(&x, &a, &b, max); break;
    case '~': rx_class_symdiff(&x, &a, &b, max); break;
    case '!': rx_class_negate(&x, &a, max); break;
    case 'i': rx_class_fold(&x, &a, !bytes); break;
    default: break;
    }
    return ranges_out(&x, &a, out);
}

rx_utf8_ranges rx_utf8_ranges_of(uint32_t lo, uint32_t hi)
{
    rx_utf8_ranges u = {.n = 1};
    u.v[0] = (rx_range){lo, hi > 0x10FFFF ? 0x10FFFF : hi};
    return u;
}

bool rx_utf8_matches(const rx_byte_range *seq, size_t n, const void *bytes, size_t len)
{
    const uint8_t *b = bytes;
    if (len < n) return false;
    for (size_t i = 0; i < n; i++) if (b[i] < seq[i].lo || b[i] > seq[i].hi) return false;
    return true;
}

/* Splits the range into runs whose encodings are a product of byte ranges, in order. */
size_t rx_utf8_next(rx_utf8_ranges *q, rx_byte_range out[4])
{
    while (q->n) {
        uint32_t lo = q->v[q->n - 1].lo, hi = q->v[q->n - 1].hi;
        q->n--;
    again:
#define SPLIT(h, l) do { q->v[q->n++] = (rx_range){(l), hi}; hi = (h); goto again; } while (0)
        if (lo < 0xE000 && hi > 0xD7FF) SPLIT(0xD7FF, 0xE000);
        if (lo > hi) continue;
        if (lo <= 0x7F && hi > 0x7F) SPLIT(0x7F, 0x80);
        if (lo <= 0x7FF && hi > 0x7FF) SPLIT(0x7FF, 0x800);
        if (lo <= 0xFFFF && hi > 0xFFFF) SPLIT(0xFFFF, 0x10000);
        if (hi > 0x7F) {
            for (uint32_t i = 1; i < 4; i++) {
                uint32_t m = (1u << (6 * i)) - 1;
                if ((lo & ~m) == (hi & ~m)) continue;
                if (lo & m) SPLIT(lo | m, (lo | m) + 1);
                if ((hi & m) != m) SPLIT((hi & ~m) - 1, hi & ~m);
            }
        }
#undef SPLIT
        uint8_t a[4], z[4];
        size_t n = rx_utf8_encode(lo, a);
        rx_utf8_encode(hi, z);
        for (size_t i = 0; i < n; i++) out[i] = (rx_byte_range){a[i], z[i]};
        return n;
    }
    return 0;
}
