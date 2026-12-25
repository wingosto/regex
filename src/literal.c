/* Literal extraction: which byte strings every match has to start, or end, with. Follows upstream's
 * hir/literal.rs rule for rule, so that the sequences come out the same. Bytes are never modified
 * once in the arena, so literals share them freely. */
#include "rx_int.h"

typedef struct { rx_seq s; rx_ctx ctx; } box;           /* the public pointer is to s */

/* ---- sequences ------------------------------------------------------------------------------ */

static void infinite(rx_seq *s) { s->finite = false; s->n = 0; }
static void inexact(rx_seq *s) { for (size_t i = 0; i < s->n; i++) s->v[i].exact = false; }

static void add(rx_ctx *x, rx_seq *s, rx_literal l)
{
    if (s->n >= s->cap) s->v = rx_grow(x, s->v, s->n, &s->cap, sizeof *s->v);
    s->v[s->n++] = l;
}

static bool same(const rx_literal *a, const rx_literal *b) { return a->len == b->len && !memcmp(a->ptr, b->ptr, a->len); }

static rx_literal lit(rx_ctx *x, const void *b, size_t n, bool exact)
{
    uint8_t *p = rx_alloc(x, n + 1);
    if (n) memcpy(p, b, n);
    return (rx_literal){p, n, exact};
}

static void push(rx_ctx *x, rx_seq *s, rx_literal l)
{
    if (!s->finite || (s->n && same(&s->v[s->n - 1], &l) && s->v[s->n - 1].exact == l.exact)) return;
    add(x, s, l);
}

static rx_seq one_empty(rx_ctx *x) { rx_seq s = {.finite = true}; add(x, &s, lit(x, "", 0, true)); return s; }

static bool all_inexact(const rx_seq *s)
{
    for (size_t i = 0; i < s->n; i++) if (s->v[i].exact) return false;
    return true;
}
static bool all_exact(const rx_seq *s)
{
    if (!s->finite) return false;
    for (size_t i = 0; i < s->n; i++) if (!s->v[i].exact) return false;
    return true;
}
static size_t min_len(const rx_seq *s)                  /* SIZE_MAX: there are none */
{
    size_t m = SIZE_MAX;
    for (size_t i = 0; i < s->n; i++) if (s->v[i].len < m) m = s->v[i].len;
    return m;
}

void rx_seq_dedup(rx_seq *s)
{
    size_t w = 0;
    for (size_t i = 0; i < s->n; i++) {
        if (w && same(&s->v[w - 1], &s->v[i])) { if (s->v[w - 1].exact != s->v[i].exact) s->v[w - 1].exact = false; }
        else s->v[w++] = s->v[i];
    }
    s->n = w;
}

static void cross(rx_ctx *x, rx_seq *a, const rx_seq *b, bool reverse)
{
    if (!b->finite) {
        /* anything can follow. If a has an empty literal then anything can even come first */
        if (a->finite && min_len(a) == 0) infinite(a); else inexact(a);
        return;
    }
    if (!a->finite) return;
    rx_seq r = {.finite = true};
    size_t outer = reverse ? b->n : a->n, inner = reverse ? a->n : b->n;
    for (size_t i = 0; i < outer; i++) {
        if (!reverse && !a->v[i].exact) { add(x, &r, a->v[i]); continue; }
        for (size_t j = 0; j < inner; j++) {
            const rx_literal *p = &a->v[reverse ? j : i], *q = &b->v[reverse ? i : j];
            if (!p->exact) { if (i == 0) add(x, &r, *p); continue; }    /* reverse only */
            uint8_t *m = rx_alloc(x, p->len + q->len + 1);
            memcpy(m, reverse ? q->ptr : p->ptr, reverse ? q->len : p->len);
            memcpy(m + (reverse ? q->len : p->len), reverse ? p->ptr : q->ptr, reverse ? p->len : q->len);
            add(x, &r, (rx_literal){m, p->len + q->len, q->exact});
        }
    }
    *a = r;
    rx_seq_dedup(a);
}

