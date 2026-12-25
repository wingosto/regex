/* Prefilters: find where one of a few literals occurs, much faster than an engine could.
 *
 * All of them give the leftmost occurrence and, of the literals that match there, the first in the
 * list. So for a pattern that is nothing but literals, what they find is the match itself.
 * The x86-64-v2 that build.ps1 asks for has SSSE3; without it Aho-Corasick stands in for Teddy. AVX2 is used if the
 * processor turns out to have it. */
#include "rx_config.h"
#if !RX_WITH_STD
#define _MM_MALLOC_H_INCLUDED           /* GCC's header would include stdlib.h for something we do not use */
#endif
#include <immintrin.h>
#include "rx_int.h"

#define NIL UINT32_MAX

/* ---- searching with vectors ----------------------------------------------------------------- */

#if RX_WITH_PREFILTER

static inline uint64_t load8(const uint8_t *p) { uint64_t x; memcpy(&x, p, 8); return x; }
static inline uint32_t load4(const uint8_t *p) { uint32_t x; memcpy(&x, p, 4); return x; }
/* memcmp() == 0 without a call, for what is mostly a few bytes. */
static inline bool same(const uint8_t *a, const uint8_t *b, size_t n)
{
    if (n > 16) return !memcmp(a, b, n);
    if (n >= 8) return !((load8(a) ^ load8(b)) | (load8(a + n - 8) ^ load8(b + n - 8)));
    if (n >= 4) return !((load4(a) ^ load4(b)) | (load4(a + n - 4) ^ load4(b + n - 4)));
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return false;
    return true;
}

/* Teddy: the literals are dealt into 8 buckets, or 16 ("fat"). For each of their first few bytes, two tables tell
 * by its low and its high half which buckets it may belong to, and pshufb looks up a vector of bytes at once. What
 * passes for every byte is compared in full. Tables past nmask let everything pass. */
enum { TEDDY_LITS = 64, TEDDY_LEN = 256, TEDDY_THIN = 16 };

#ifdef __SSSE3__
static uint32_t teddy_verify(const rx_prefilter *p, const uint8_t *hay, size_t at, size_t end, uint32_t buckets)
{
    uint32_t best = NIL;
    for (; buckets; buckets &= buckets - 1) {
        uint32_t b = (uint32_t)__builtin_ctz(buckets);
        for (uint32_t i = p->bucket[b]; i < p->bucket[b + 1]; i++) {
            uint32_t id = p->ids[i];
            if (id < best && p->lits[id].len <= end - at && same(hay + at, (const uint8_t *)p->lits[id].ptr, p->lits[id].len)) best = id;
        }
    }
    return best;
}
static size_t teddy_rest(const rx_prefilter *p, const uint8_t *restrict hay, size_t at, size_t end, uint32_t *which)
{
    for (; at < end; at++) {
        uint32_t b = 0xFFFF;
        for (uint32_t k = 0; k < p->nmask; k++) {
            const uint8_t c = at + k < end ? hay[at + k] : 0, l = c & 15, h = c >> 4;
            b &= at + k < end ? (uint32_t)(p->lo[0][k][l] & p->hi[0][k][h]) | (uint32_t)(p->lo[1][k][l] & p->hi[1][k][h]) << 8 : 0u;
        }
        if (b && (*which = teddy_verify(p, hay, at, end, b)) != NIL) return at;
    }
    return RX_NONE;
}
#endif
#endif

#if RX_WITH_PREFILTER || RX_WITH_FULL_DFA || RX_WITH_LAZY_DFA   /* DFAs use it too, in states that few bytes lead out of */

