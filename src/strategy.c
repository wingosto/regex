/* Decides, when a regex is compiled, whether there is a better way than to scan from the front.
 *
 * reverse anchored   every match ends at the end of the text: search backwards from there, once
 * reverse suffix     every match ends with a literal: find that, then its match backwards
 * reverse inner      every match has a literal inside: find that, match what is before it backwards,
 *                    then all of it forwards
 *
 * The last two take the first literal that leads to a match. That is only right if a later one cannot
 * lead to a match that starts earlier, which the checks here prove from the HIR, or else decline. They
 * are the ones of upstream's meta/{prefix,reverse_suffix,reverse_inner}.rs. */
#include "rx_int.h"

static const rx_hir *uncapture(const rx_hir *h) { while (h->kind == RX_H_CAP) h = h->u.sub; return h; }

static bool class_has(const rx_hir *c, uint32_t v)
{
    for (uint32_t i = 0; i < c->n && c->u.ranges[i].lo <= v; i++) if (v <= c->u.ranges[i].hi) return true;
    return false;
}

static bool can_consume(const rx_hir *h, uint8_t b)
{
    switch (h->kind) {
    case RX_H_LIT: return memchr(h->u.bytes, b, h->n) != NULL;
    case RX_H_CLASS: return (h->unicode && b > 0x7F) || class_has(h, b);
    case RX_H_REP: case RX_H_CAP: return can_consume(h->u.sub, b);
    case RX_H_CAT: case RX_H_ALT:
        for (uint32_t i = 0; i < h->n; i++) if (can_consume(h->u.subs[i], b)) return true;
        return false;
    default: return false;
    }
}
static bool can_contain(const rx_hir *h, rx_str lit)
{
    for (size_t i = 0; i < lit.len; i++) if (!can_consume(h, (uint8_t)lit.ptr[i])) return false;
    return true;
}
static bool fixed_length(const rx_hir *h) { return h->minlen == h->maxlen && h->maxlen != RX_INF; }

static bool class_avoids(const rx_hir *c, rx_str lit)
{
    if (!c->unicode) {
        for (size_t i = 0; i < lit.len; i++) if (class_has(c, (uint8_t)lit.ptr[i])) return false;
        return true;
    }
    for (size_t i = 0; i < lit.len;) {
        uint32_t cp;
        size_t k = rx_utf8_decode((const uint8_t *)lit.ptr + i, lit.len - i, &cp);
        if (!k || class_has(c, cp)) return false;
        i += k;
    }
    return true;
}
static bool classes_disjoint(const rx_hir *a, const rx_hir *b)
{
    if (a->unicode != b->unicode) return false;
    for (uint32_t i = 0, j = 0; i < a->n && j < b->n;) {
        const rx_range p = a->u.ranges[i], q = b->u.ranges[j];
        if (p.lo <= q.hi && q.lo <= p.hi) return false;
        if (p.hi < q.hi) i++; else j++;
    }
    return true;
}
static bool avoids_class(const rx_hir *h, const rx_hir *sep)
{
    switch (h->kind) {
    case RX_H_LIT: return class_avoids(sep, (rx_str){(const char *)h->u.bytes, h->n});
    case RX_H_CLASS: return classes_disjoint(h, sep);
    case RX_H_REP: case RX_H_CAP: return avoids_class(h->u.sub, sep);
    case RX_H_CAT: case RX_H_ALT:
        for (uint32_t i = 0; i < h->n; i++) if (!avoids_class(h->u.subs[i], sep)) return false;
        return true;
    default: return true;
    }
}

/* Whether the prefix has a class, first or last in it, of what occurs nowhere else in it or in the
 * literals: then no match can reach over another. */