static void join(rx_ctx *x, rx_seq *a, const rx_seq *b)
{
    if (!b->finite) { infinite(a); return; }
    if (!a->finite) return;
    size_t n = b->n;                                    /* a and b may be the same */
    for (size_t i = 0; i < n; i++) add(x, a, b->v[i]);
    rx_seq_dedup(a);
}

void rx_seq_keep(rx_seq *s, size_t n, bool last)
{
    for (size_t i = 0; i < s->n; i++) {
        rx_literal *l = &s->v[i];
        if (n >= l->len) continue;
        if (last) l->ptr += l->len - n;
        l->len = n;
        l->exact = false;
    }
}

/* Drops literals that an earlier one is the beginning of: there can be hundreds, so those kept are looked up by hash, one
 * length after the other. No two of them are the same, so at most one has any length. */
enum { MIN_FEW = 128 };            /* on the stack: under a page, or GCC needs its stack probe on Windows */
static size_t *find_kept(const rx_seq *s, size_t *table, size_t mask, uint32_t h, const uint8_t *p, size_t len)
{
    size_t *slot = &table[(h ^ h >> 15) & mask];
    while (*slot && (s->v[*slot - 1].len != len || memcmp(s->v[*slot - 1].ptr, p, len))) slot = slot == table + mask ? table : slot + 1;
    return slot;                                        /* 0: not there, and this is where it goes */
}
void rx_seq_minimize(rx_seq *s, bool keep_exact)
{
    size_t few[2 * MIN_FEW], *table = few, size = 16, w = 0;
    while (size < 2 * s->n) size *= 2;
    if (size > 2 * MIN_FEW && !(table = malloc(size * sizeof *table))) return;     /* it is only to have fewer */
    memset(table, 0, size * sizeof *table);
    uint64_t lens = 0;                                  /* which there are, the last bit for all from 63 on */
    for (size_t i = 0; i < s->n; i++) {
        const rx_literal l = s->v[i];
        uint32_t h = 2166136261u;
        size_t *slot = NULL;
        for (size_t k = 0;; k++) {
            if (k == l.len || lens >> (k < 63 ? k : 63) & 1) {
                slot = find_kept(s, table, size - 1, h, l.ptr, k);
                if (*slot || k == l.len) break;
            }
            h = (h ^ l.ptr[k]) * 16777619u;
        }
        if (*slot) { if (!keep_exact) s->v[*slot - 1].exact = false; continue; }
        s->v[w++] = l;
        *slot = w;
        lens |= (uint64_t)1 << (l.len < 63 ? l.len : 63);
    }
    s->n = w;
    if (table != few) free(table);
}

rx_str rx_seq_common(const rx_seq *s, bool suffix)
{
    if (!s->finite || !s->n) return (rx_str){NULL, 0};
    const uint8_t *base = s->v[0].ptr;
    size_t blen = s->v[0].len, n = blen;
    for (size_t i = 1; i < s->n; i++) {
        const rx_literal *l = &s->v[i];
        size_t k = 0;
        if (suffix) while (k < n && k < l->len && l->ptr[l->len - 1 - k] == base[blen - 1 - k]) k++;
        else while (k < n && k < l->len && l->ptr[k] == base[k]) k++;
        n = k;
    }
    return (rx_str){(const char *)base + (suffix ? blen - n : 0), n};
}

static int compare(const rx_literal *a, const rx_literal *b)
{
    int c = memcmp(a->ptr, b->ptr, a->len < b->len ? a->len : b->len);
    if (c) return c;
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    return a->exact - b->exact;
}
static void sift(rx_literal *v, size_t i, size_t n)
{
    const rx_literal x = v[i];
    for (size_t k; (k = 2 * i + 1) < n; i = k) {
        if (k + 1 < n && compare(&v[k + 1], &v[k]) > 0) k++;
        if (compare(&v[k], &x) <= 0) break;
        v[i] = v[k];
    }
    v[i] = x;
}
void rx_seq_sort(rx_seq *s)             /* heapsort; equal ones cannot be told apart, so it need not be stable */
{
    for (size_t i = s->n / 2; i-- > 0;) sift(s->v, i, s->n);
    for (size_t i = s->n; i-- > 1;) {
        const rx_literal t = s->v[0]; s->v[0] = s->v[i]; s->v[i] = t;
        sift(s->v, 0, i);
    }
}