#define NAME(x)     x##_16
#define W           16
#define V           __m128i
#define LOAD(p)     _mm_loadu_si128((const __m128i *)(const void *)(p))
#define STORE(p, x) _mm_storeu_si128((__m128i *)(void *)(p), (x))
#define SET1(b)     _mm_set1_epi8((char)(b))
#define EQ(a, b)    _mm_cmpeq_epi8((a), (b))
#define OR(a, b)    _mm_or_si128((a), (b))
#define AND(a, b)   _mm_and_si128((a), (b))
#define BITS(x)     (uint32_t)_mm_movemask_epi8(x)
#ifdef __SSSE3__                        /* without it no Teddy, not even with AVX2: that needs the smaller one too */
#define WITH_TEDDY
#define HALVES(p)   LOAD(p)
#define SHUFFLE(t, i) _mm_shuffle_epi8((t), (i))
#define HIGH(x)     _mm_srli_epi16((x), 4)
#endif
#include "simd.h"

#if RX_WITH_AVX2
#pragma GCC push_options
#pragma GCC target("avx2,bmi,lzcnt")
#define NAME(x)     x##_32
#define SMALLER(x)  x##_16
#define W           32
#define V           __m256i
#define LOAD(p)     _mm256_loadu_si256((const __m256i *)(const void *)(p))
#define STORE(p, x) _mm256_storeu_si256((__m256i *)(void *)(p), (x))
#define SET1(b)     _mm256_set1_epi8((char)(b))
#define EQ(a, b)    _mm256_cmpeq_epi8((a), (b))
#define OR(a, b)    _mm256_or_si256((a), (b))
#define AND(a, b)   _mm256_and_si256((a), (b))
#define BITS(x)     (uint32_t)_mm256_movemask_epi8(x)
#ifdef WITH_TEDDY                       /* not __SSSE3__: the target above defines that */
#define HALVES(p)   _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)(p)))
#define SHUFFLE(t, i) _mm256_shuffle_epi8((t), (i))
#define HIGH(x)     _mm256_srli_epi16((x), 4)
#endif
#include "simd.h"
#pragma GCC pop_options

#define BEST(f, ...) (rx_avx2() ? f##_32(__VA_ARGS__) : f##_16(__VA_ARGS__))
#else
#define BEST(f, ...) f##_16(__VA_ARGS__)
#endif

size_t rx_find_bytes(const uint8_t *hay, size_t at, size_t end, const uint8_t *three) { return BEST(find_bytes, hay, at, end, three); }
/* noipa: find_bytes_32 ends with vzeroupper. When GCC (16.1, -fipa-ra) sees that it leaves ymm6 and up alone otherwise, it keeps vectors
 * there across the call, and they lose their upper halves. The callers are in AVX2 code. */
__attribute__((noinline, noipa)) size_t rx_find_far(const uint8_t *hay, size_t at, size_t end, uint8_t b)
{
    return at < end ? BEST(find_bytes, hay, at, end, (const uint8_t[3]){b, b, b}) : RX_NONE;
}
size_t rx_rfind_bytes(const uint8_t *hay, size_t start, size_t at, const uint8_t *three) { return BEST(rfind_bytes, hay, start, at, three); }
size_t rx_skip_bytes(const uint8_t *hay, size_t at, size_t end, const uint8_t *three, bool high)
{
    const size_t to = BEST(skip_bytes, hay, at, end, three, high ? 0x80 : 0);
    return to == RX_NONE ? end : to;
}
size_t rx_rskip_bytes(const uint8_t *hay, size_t start, size_t at, const uint8_t *three, bool high)
{
    const size_t to = BEST(rskip_bytes, hay, start, at, three, high ? 0x80 : 0);
    return to == RX_NONE ? start : to + 1;
}

#endif
#if RX_WITH_PREFILTER
/* ---- one literal ---------------------------------------------------------------------------- */

/* Which two bytes to look for: the rarest, and the next rarest that is another one, if there is. In order. */
static void choose_rare(rx_prefilter *p)
{
    uint8_t a = 0, b = 0;
    for (uint8_t i = 1; i < p->n; i++) if (rx_byte_rank(p->lit[i]) < rx_byte_rank(p->lit[a])) a = i;
    b = a ? 0 : (uint8_t)(p->n - 1);
    for (uint8_t i = 0; i < p->n; i++) if (p->lit[i] != p->lit[a] && (p->lit[b] == p->lit[a] || rx_byte_rank(p->lit[i]) < rx_byte_rank(p->lit[b]))) b = i;
    p->rare[0] = a < b ? a : b;
    p->rare[1] = a < b ? b : a;
}