static bool separated_at(const rx_hir *cat, uint32_t at, const rx_str *lits, size_t n)
{
    const rx_hir *sep = uncapture(cat->u.subs[at]);
    if (sep->kind == RX_H_REP && sep->min > 0) sep = uncapture(sep->u.sub);
    if (sep->kind != RX_H_CLASS) return false;
    for (size_t i = 0; i < n; i++) if (!class_avoids(sep, lits[i])) return false;
    for (uint32_t i = 0; i < cat->n; i++) if (i != at && !avoids_class(cat->u.subs[i], sep)) return false;
    return true;
}
static bool separated(const rx_hir *prefix, const rx_str *lits, size_t n)
{
    const rx_hir *h = uncapture(prefix);
    if (h->kind != RX_H_CAT || h->n < 2) return false;
    uint32_t first = 0, last = h->n;
    while (first < h->n && h->u.subs[first]->maxlen == 0) first++;
    if (first == h->n) return false;
    while (h->u.subs[last - 1]->maxlen == 0) last--;
    return separated_at(h, last - 1, lits, n) || (first != last - 1 && separated_at(h, first, lits, n));
}

/* h without the last *left bytes of suffix, if every match of h ends in the same way with them. Sets
 * *left to how many are still to be found before h. NULL: no telling. */
static rx_hir *strip(rx_ctx *x, rx_hir *h, const uint8_t *suffix, size_t *left)
{
    if (!*left) return h;
    switch (h->kind) {
    case RX_H_LIT: {
        size_t n = 0;
        while (n < h->n && n < *left && h->u.bytes[h->n - n - 1] == suffix[*left - n - 1]) n++;
        if (!n || (n < h->n && n < *left)) return NULL;
        *left -= n;
        return rx_mk_lit(x, h->u.bytes, h->n - n);
    }
    case RX_H_CAP: return strip(x, h->u.sub, suffix, left);
    case RX_H_CAT: {
        rx_hir **v = rx_alloc(x, h->n * sizeof *v);
        memcpy(v, h->u.subs, h->n * sizeof *v);
        for (uint32_t i = h->n; i-- > 0 && *left;) {
            size_t before = *left;
            if (!(v[i] = strip(x, v[i], suffix, left)) || *left == before) return NULL;
        }
        return rx_mk_cat(x, v, h->n);
    }
    case RX_H_REP: {
        uint32_t min = h->min, max = h->max, n = 0;
        rx_hir **v = rx_alloc(x, (*left + 1) * sizeof *v);
        const size_t cap = *left;
        while (*left) {
            size_t before = *left;
            if (!min) return NULL;
            rx_hir *s = strip(x, h->u.sub, suffix, left);
            if (!s || *left == before) return NULL;
            min--;
            if (max != RX_INF) max--;
            v[cap - n++] = s;
        }
        v[cap - n] = rx_mk_rep(x, h->u.sub, min, max, h->greedy);
        return rx_mk_cat(x, v + cap - n, n + 1);
    }
    default: return NULL;
    }
}

static bool suffix_is_safe(rx_ctx *x, rx_hir *h, rx_str suffix)
{
    size_t left = suffix.len;
    rx_hir *prefix = strip(x, h, (const uint8_t *)suffix.ptr, &left);
    return prefix && !left && (fixed_length(prefix) || separated(prefix, &suffix, 1) || !can_contain(prefix, suffix));
}
static bool inner_is_safe(const rx_hir *prefix, const rx_str *lits, size_t n)
{
    return (n == 1 && !can_contain(prefix, lits[0])) || fixed_length(prefix) || separated(prefix, lits, n);
}

static rx_hir *flatten(rx_ctx *x, rx_hir *h)
{
    switch (h->kind) {
    case RX_H_CAP: return flatten(x, h->u.sub);
    case RX_H_REP: return rx_mk_rep(x, flatten(x, h->u.sub), h->min, h->max, h->greedy);
    case RX_H_CAT: case RX_H_ALT: {
        rx_hir **v = rx_alloc(x, h->n * sizeof *v);
        for (uint32_t i = 0; i < h->n; i++) v[i] = flatten(x, h->u.subs[i]);
        return h->kind == RX_H_CAT ? rx_mk_cat(x, v, h->n) : rx_mk_alt(x, v, h->n);
    }
    default: return h;
    }
}