/* How often each byte occurs in a mix of texts, as a rank. From upstream's rank.rs. */
static const uint8_t ranks[256] = {
    55, 52, 51, 50, 49, 48, 47, 46, 45, 103, 242, 66, 67, 229, 44, 43,
    42, 41, 40, 39, 38, 37, 36, 35, 34, 33, 56, 32, 31, 30, 29, 28,
    255, 148, 164, 149, 136, 160, 155, 173, 221, 222, 134, 122, 232, 202, 215, 224,
    208, 220, 204, 187, 183, 179, 177, 168, 178, 200, 226, 195, 154, 184, 174, 126,
    120, 191, 157, 194, 170, 189, 162, 161, 150, 193, 142, 137, 171, 176, 185, 167,
    186, 112, 175, 192, 188, 156, 140, 143, 123, 133, 128, 147, 138, 146, 114, 223,
    151, 249, 216, 238, 236, 253, 227, 218, 230, 247, 135, 180, 241, 233, 246, 244,
    231, 139, 245, 243, 251, 235, 201, 196, 240, 214, 152, 182, 205, 181, 127, 27,
    212, 211, 210, 213, 228, 197, 169, 159, 131, 172, 105, 80, 98, 96, 97, 81,
    207, 145, 116, 115, 144, 130, 153, 121, 107, 132, 109, 110, 124, 111, 82, 108,
    118, 141, 113, 129, 119, 125, 165, 117, 92, 106, 83, 72, 99, 93, 65, 79,
    166, 237, 163, 199, 190, 225, 209, 203, 198, 217, 219, 206, 234, 248, 158, 239,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
};
uint8_t rx_byte_rank(uint8_t b) { return ranks[b]; }

void rx_seq_optimize(rx_seq *s, bool suffix)
{
    static const struct { size_t keep, limit; } attempts[] = {{5, 10}, {4, 10}, {3, 64}, {2, 64}, {1, 10}};
    if (!s->finite) return;
    const size_t original = s->n;
    if (min_len(s) == 0) { infinite(s); return; }       /* the empty string is everywhere */
    if (!suffix) rx_seq_minimize(s, true);
    rx_str fix = rx_seq_common(s, suffix);
    if (fix.ptr) {
        /* a short common prefix that starts with a rare byte: look for just that byte */
        if (!suffix && original > 1 && fix.len >= 1 && fix.len <= 3 && ranks[(uint8_t)fix.ptr[0]] < 200) {
            rx_seq_keep(s, 1, false);
            rx_seq_dedup(s);
            return;
        }
        bool fast = all_exact(s) && s->n <= 16;
        if (fix.len > 4 || (fix.len > 1 && !fast)) { rx_seq_keep(s, fix.len, suffix); rx_seq_dedup(s); }
    }
    /* Shorten until there are few enough. What that does is undone if it was not worth it; nothing
     * below adds literals, so there is always room to put the originals back. */
    rx_literal *saved = all_exact(s) && s->n ? malloc(s->n * sizeof *saved) : NULL;
    const size_t nsaved = s->n;
    if (saved) memcpy(saved, s->v, nsaved * sizeof *saved);
    for (size_t i = 0; i < sizeof attempts / sizeof *attempts && s->n > attempts[i].limit; i++) {
        rx_seq_keep(s, attempts[i].keep, suffix);
        if (!suffix) rx_seq_minimize(s, true);
    }
    for (size_t i = 0; i < s->n; i++)
        if (!s->v[i].len || (s->v[i].len == 1 && ranks[s->v[i].ptr[0]] >= 250)) { infinite(s); break; }
    if (saved && (!s->finite || min_len(s) <= 2 || s->n > 64)) {
        memcpy(s->v, saved, nsaved * sizeof *saved);
        s->n = nsaved;
        s->finite = true;
    }
    free(saved);
}