/* One longer than PF_MAX: finds its beginning and compares the rest. If that fails too often, goes on with
 * Knuth-Morris-Pratt, which is slower but never looks at a byte of the text twice. */
static RX_COLD size_t find_long(const rx_prefilter *p, const uint8_t *hay, size_t at, size_t end)
{
    const uint8_t *lit = (const uint8_t *)p->lits[0].ptr;
    const size_t n = p->lits[0].len, begin = at;
    for (size_t wasted = 0; wasted <= 4096 + 8 * (at - begin); wasted += n, at++) {
        at = BEST(find_lit, p, hay, at, end);
        if (at == RX_NONE || end - at < n) return RX_NONE;
        if (!memcmp(hay + at + PF_MAX, lit + PF_MAX, n - PF_MAX)) return at;
    }
    for (size_t k = 0; at < end; at++) {                /* k: bytes that match, up to here */
        while (k && hay[at] != lit[k]) k = p->kmp[k];
        if (hay[at] == lit[k] && ++k == n) return at + 1 - n;
    }
    return RX_NONE;
}

static void build_long(rx_ctx *x, rx_prefilter *p)
{
    const uint8_t *lit = (const uint8_t *)p->lits[0].ptr;
    const size_t n = p->lits[0].len;
    uint32_t *back = rx_alloc(x, (n + 1) * sizeof *back);       /* back[k]: next longest prefix that ends lit[..k] */
    back[0] = back[1] = 0;
    for (size_t i = 1, k = 0; i < n; i++) {
        while (k && lit[i] != lit[k]) k = back[k];
        if (lit[i] == lit[k]) k++;
        back[i + 1] = (uint32_t)k;
    }
    p->kmp = back;
}

/* ---- several ------------------------------------------------------------------------------- */

static bool build_teddy(rx_ctx *x, rx_prefilter *p)
{
#ifndef __SSSE3__
    return false;
#endif
    if (p->nlits > TEDDY_LITS || p->max_len > TEDDY_LEN) return false;
    uint8_t of[TEDDY_LITS];
    p->fat = p->nlits > TEDDY_THIN;
    p->nmask = p->min_len < 3 ? (uint8_t)p->min_len : 3;
    const uint32_t buckets = p->fat ? 16 : 8;
    memset(p->lo, 0, sizeof p->lo);
    memset(p->hi, 0, sizeof p->hi);
    for (uint32_t f = 0; f < 2; f++) for (uint32_t k = p->nmask; k < 3; k++) { memset(p->lo[f][k], 0xFF, 16); memset(p->hi[f][k], 0xFF, 16); }
    uint32_t used = 0;
    for (uint32_t i = 0; i < p->nlits; i++) {
        const uint8_t *l = (const uint8_t *)p->lits[i].ptr;
        uint32_t j = 0;                                 /* those that begin alike cost nothing extra together */
        while (j < i && memcmp(p->lits[j].ptr, l, p->nmask)) j++;
        of[i] = (uint8_t)(j < i ? of[j] : used++ % buckets);
        for (uint32_t k = 0; k < p->nmask; k++) {
            p->lo[of[i] / 8][k][l[k] & 15] |= (uint8_t)(1u << of[i] % 8);
            p->hi[of[i] / 8][k][l[k] >> 4] |= (uint8_t)(1u << of[i] % 8);
        }
    }
    uint32_t *ids = rx_alloc(x, p->nlits * sizeof *ids), n = 0;
    for (uint32_t b = 0; b <= 16; b++) {
        p->bucket[b] = n;
        for (uint32_t i = 0; i < p->nlits; i++) if (of[i] == b) ids[n++] = i;
    }
    p->ids = ids;
    return true;
}