/* A fast prefilter for what h starts with. */
static bool fast_prefix(rx_ctx *x, const rx_hir *h, rx_prefilter *pf)
{
    rx_seq *s = rx_seq_extract(h, NULL);
    if (!s) rx_fail(x, RX_E_NOMEM, 0, 0);
    rx_seq_make_inexact(s);
    rx_seq_optimize(s, false);
    bool ok = s->finite && s->n && s->n < 1000;
    rx_str *v = NULL;
    size_t n = s->n;
    if (ok) {                                           /* copied, so that s is gone before anything can fail */
        size_t bytes = n * sizeof *v;
        for (size_t i = 0; i < n; i++) bytes += s->v[i].len;
        rx_jmp outer;
        memcpy(&outer, &x->fail, sizeof outer);
        if (rx_setjmp(x->fail)) { memcpy(&x->fail, &outer, sizeof outer); rx_seq_free(s); rx_rethrow(x); }
        v = rx_alloc(x, bytes);
        memcpy(&x->fail, &outer, sizeof outer);
        char *p = (char *)(v + n);
        for (size_t i = 0; i < n; i++) { memcpy(p, s->v[i].ptr, s->v[i].len); v[i] = (rx_str){p, s->v[i].len}; p += v[i].len; }
    }
    rx_seq_free(s);
    return ok && rx_pf_build(x, v, n, pf) && pf->fast;
}

static bool try_suffix(rx_ctx *x, rx_hir *h, rx_prefilter *pf)
{
    rx_seq *s = rx_seq_extract(h, &(rx_extract){.suffix = true});
    if (!s) rx_fail(x, RX_E_NOMEM, 0, 0);
    rx_seq_optimize(s, true);
    char lit[256];
    rx_str c = rx_seq_common(s, true);
    if (c.len > sizeof lit) { c.ptr += c.len - sizeof lit; c.len = sizeof lit; }
    if (c.ptr) memcpy(lit, c.ptr, c.len);
    c.ptr = lit;
    rx_seq_free(s);
    return c.len && rx_pf_build(x, &c, 1, pf) && pf->fast && suffix_is_safe(x, h, c);
}

static bool try_inner(rx_ctx *x, rx_hir *h, rx_prefilter *pf, rx_hir **prefix)
{
    while (h->kind == RX_H_CAP) h = h->u.sub;
    if (h->kind != RX_H_CAT || (h = flatten(x, h))->kind != RX_H_CAT) return false;
    for (uint32_t i = 1; i < h->n; i++) {
        rx_prefilter rest;
        if (!fast_prefix(x, h->u.subs[i], pf)) continue;
        if (fast_prefix(x, rx_mk_cat(x, h->u.subs + i, h->n - i), &rest)) *pf = rest;
        *prefix = rx_mk_cat(x, h->u.subs, i);
        return inner_is_safe(*prefix, pf->lits, pf->nlits);
    }
    return false;
}

rx_strategy rx_choose(rx_ctx *x, rx_hir *const *hirs, size_t n, const rx_hir_props *all, bool auto_prefilter, bool have_fast,
                      rx_prefilter *pf, rx_hir **prefix)
{
    if (!n || (all->looks_prefix & 1u << RX_L_START)) { RX_DEBUG("no reverse strategy, as matches only start at the beginning of the text"); return RX_S_CORE; }
    if (all->looks_suffix & 1u << RX_L_END) return RX_S_REVERSE_ANCHORED;
    if (!auto_prefilter || have_fast || n != 1) {
        RX_DEBUG("no reverse suffix or inner strategy, as %s", !auto_prefilter ? "looking for literals is off" : have_fast ? "there is a fast prefilter already" : "there are several patterns");
        return RX_S_CORE;
    }
    RX_DEBUG("looking for a literal that every match ends with");
    if (try_suffix(x, hirs[0], pf)) return RX_S_REVERSE_SUFFIX;
    RX_DEBUG("no reverse suffix strategy: there is none, or searching for it is not fast, or could find the wrong match first");
    if (try_inner(x, hirs[0], pf, prefix)) return RX_S_REVERSE_INNER;
    RX_DEBUG("no reverse inner strategy: the same goes for literals inside");
    return RX_S_CORE;
}