/* ---- extraction ----------------------------------------------------------------------------- */

typedef struct { rx_ctx *x; rx_extract o; } E;

static void e_cross(E *e, rx_seq *a, rx_seq *b)
{
    if (a->finite && b->finite && b->n && a->n > e->o.max_total / b->n) infinite(b);
    cross(e->x, a, b, e->o.suffix);
    rx_seq_keep(a, e->o.max_len, e->o.suffix);
}

static void e_union(E *e, rx_seq *a, rx_seq *b)
{
    if (a->finite && b->finite && a->n + b->n > e->o.max_total) {
        rx_seq_keep(a, 4, e->o.suffix);
        rx_seq_keep(b, 4, e->o.suffix);
        rx_seq_dedup(a);
        rx_seq_dedup(b);
        if (a->n + b->n > e->o.max_total) infinite(b);
    }
    join(e->x, a, b);
}

static rx_seq extract(E *e, const rx_hir *h)
{
    rx_seq r, sub;
    uint8_t buf[4];
    switch (h->kind) {
    case RX_H_LIT:
        r = (rx_seq){.finite = true};
        add(e->x, &r, lit(e->x, h->u.bytes, h->n, true));
        rx_seq_keep(&r, e->o.max_len, e->o.suffix);
        return r;
    case RX_H_CLASS: {
        uint64_t count = 0;
        r = (rx_seq){.finite = true};
        for (uint32_t i = 0; i < h->n; i++) count += h->u.ranges[i].hi - h->u.ranges[i].lo + (uint64_t)1;
        if (count > e->o.max_class) { infinite(&r); return r; }
        for (uint32_t i = 0; i < h->n; i++)
            for (uint32_t c = h->u.ranges[i].lo; c <= h->u.ranges[i].hi; c++) {
                buf[0] = (uint8_t)c;
                if (c < 0xD800 || c > 0xDFFF) push(e->x, &r, lit(e->x, buf, h->unicode ? rx_utf8_encode(c, buf) : 1, true));
            }
        rx_seq_keep(&r, e->o.max_len, e->o.suffix);
        return r;
    }
    case RX_H_REP:
        sub = extract(e, h->u.sub);
        r = one_empty(e->x);
        if (h->min == 0) {
            if (h->max != 1) inexact(&sub);
            if (h->greedy) { e_union(e, &sub, &r); return sub; }
            e_union(e, &r, &sub);
            return r;
        }
        for (uint32_t i = 0; i < h->min && i < e->o.max_repeat && !all_inexact(&r); i++) {
            rx_seq copy = {.finite = sub.finite};       /* e_cross may modify it */
            for (size_t k = 0; k < sub.n; k++) add(e->x, &copy, sub.v[k]);
            e_cross(e, &r, &copy);
        }
        if (h->min != h->max || h->min > e->o.max_repeat) inexact(&r);
        return r;
    case RX_H_CAP: return extract(e, h->u.sub);
    case RX_H_CAT:
        r = one_empty(e->x);
        for (uint32_t i = 0; i < h->n && !all_inexact(&r); i++) {
            sub = extract(e, h->u.subs[e->o.suffix ? h->n - 1 - i : i]);
            e_cross(e, &r, &sub);
        }
        return r;
    case RX_H_ALT:
        r = (rx_seq){.finite = true};
        for (uint32_t i = 0; i < h->n && r.finite; i++) { sub = extract(e, h->u.subs[i]); e_union(e, &r, &sub); }
        return r;
    default: return one_empty(e->x);
    }
}