/* ---- Aho-Corasick --------------------------------------------------------------------------- */

/* As a DFA. State ids are offsets of rows: the literal that ends here + 1, the depth, then a target per
 * class. Leaving a match behind leads to the dead state 0, as anything found later starts later. */
enum { AC_MATCH, AC_DEPTH, AC_ROW, AC_LIMIT = 16 << 20 };

static bool build_ac(rx_ctx *x, rx_prefilter *p)
{
    bool used[256] = {false};
    size_t total = 2;
    for (uint32_t i = 0; i < p->nlits; i++) {
        total += p->lits[i].len;
        for (size_t k = 0; k < p->lits[i].len; k++) used[(uint8_t)p->lits[i].ptr[k]] = true;
    }
    uint32_t ncls = 1;                                  /* class 0: bytes of no literal */
    for (uint32_t b = 0; b < 256; b++) p->cls[b] = (uint8_t)(used[b] && ncls < 256 ? ncls++ : 0);
    for (uint32_t b = 0; b < 256; b++) if (used[b] && !p->cls[b]) return false;     /* all 256 used */
    const size_t row = AC_ROW + ncls;
    if (total > AC_LIMIT / sizeof(uint32_t) / row) return false;

    uint32_t *t = rx_alloc(x, total * row * sizeof *t), n = 2;
    const uint32_t root = (uint32_t)row;
    memset(t, 0, 2 * row * sizeof *t);
    for (uint32_t i = 0; i < p->nlits; i++) {
        uint32_t s = root;
        size_t k = 0;
        for (; k < p->lits[i].len && !t[s + AC_MATCH]; k++) {
            uint32_t *to = &t[s + AC_ROW + p->cls[(uint8_t)p->lits[i].ptr[k]]];
            if (!*to) {
                *to = n++ * root;
                memset(t + *to, 0, row * sizeof *t);
                t[*to + AC_DEPTH] = t[s + AC_DEPTH] + 1;
            }
            s = *to;
        }
        /* a literal that begins with one of higher priority can never be found */
        if (!t[s + AC_MATCH]) t[s + AC_MATCH] = i + 1;
    }
    uint32_t *fail = rx_alloc(x, n * sizeof *fail), *queue = rx_alloc(x, n * sizeof *queue), head = 0, tail = 0;
    queue[tail++] = root;
    while (head < tail) {                               /* by depth, so what a state fails to is finished */
        const uint32_t s = queue[head++], f = s == root ? root : fail[s / root];
        for (uint32_t c = 0; c < ncls; c++) {
            uint32_t *to = &t[s + AC_ROW + c], other = s == root ? root : f ? t[f + AC_ROW + c] : 0;
            if (!*to) { *to = other; continue; }
            fail[*to / root] = t[*to + AC_MATCH] ? 0 : other;
            queue[tail++] = *to;
        }
        if (s != root && f && !t[s + AC_MATCH]) t[s + AC_MATCH] = t[f + AC_MATCH];
    }
    p->ac = t;
    p->ac_root = root;
    return true;
}

static size_t find_ac(const rx_prefilter *p, const uint8_t *restrict hay, size_t at, size_t end, bool anchored, uint32_t *which)
{
    const uint32_t *const restrict t = p->ac;
    const uint8_t *const restrict cls = p->cls;
    const size_t begin = at;
    uint32_t s = p->ac_root, best = 0;
    size_t stop = 0;
    while (at < end) {
        s = t[s + AC_ROW + cls[hay[at++]]];
        if (!s || (anchored && t[s + AC_DEPTH] != at - begin)) break;
        if (t[s + AC_MATCH] && (!anchored || p->lits[t[s + AC_MATCH] - 1].len == at - begin)) { best = t[s + AC_MATCH]; stop = at; }
    }
    if (!best) return RX_NONE;
    *which = best - 1;
    return stop - p->lits[best - 1].len;
}

