/* The searches of prefilter.c, W bytes at a time. Included once for each W, with these defined:
 * NAME(x), W, SMALLER (the next smaller W exists), V, LOAD, SET1, EQ, OR, AND, BITS, ANY (see V16_ANY), HALVES (16 bytes in every lane),
 * SHUFFLE, HIGH (the high halves of all bytes).
 * What is left at the end is done with one more vector that overlaps the last one, not byte by byte. */

static size_t NAME(find_bytes)(const uint8_t *restrict hay, size_t at, size_t end, const uint8_t *restrict b)
{
    if (end - at < W) {
#ifdef SMALLER
        return SMALLER(find_bytes)(hay, at, end, b);
#else
        for (; at < end; at++) if (hay[at] == b[0] || hay[at] == b[1] || hay[at] == b[2]) return at;
        return RX_NONE;
#endif
    }
    const V v0 = SET1(b[0]), v1 = SET1(b[1]), v2 = SET1(b[2]);
#define HIT3(i) OR(OR(EQ(LOAD(hay + (i)), v0), EQ(LOAD(hay + (i)), v1)), EQ(LOAD(hay + (i)), v2))
#define HIT1(i) EQ(LOAD(hay + (i)), v0)
#define SCAN(HIT) \
    for (int warm = 4; warm && end - at >= W; warm--, at += W) {        /* the next is often near */ \
        const uint32_t m = BITS(HIT(at)); \
        if (m) return at + (size_t)__builtin_ctz(m); \
    } \
    for (; end - at >= 4 * W; at += 4 * W) { \
        const V x0 = HIT(at), x1 = HIT(at + W), x2 = HIT(at + 2 * W), x3 = HIT(at + 3 * W); \
        if (RX_LIKELY(!ANY(OR(OR(x0, x1), OR(x2, x3))))) continue; \
        const uint64_t lo = BITS(x0) | (uint64_t)BITS(x1) << W, hi = BITS(x2) | (uint64_t)BITS(x3) << W; \
        return at + (lo ? (size_t)__builtin_ctzll(lo) : 2 * W + (size_t)__builtin_ctzll(hi)); \
    } \
    while (at < end) { \
        if (end - at < W) at = end - W; \
        const uint32_t m = BITS(HIT(at)); \
        if (m) return at + (size_t)__builtin_ctz(m); \
        at += W; \
    } \
    return RX_NONE;
    if (b[0] == b[1] && b[0] == b[2]) { SCAN(HIT1) }
    SCAN(HIT3)
#undef HIT1
}

/* As above, but bytes that are not ASCII count too if `high` is 0x80 rather than 0. */
static size_t NAME(skip_bytes)(const uint8_t *restrict hay, size_t at, size_t end, const uint8_t *restrict b, uint8_t high)
{
    if (end - at < W) {
#ifdef SMALLER
        return SMALLER(skip_bytes)(hay, at, end, b, high);
#else
        for (; at < end; at++) if (hay[at] == b[0] || hay[at] == b[1] || hay[at] == b[2] || (hay[at] & high)) return at;
        return RX_NONE;
#endif
    }
    const V v0 = SET1(b[0]), v1 = SET1(b[1]), v2 = SET1(b[2]), vh = SET1(high);
#define HITH(i) OR(HIT3(i), AND(LOAD(hay + (i)), vh))
    SCAN(HITH)
#undef SCAN
}
static size_t NAME(rskip_bytes)(const uint8_t *restrict hay, size_t start, size_t at, const uint8_t *restrict b, uint8_t high)
{
    if (at - start < W) {
#ifdef SMALLER
        return SMALLER(rskip_bytes)(hay, start, at, b, high);
#else
        while (at-- > start) if (hay[at] == b[0] || hay[at] == b[1] || hay[at] == b[2] || (hay[at] & high)) return at;
        return RX_NONE;
#endif
    }
    const V v0 = SET1(b[0]), v1 = SET1(b[1]), v2 = SET1(b[2]), vh = SET1(high);
    while (at > start) {
        if (at - start < W) at = start + W;
        const uint32_t m = BITS(HITH(at - W));
        if (m) return at - W + (31 - (size_t)__builtin_clz(m));
        at -= W;
    }
    return RX_NONE;
#undef HITH
}

static size_t NAME(rfind_bytes)(const uint8_t *restrict hay, size_t start, size_t at, const uint8_t *restrict b)
{
    if (at - start < W) {
#ifdef SMALLER
        return SMALLER(rfind_bytes)(hay, start, at, b);
#else
        while (at-- > start) if (hay[at] == b[0] || hay[at] == b[1] || hay[at] == b[2]) return at;
        return RX_NONE;
#endif
    }
    const V v0 = SET1(b[0]), v1 = SET1(b[1]), v2 = SET1(b[2]);
    while (at > start) {
        if (at - start < W) at = start + W;
        const uint32_t m = BITS(HIT3(at - W));
        if (m) return at - W + (31 - (size_t)__builtin_clz(m));
        at -= W;
    }
    return RX_NONE;
}
#undef HIT3