/* ---- public --------------------------------------------------------------------------------- */

static rx_ctx *ctx_of(rx_seq *s) { return &((box *)(void *)s)->ctx; }

rx_seq *rx_seq_new(void)
{
    rx_ctx x;
    memset(&x, 0, sizeof x);
    if (rx_setjmp(x.fail)) return NULL;
    box *b = rx_alloc(&x, sizeof *b);
    memset(b, 0, sizeof *b);
    b->s.finite = true;
    b->ctx.blocks = x.blocks;
    return &b->s;
}

void rx_seq_free(rx_seq *s)
{
    if (!s) return;
    rx_ctx x;
    x.blocks = ctx_of(s)->blocks;
    rx_ctx_free(&x);
}

rx_seq *rx_seq_extract(const rx_hir *hir, const rx_extract *opt)
{
    rx_seq *s = rx_seq_new();
    if (!s) return NULL;
    if (rx_setjmp(ctx_of(s)->fail)) { rx_seq_free(s); return NULL; }
    E e = {ctx_of(s), opt ? *opt : (rx_extract){0}};
    if (!e.o.max_class) e.o.max_class = 10;
    if (!e.o.max_repeat) e.o.max_repeat = 10;
    if (!e.o.max_len) e.o.max_len = 100;
    if (!e.o.max_total) e.o.max_total = 250;
    *s = extract(&e, hir);
    return s;
}

void rx_seq_make_infinite(rx_seq *s) { infinite(s); }
void rx_seq_make_inexact(rx_seq *s) { inexact(s); }
bool rx_seq_is_exact(const rx_seq *s) { return all_exact(s); }
size_t rx_seq_min_len(const rx_seq *s) { return s->finite ? min_len(s) : RX_NONE; }
size_t rx_seq_max_len(const rx_seq *s)
{
    size_t m = 0;
    if (!s->finite || !s->n) return RX_NONE;
    for (size_t i = 0; i < s->n; i++) if (s->v[i].len > m) m = s->v[i].len;
    return m;
}
size_t rx_seq_union_len(const rx_seq *a, const rx_seq *b) { return a->finite && b->finite ? a->n + b->n : RX_NONE; }
size_t rx_seq_cross_len(const rx_seq *a, const rx_seq *b) { return a->finite && b->finite ? a->n * b->n : RX_NONE; }

bool rx_seq_reverse(rx_seq *s)
{
    if (rx_setjmp(ctx_of(s)->fail)) return false;
    for (size_t i = 0; i < s->n; i++) {
        rx_literal *l = &s->v[i];
        uint8_t *p = rx_alloc(ctx_of(s), l->len + 1);
        for (size_t k = 0; k < l->len; k++) p[k] = l->ptr[l->len - 1 - k];
        l->ptr = p;
    }
    return true;
}

bool rx_seq_push(rx_seq *s, const void *bytes, size_t n, bool exact)
{
    if (rx_setjmp(ctx_of(s)->fail)) return false;
    push(ctx_of(s), s, lit(ctx_of(s), bytes, n, exact));
    return true;
}

/* The bytes of `with` belong to its arena, so these copy them first. */
static rx_seq import(rx_ctx *x, const rx_seq *from)
{
    rx_seq r = {.finite = from->finite};
    for (size_t i = 0; i < from->n; i++) add(x, &r, lit(x, from->v[i].ptr, from->v[i].len, from->v[i].exact));
    return r;
}

bool rx_seq_cross(rx_seq *s, const rx_seq *with, bool reverse)
{
    if (rx_setjmp(ctx_of(s)->fail)) return false;
    rx_seq b = import(ctx_of(s), with);
    cross(ctx_of(s), s, &b, reverse);
    return true;
}

bool rx_seq_union(rx_seq *s, const rx_seq *with)
{
    if (rx_setjmp(ctx_of(s)->fail)) return false;
    rx_seq b = import(ctx_of(s), with);
    join(ctx_of(s), s, &b);
    return true;
}