/* ---- all together --------------------------------------------------------------------------- */

static bool pf_build(rx_ctx *x, const rx_str *lits, size_t n, rx_prefilter *p);
bool rx_pf_build(rx_ctx *x, const rx_str *lits, size_t n, rx_prefilter *p)
{
    const bool ok = pf_build(x, lits, n, p);
    if (ok) RX_DEBUG("prefilter for %zu literals built: %s, %s", n, rx_prefilter_describe(p).name, p->fast ? "fast" : "not fast");
    else RX_DEBUG("no prefilter for %zu literals: one is empty, or there are none", n);
    return ok;
}
static bool pf_build(rx_ctx *x, const rx_str *lits, size_t n, rx_prefilter *p)
{
    memset(p, 0, sizeof *p);
    if (!n || n >= NIL) return false;
    p->min_len = SIZE_MAX;
    for (size_t i = 0; i < n; i++) {
        if (!lits[i].len || lits[i].len >= NIL) return false;
        if (lits[i].len < p->min_len) p->min_len = lits[i].len;
        if (lits[i].len > p->max_len) p->max_len = lits[i].len;
    }
    rx_str *own = rx_alloc(x, n * sizeof *own);
    for (size_t i = 0; i < n; i++) {
        char *s = rx_alloc(x, lits[i].len);
        memcpy(s, lits[i].ptr, lits[i].len);
        own[i] = (rx_str){s, lits[i].len};
    }
    p->lits = own;
    p->nlits = (uint32_t)n;
    if (p->max_len == 1) {
        bool *set = rx_alloc(x, 256);
        memset(set, 0, 256);
        for (size_t i = 0; i < n; i++) {
            uint8_t b = (uint8_t)own[i].ptr[0];
            if (!set[b] && p->n < 4) { if (p->n < 3) p->lit[p->n] = b; p->n++; }
            set[b] = true;
        }
        p->set = set;
        p->fast = p->n <= 3;
        p->kind = p->fast ? PF_BYTES : PF_SET;
        for (uint32_t i = p->n; i < 3; i++) p->lit[i] = p->lit[0];
        return true;
    }
    if (n == 1) {
        p->kind = p->max_len > PF_MAX ? PF_LONG : PF_LIT;
        p->n = (uint8_t)(p->max_len > PF_MAX ? PF_MAX : p->max_len);
        memcpy(p->lit, own[0].ptr, p->n);
        choose_rare(p);
        if (p->kind == PF_LONG) build_long(x, p);
        p->fast = true;
        return true;
    }
    if (build_teddy(x, p)) { p->kind = PF_TEDDY; p->fast = p->min_len >= 3; return true; }
    if (build_ac(x, p)) { p->kind = PF_AC; return true; }
    return false;
}

/* Where the next one starts. which: its index, or NIL when there is no telling at no cost. */
static inline size_t find(const rx_prefilter *p, const uint8_t *hay, size_t at, size_t end, uint32_t *which)
{
    if (at >= end) return RX_NONE;
    switch (p->kind) {
    case PF_BYTES: return BEST(find_bytes, hay, at, end, p->lit);
    case PF_LIT: return BEST(find_lit, p, hay, at, end);
    case PF_LONG: return find_long(p, hay, at, end);
    case PF_SET: while (at < end && !p->set[hay[at]]) at++; return at < end ? at : RX_NONE;
#ifdef __SSSE3__
    case PF_TEDDY: return BEST(find_teddy, p, hay, at, end, which);
#endif
    default: return find_ac(p, hay, at, end, false, which);
    }
}

size_t rx_pf_start(const rx_prefilter *p, const uint8_t *hay, size_t at, size_t end)
{
    uint32_t which;
    return find(p, hay, at, end, &which);
}