#if RX_WITH_PREFILTER

/* A candidate has the two rarest bytes of the literal in place; only those are compared in full. */
static size_t NAME(find_lit)(const rx_prefilter *restrict p, const uint8_t *restrict hay, size_t at, size_t end)
{
    const size_t n = p->n;
    if (end - at < n) return RX_NONE;
    const size_t last = end - n, i = p->rare[0], j = p->rare[1];        /* last: the last place it can start */
    if (last - at < W - 1) {
#ifdef SMALLER
        return SMALLER(find_lit)(p, hay, at, end);
#else
        for (; at <= last; at++) if (hay[at + i] == p->lit[i] && same(hay + at, p->lit, n)) return at;
        return RX_NONE;
#endif
    }
    const V vi = SET1(p->lit[i]), vj = SET1(p->lit[j]);
#define PAIR(o) AND(EQ(LOAD(hay + at + (o) + i), vi), EQ(LOAD(hay + at + (o) + j), vj))
    for (int quiet = 0; at <= last;) {
        /* none for a while: four at a time */
        for (; quiet >= 4 && last - at >= 4 * W; at += 4 * W) if (ANY(OR(OR(PAIR(0), PAIR(W)), OR(PAIR(2 * W), PAIR(3 * W))))) break;
        if (last - at < W - 1) at = last - (W - 1);
        uint32_t m = BITS(PAIR(0));
        quiet = m ? 0 : quiet + 1;
        for (; m; m &= m - 1) {
            const size_t s = at + (size_t)__builtin_ctz(m);
            if (same(hay + s, p->lit, n)) return s;
        }
        at += W;
    }
#undef PAIR
    return RX_NONE;
}

#ifdef SHUFFLE
static inline __attribute__((always_inline)) size_t NAME(teddy)(const rx_prefilter *restrict p, const uint8_t *restrict hay, size_t at, size_t end,
                                                                uint32_t *restrict which, const bool fat)
{
    const V low = SET1(15), none = SET1(0);
    V lo[2][3], hi[2][3];
    for (uint32_t k = 0; k < 3; k++) {
        lo[0][k] = HALVES(p->lo[0][k]); hi[0][k] = HALVES(p->hi[0][k]);
        if (fat) { lo[1][k] = HALVES(p->lo[1][k]); hi[1][k] = HALVES(p->hi[1][k]); }
    }
    while (end - at >= 3) {
        if (end - at < W + 2) at = end - (W + 2);
        const V x0 = LOAD(hay + at), x1 = LOAD(hay + at + 1), x2 = LOAD(hay + at + 2);
        const V l0 = AND(x0, low), l1 = AND(x1, low), l2 = AND(x2, low), h0 = AND(HIGH(x0), low), h1 = AND(HIGH(x1), low), h2 = AND(HIGH(x2), low);
#define PASS(f) AND(AND(AND(SHUFFLE(lo[f][0], l0), SHUFFLE(hi[f][0], h0)), AND(SHUFFLE(lo[f][1], l1), SHUFFLE(hi[f][1], h1))), \
                    AND(SHUFFLE(lo[f][2], l2), SHUFFLE(hi[f][2], h2)))
        const V r = PASS(0), q = fat ? PASS(1) : none;
#undef PASS
        uint32_t m = BITS(EQ(fat ? OR(r, q) : r, none)) ^ (uint32_t)((UINT64_C(1) << W) - 1);
        if (RX_UNLIKELY(m)) {
            uint8_t a[W], b[W];
            STORE(a, r);
            if (fat) STORE(b, q);
            for (; m; m &= m - 1) {
                const uint32_t i = (uint32_t)__builtin_ctz(m);
                if ((*which = teddy_verify(p, hay, at + i, end, a[i] | (fat ? (uint32_t)b[i] << 8 : 0))) != NIL) return at + i;
            }
        }
        at += W;
    }
    return teddy_rest(p, hay, at, end, which);
}
static size_t NAME(find_teddy)(const rx_prefilter *restrict p, const uint8_t *restrict hay, size_t at, size_t end, uint32_t *restrict which)
{
    if (end - at < W + 2) {
#ifdef SMALLER
        return SMALLER(find_teddy)(p, hay, at, end, which);
#else
        return teddy_rest(p, hay, at, end, which);
#endif
    }
    return p->fat ? NAME(teddy)(p, hay, at, end, which, true) : NAME(teddy)(p, hay, at, end, which, false);
}
#endif
#endif

#undef NAME
#undef W
#undef SMALLER
#undef V
#undef LOAD
#undef STORE
#undef SET1
#undef EQ
#undef OR
#undef AND
#undef BITS
#undef ANY
#undef HALVES
#undef SHUFFLE
#undef HIGH