bool rx_prefilter_find(const rx_prefilter *p, const void *hay, size_t start, size_t end, rx_span *where)
{
    uint32_t which = 0;
    size_t at = find(p, hay, start, end, &which);
    if (at == RX_NONE) return false;
    *where = (rx_span){at, at + (p->kind == PF_BYTES || p->kind == PF_SET ? 1 : p->lits[which].len)};
    return true;
}

bool rx_prefilter_prefix(const rx_prefilter *p, const void *hay, size_t start, size_t end, rx_span *where)
{
    const uint8_t *h = hay;
    uint32_t which = 0;
    if (start >= end) return false;
    if (p->kind == PF_AC) { if (find_ac(p, h, start, end, true, &which) == RX_NONE) return false; }
    else {
        while (which < p->nlits && (p->lits[which].len > end - start || memcmp(h + start, p->lits[which].ptr, p->lits[which].len))) which++;
        if (which == p->nlits) return false;
    }
    *where = (rx_span){start, start + p->lits[which].len};
    return true;
}

/* ---- from patterns -------------------------------------------------------------------------- */

/* The literals each match starts with, made fit for searching. NULL: out of memory. */
rx_seq *rx_pf_prefixes(const rx_hir *const *hirs, size_t n, bool all)
{
    rx_seq *s = rx_seq_new();
    for (size_t i = 0; s && i < n; i++) {
        rx_seq *q = rx_seq_extract(hirs[i], NULL);
        if (!q || !rx_seq_union(s, q)) { rx_seq_free(s); s = NULL; }
        rx_seq_free(q);
    }
    if (s && all) { rx_seq_sort(s); rx_seq_dedup(s); }
    else if (s) rx_seq_optimize(s, false);
    return s;
}

bool rx_pf_of_seq(rx_ctx *x, const rx_seq *s, rx_prefilter *p)
{
    if (!s->finite || !s->n) { memset(p, 0, sizeof *p); return false; }
    rx_str *v = rx_alloc(x, s->n * sizeof *v);
    for (size_t i = 0; i < s->n; i++) v[i] = (rx_str){(const char *)s->v[i].ptr, s->v[i].len};
    return rx_pf_build(x, v, s->n, p);
}

static rx_prefilter *finish(rx_ctx *x, rx_prefilter *p, bool ok)
{
    if (!ok) { rx_ctx_free(x); return NULL; }
    p->owner = x->blocks;
    return p;
}

rx_prefilter *rx_prefilter_new(const rx_str *lits, size_t n)
{
    rx_ctx x;
    memset(&x, 0, sizeof x);
    if (rx_setjmp(x.fail)) { rx_ctx_free(&x); return NULL; }
    rx_prefilter *p = rx_alloc(&x, sizeof *p);
    return finish(&x, p, rx_pf_build(&x, lits, n, p));
}

rx_prefilter *rx_prefilter_from_hir(const rx_hir *const *hirs, size_t n, bool all)
{
    rx_ctx x;
    memset(&x, 0, sizeof x);
    rx_seq *volatile s = rx_pf_prefixes(hirs, n, all);
    if (!s) return NULL;
    if (rx_setjmp(x.fail)) { rx_seq_free(s); rx_ctx_free(&x); return NULL; }
    rx_prefilter *p = rx_alloc(&x, sizeof *p);
    bool ok = rx_pf_of_seq(&x, s, p);
    rx_seq_free(s);
    return finish(&x, p, ok);
}

void rx_prefilter_free(rx_prefilter *p)
{
    if (!p) return;
    rx_ctx x;
    x.blocks = p->owner;
    rx_ctx_free(&x);
}

rx_prefilter_info rx_prefilter_describe(const rx_prefilter *p)
{
    static const char *const names[] = {"none", "memmem", "memchr", "memmem", "byteset", "teddy", "aho-corasick"};
    rx_prefilter_info r = {.name = names[p->kind], .literals = p->nlits, .min_len = p->min_len, .max_len = p->max_len, .fast = p->fast};
    r.memory = rx_blocks_size(p->owner);
    return r;
}
#endif
