/* The searches of batch.c, 64 bytes of text at a time as masks with a bit for each. Included once for each W, with these defined:
 * NAME(x), W, V, LOAD, STORE, SET1, EQ, OR, AND, XOR, SUBS, BITS, HALVES (16 bytes in every lane), SHUFFLE, HIGH (the high halves of all
 * bytes), BEFORE(prev, x, k) (the vector that begins k bytes before x). */

typedef struct { V v[64 / W]; } NAME(block);

static ALWAYS NAME(block) NAME(load)(const uint8_t *p)
{
    NAME(block) x;
    for (size_t i = 0; i < 64 / W; i++) x.v[i] = LOAD(p + i * W);
    return x;
}
static ALWAYS uint64_t NAME(bits)(NAME(block) x)
{
#if W == 16 && defined V16_BITS4
    return V16_BITS4(x.v[0], x.v[1], x.v[2], x.v[3]);
#else
    uint64_t r = 0;
    for (size_t i = 0; i < 64 / W; i++) r |= (uint64_t)BITS(x.v[i]) << (i * W);
    return r;
#endif
}
static ALWAYS uint64_t NAME(is)(NAME(block) x, uint8_t b)
{
    for (size_t i = 0; i < 64 / W; i++) x.v[i] = EQ(x.v[i], SET1(b));
    return NAME(bits)(x);
}
/* A set as rx_run_exits() has it; what is not ASCII is in none. */
static ALWAYS uint64_t NAME(in)(NAME(block) x, const uint8_t *set)
{
    static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
    const V t = HALVES(set), b = HALVES(bit);
    for (size_t i = 0; i < 64 / W; i++) x.v[i] = EQ(AND(SHUFFLE(t, x.v[i]), SHUFFLE(b, AND(HIGH(x.v[i]), SET1(15)))), SET1(0));
    return ~NAME(bits)(x);
}

/* The bytes that characters outside ASCII begin with, those in `lead`: bit h - 12 of [l] is for byte 16 * h + l. */
static ALWAYS uint64_t NAME(leads)(NAME(block) x, const uint8_t *lead)
{
    static const uint8_t bit[16] = {[12] = 1, 2, 4, 8};
    const V low = SET1(15), t = HALVES(lead), b = HALVES(bit);
    for (size_t i = 0; i < 64 / W; i++) x.v[i] = EQ(AND(SHUFFLE(t, AND(x.v[i], low)), SHUFFLE(b, AND(HIGH(x.v[i]), low))), SET1(0));
    return ~NAME(bits)(x);
}

/* Whether the text goes on to be valid UTF-8, from `prev`, the vector before: the method of Keiser and Lemire, "Validating UTF-8 in less than
 * one instruction per byte". Each bit stands for a mistake that two bytes in a row can be; three tables have to agree on it. A character
 * that is cut off is only noticed at the byte after it. */
static ALWAYS bool NAME(valid_utf8)(NAME(block) x, V prev)
{
    enum { SHORT = 1, LONG = 2, OVER3 = 4, LARGE = 8, SURR = 16, OVER2 = 32, LARGE2 = 64, OVER4 = 64, CONTS = 128, ANY = SHORT | LONG | CONTS };
    static const uint8_t high1[16] = {LONG, LONG, LONG, LONG, LONG, LONG, LONG, LONG, CONTS, CONTS, CONTS, CONTS, SHORT | OVER2, SHORT, SHORT | OVER3 | SURR, SHORT | LARGE | LARGE2 | OVER4};
    static const uint8_t low1[16] = {ANY | OVER3 | OVER2 | OVER4, ANY | OVER2, ANY, ANY, ANY | LARGE, ANY | LARGE | LARGE2, ANY | LARGE | LARGE2, ANY | LARGE | LARGE2,
        ANY | LARGE | LARGE2, ANY | LARGE | LARGE2, ANY | LARGE | LARGE2, ANY | LARGE | LARGE2, ANY | LARGE | LARGE2, ANY | LARGE | LARGE2 | SURR, ANY | LARGE | LARGE2, ANY | LARGE | LARGE2};
    static const uint8_t high2[16] = {SHORT, SHORT, SHORT, SHORT, SHORT, SHORT, SHORT, SHORT, LONG | OVER2 | CONTS | OVER3 | LARGE2 | OVER4, LONG | OVER2 | CONTS | OVER3 | LARGE,
        LONG | OVER2 | CONTS | SURR | LARGE, LONG | OVER2 | CONTS | SURR | LARGE, SHORT, SHORT, SHORT, SHORT};
    V bad = SET1(0);
    for (size_t i = 0; i < 64 / W; i++) {
        const V b = x.v[i], p1 = BEFORE(prev, b, 1), low = SET1(15);
        const V two = AND(AND(SHUFFLE(HALVES(high1), AND(HIGH(p1), low)), SHUFFLE(HALVES(low1), AND(p1, low))), SHUFFLE(HALVES(high2), AND(HIGH(b), low)));
        const V more = AND(OR(SUBS(BEFORE(prev, b, 2), SET1(0xE0 - 0x80)), SUBS(BEFORE(prev, b, 3), SET1(0xF0 - 0x80))), SET1(0x80));
        bad = OR(bad, XOR(more, two));
        prev = b;
    }
    return BITS(EQ(bad, SET1(0))) == (W == 32 ? 0xFFFFFFFFu : 0xFFFFu);
}

/* The next block: x, and in `here` a bit for each byte that is part of the text. */
#define BLOCK \
    uint8_t rest[64]; \
    const uint8_t *p = hay + at; \
    uint64_t here = ~(uint64_t)0; \
    if (RX_UNLIKELY(end - at < 64)) { memset(rest, 0, sizeof rest); memcpy(rest, p, end - at); p = rest; here = ((uint64_t)1 << (end - at)) - 1; } \
    const NAME(block) x = NAME(load)(p)

/* `in`, with the members that are not ASCII. */
#define WITH_HIGH(in) \
    if (q->high == HIGH_BYTES) in |= NAME(bits)(x) & here; \
    else { \
        const uint64_t lead = NAME(leads)(x, q->lead) & here; \
        if (lead | over) in |= high_members(q, hay, at, end, lead, &over); \
    }

/* Runs start where a member follows a byte that is none, and end the other way round. What the modes are: see there. *wider: whether there were
 * members that are not ASCII; only for those that count. */
static ALWAYS size_t NAME(runs)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, rx_match *restrict m, size_t cap, size_t want, bool *restrict wider, const uint32_t mode, bool wide)
{
    const bool counts = mode == MODE_LONG || mode == MODE_AFTER;
    const size_t slack = mode == MODE_ANY ? DENSE : SLACK, off = mode == MODE_LONG ? q->min - 1 : mode == MODE_AFTER ? q->min : 0;
    const uint32_t shrink = counts ? q->min - 1 : 0;
    size_t ns = 0, ne = 0;
    uint64_t carry = 0, over = 0, reach = 0, old[6] = {0};      /* reach: the last byte was a first one, or in what follows it */
    uint32_t idle = 0, wait = IDLE;
    for (; at < end && ne < want && ns + slack <= cap; at += 64) {
        BLOCK;
        uint64_t in = (mode == MODE_LONG && q->sure < 0x80 ? NAME(is)(x, q->sure) : NAME(in)(x, q->set[0])) & here, all = 0, f = 0;
        const uint64_t ascii = in;
        if (wide) { WITH_HIGH(in) }
        if (counts && wide) *wider |= in != ascii;
        if (mode == MODE_FIRST) {
            f = (NAME(in)(x, q->set[1]) | carry) & in;
            in &= ((f + in) ^ in) | f;          /* the sum carries from each f to the end of its run */
        }
        if (mode == MODE_ANY || mode == MODE_AFTER) {
            f = NAME(in)(x, q->set[1]) & here;
            const uint64_t next = (f << 1 | reach) & in;
            in &= ((next + in) ^ in) | next;    /* what follows a first one */
            all = in | f;
            reach = all >> 63;
        }
        if (!(in | all | carry)) {
            if (counts) memset(old, 0, sizeof old);
            if (q->sure < 0x80 && ++idle >= wait) {
                const size_t to = next_byte(hay, at + 64, end, q->sure);
                if (to == RX_NONE) return ne;
                wait = to - at > 64 ? 1 : IDLE;         /* the next one can be as far away */
                idle = 0;
                over = 0;
                at = to - 64;
            }
            continue;
        }
        idle = 0;
        if (mode == MODE_ANY) {
            const uint64_t before = all << 1 | carry;
            carry = all >> 63;
            ns += put(m + ns, f & ~in, at, false);
            ne += put(m + ne, before & ~in, at, true);
            continue;
        }
        if (counts) {                           /* leaves those that have so many before them: twice as many with each step */
            uint32_t i = 0;
            for (uint32_t have = 1, left = shrink; left; i++) {
                const uint32_t k = have < left ? have : left;
                const uint64_t was = in;
                in &= in << k | old[i] >> (64 - k);
                old[i] = was;
                have += k;
                left -= k;
            }
        }
        if (mode == MODE_LONG && !(in | carry)) continue;       /* only short ones, as with two spaces or more */
        const uint64_t before = in << 1 | carry;
        carry = in >> 63;
        ns += put(m + ns, in & ~before, at - off, false);
        ne += put(m + ne, ~in & before, at, true);
    }
    if (at >= end && carry) { m[ne].end = end; m[ne++].pattern = 0; }       /* the text ended with its block: otherwise there is a 0 after it */
    return ne;
}

/* Two runs around one byte that is not in them: from those bytes outwards, as they can be far fewer than runs. mid: where the byte is. */
static ALWAYS size_t NAME(pair)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, size_t want, size_t *restrict mid, bool wide, bool bound)
{
    size_t n = 0, last = at, run = at, open = RX_NONE, between = 0;     /* run: where the one that reaches the end of a block began. open: a match whose second run may go on */
    uint64_t carry = 0, over = 0;
    uint32_t idle = 0;
    for (; at < end && n < want && n + SLACK <= cap; at += 64) {
        BLOCK;
        uint64_t in = NAME(in)(x, q->set[0]) & here;
        if (wide) { WITH_HIGH(in) }
        const uint64_t out = ~in, mids = NAME(is)(x, q->close) & here;
        if (mids | (uint64_t)(open != RX_NONE)) idle = 0;
        else if (++idle == IDLE) {
            const size_t to = next_byte(hay, at + 64, end, q->close);
            if (to == RX_NONE) return n;
            size_t from = to;                   /* back to where the run before it can begin at the earliest; not further than this has jumped */
            while (from > at + 64 && (hay[from - 1] >= 0x80 || set_has(q->set[0], hay[from - 1]))) from--;
            idle = 0;
            if (from > at + 64) { at = from - 64; carry = over = 0; continue; }
        }
        if (open != RX_NONE && out) {
            const size_t e = at + (size_t)__builtin_ctzll(out);
            if (e > between + 1) { if (mid) mid[n] = between; m[n++] = (rx_match){open, e, 0}; last = e; }
            open = RX_NONE;
        }
        for (uint64_t c = mids & (in << 1 | carry); c; c &= c - 1) {
            const uint32_t i = (uint32_t)__builtin_ctzll(c);
            const uint64_t below = out & (((uint64_t)1 << i) - 1), above = out & ~(uint64_t)1 << i;
            const size_t start = below ? at + 64 - (size_t)__builtin_clzll(below) : carry ? run : at;
            if (start < last) continue;                 /* that run is the second of the last match */
            if (bound && !edge(q->before, hay, len, start)) continue;
            if (!above) { open = start; between = at + i; break; }
            const uint32_t e = (uint32_t)__builtin_ctzll(above);
            if (e == i + 1) continue;
            if (mid) mid[n] = at + i;
            m[n++] = (rx_match){start, at + e, 0};
            last = at + e;
        }
        if (out) run = at + 64 - (size_t)__builtin_clzll(out);
        else if (!carry) run = at;
        carry = in >> 63;
    }
    if (at >= end && open != RX_NONE && end > between + 1) { if (mid) mid[n] = between; m[n++] = (rx_match){open, end, 0}; }
    return n;
}

/* more: also classes that have only some characters outside ASCII, and what may not be empty.
 * From an opening byte to the closing one, if none of set[0] is between: that has what may not be there, and also the closing one. */
static ALWAYS size_t NAME(between)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, rx_match *restrict m, size_t cap, size_t want, bool more)
{
    const size_t begin = at;
    size_t n = 0, open = RX_NONE;
    const size_t least = q->min + (size_t)2;
    uint64_t over = 0;
    uint32_t idle = 0, wait = IDLE;
    bool was_high = false;
    V prev = SET1(0);
    for (; at < end && n < want && n + SLACK <= cap; at += 64) {
        BLOCK;
        uint64_t o = NAME(is)(x, q->open) & here, bad = 0;
        const uint64_t high = NAME(bits)(x) & here;
        const V before = prev;
        const bool look = (high != 0) | was_high;
        prev = x.v[64 / W - 1];
        was_high = high != 0;
        if (open == RX_NONE && !o) {
            over = 0;                           /* that is before anything that can open */
            if (++idle < wait) continue;
            idle = 0;
            const size_t to = next_byte(hay, at + 64, end, q->open);
            if (to == RX_NONE) return n;
            wait = to - at > 64 ? 1 : IDLE;
            at = to - 64;
            prev = SET1(0);
            was_high = false;
            continue;
        }
        idle = 0;
        if (q->high == HIGH_NONE) bad = high;
        else if (more && q->high >= HIGH_WORD) {
            if (high | over) {
                const uint64_t lead = NAME(leads)(x, q->lead) & here;
                bad = high & ~high_members(q, hay, at, end, lead, &over);
            }
        } else if (q->high == HIGH_CHARS && RX_UNLIKELY(look) && !NAME(valid_utf8)(x, before)) bad = invalid(hay, begin, at, end, high, &open);
        if (q->twin && !bad) {                  /* every other one opens; nothing here is worth a guess */
            const size_t odd = open != RX_NONE, k = (size_t)__builtin_popcountll(o);
            uint64_t left = o;
            m[n].start = open;
            for (size_t j = odd; j < odd + k; j += 4) for (size_t i = j; i < j + 4; i++) {
                const size_t to = at + (size_t)__builtin_ctzll(left | (uint64_t)1 << 63);
                left &= left - 1;
                m[n + i / 2].pattern = 0;
                *(i & 1 ? &m[n + i / 2].end : &m[n + i / 2].start) = to + (i & 1);
            }
            n += (odd + k) / 2;
            if (k) open = (odd + k) & 1 ? at + 63 - (size_t)__builtin_clzll(o) : RX_NONE;
            continue;
        }
        const uint64_t close = NAME(is)(x, q->close) & here, stop = (NAME(in)(x, q->set[0]) & here) | bad;
        for (;;) {
            uint64_t s = stop;
            if (open == RX_NONE) {
                if (!o) break;
                const uint32_t i = (uint32_t)__builtin_ctzll(o);
                open = at + i;
                s &= ~(uint64_t)1 << i;
            }
            if (!s) break;
            const uint32_t e = (uint32_t)__builtin_ctzll(s);
            const uint64_t hit = close >> e & (more ? (uint64_t)(at + e + 1 - open >= least) : 1);
            m[n] = (rx_match){open, at + e + 1, 0};
            n += hit;
            o &= ~(uint64_t)0 << e & ~(hit << e);       /* where a match failed, the next one may begin */
            open = RX_NONE;
        }
    }
    return n;
}

/* Where one byte of each set after the other ends. *unsure: see rx_batch_search. sets, fours: how many, and how many times four items each has;
 * 0: look it up. As constants they leave no branch but those on what the text has, which made dates 1.1 and hex 1.3 times as fast. */
static ALWAYS size_t NAME(fixed)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len_all, rx_match *restrict m, size_t cap, size_t want, size_t *unsure, uint32_t sets, uint32_t fours)
{
    size_t n = 0, last = at;
    uint32_t idle = 0, wait = IDLE;
    const size_t len = q->len;
    (void)fours;
#if W == 32
    V old[BATCH_SETS] = {SET1(0)};
#else
    uint64_t old[BATCH_SETS] = {0};
#endif
    for (; at < end && n < want && n + 64 <= cap; at += 64) {
        BLOCK;
        if (q->high && RX_UNLIKELY(NAME(bits)(x) & here)) {     /* then characters are not all of one byte; that only matters where there are such */
            const uint64_t lead = NAME(leads)(x, q->lead) & here;
            uint64_t over;
            if (lead && high_members(q, hay, at, end, lead, &over)) { *unsure = at; break; }
        }
        const rx_batch_shifts *const by = q->shifts;
        uint64_t sure = 0;
#if W == 32
        V all = SET1(0xFF);
#else
        uint64_t hit = ~(uint64_t)0;
#endif
        /* every item's mask, moved to where the match ends, with what comes in from the last block; four items of a set at a time */
#if defined __clang__ || __GNUC__ >= 16                /* older ones warn that they do not need it, and that cannot be turned off */
        #pragma GCC unroll 2
#endif
        for (uint32_t i = 0; i < (sets ? sets : q->nsets); i++) {
            const uint64_t now = (!sets && q->only[i] < 0x80 ? NAME(is)(x, q->only[i]) : NAME(in)(x, q->set[i])) & here;
            if (i == q->sure_set) sure = now;
#if W == 32
            const V v = _mm256_set1_epi64x((long long)now), o = old[i];
            const uint32_t from = sets ? i * fours * 4 : q->first[i], to = from + (sets ? fours * 4 : q->uses[i]);
            #pragma GCC unroll 2
            for (uint32_t k = from; k < to; k += 4) all = AND(all, OR(_mm256_sllv_epi64(v, LOAD(by->left + k)), _mm256_srlv_epi64(o, LOAD(by->right + k))));
            old[i] = v;
#else
            const uint64_t o = old[i] >> 1;
            for (uint32_t k = q->first[i], to = k + q->uses[i]; k < to; k++) hit &= now << by->left[k] | o >> (by->right[k] - 1);
            old[i] = now;
#endif
        }
        if (q->sure < 0x80) {
            if (sure) idle = 0;
            else if (++idle >= wait) {
                const size_t to = next_byte(hay, at + 64, end, q->sure);
                idle = 0;
                if (to == RX_NONE) return n;
                const size_t back = q->high ? 4 * (size_t)q->sure_at : q->sure_at;      /* the most that can be before it in a match */
                wait = to - at > 128 + back ? 2 : IDLE;       /* not 1: what began in the block before can end in this one */
                if (to > at + 64 + back) { at = to - back - 64; memset(old, 0, sizeof old); continue; }
            }
        }
#if W == 32
        const __m128i half = _mm_and_si128(_mm256_castsi256_si128(all), _mm256_extracti128_si256(all, 1));
        uint64_t hit = (uint64_t)_mm_cvtsi128_si64(_mm_and_si128(half, _mm_unpackhi_epi64(half, half)));
#endif
        for (; hit; hit &= hit - 1) {
            const size_t e = at + (size_t)__builtin_ctzll(hit) + 1;
            if (e - len < last) continue;
            if (q->before | q->after) { size_t from = e - len; if (!edges(q, hay, len_all, &from, e)) continue; }
            m[n++] = (rx_match){e - len, e, 0};
            last = e;
        }
    }
    return n;
}

/* Where a byte is b, or b with another case if low is 0x20. */
static ALWAYS V NAME(letter)(const uint8_t *p, V b, V low) { return EQ(OR(LOAD(p), low), b); }

/* Where a run that begins at `at` ends. */
static ALWAYS size_t NAME(run_end)(const uint8_t *restrict set, uint8_t q_high, const rx_range *restrict ranges, uint32_t nranges, const uint8_t *restrict hay, size_t at, size_t end)
{
    static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
    const V t = HALVES(set), b = HALVES(bit), high = SET1(q_high == HIGH_BYTES ? 0x80 : 0);
    for (;;) {
        if (RX_LIKELY(end - at >= W)) {
            const V v = LOAD(hay + at);
            const uint32_t out = BITS(EQ(OR(AND(SHUFFLE(t, v), SHUFFLE(b, AND(HIGH(v), SET1(15)))), AND(v, high)), SET1(0)));
            if (!out) { at += W; continue; }
            at += (size_t)__builtin_ctz(out);
        } else {
            while (at < end && (hay[at] < 0x80 ? set_has(set, hay[at]) : q_high == HIGH_BYTES)) at++;
            if (at == end) return at;
        }
        if (hay[at] < 0x80 || q_high == HIGH_NONE) return at;
        const size_t n = high_member(q_high, ranges, nranges, hay, at, end);
        if (!n) return at;
        at += n;
    }
}

/* Which bytes of v are in a set, or are not ASCII if high is 0x80. */
static ALWAYS V NAME(outside)(V v, V set, V bit, V high)
{
    return EQ(OR(AND(SHUFFLE(set, v), SHUFFLE(bit, AND(HIGH(v), SET1(15)))), AND(v, high)), SET1(0));
}
/* Where the run begins that ends at `to`, but not before `from`, nor so that it has more than max characters. RX_NONE: fewer than min. */
static ALWAYS size_t NAME(run_start)(const rx_batch_step *restrict v, const uint8_t *restrict hay, size_t from, size_t to)
{
    static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
    const V t = HALVES(v->set), b = HALVES(bit), high = SET1(v->high == HIGH_BYTES ? 0x80 : 0);
    size_t s = to, n = 0;                       /* characters */
    while (s - from >= W && !(v->max && n >= v->max)) {
        const uint32_t out = BITS(NAME(outside)(LOAD(hay + s - W), t, b, high));
        const uint32_t k = out ? (uint32_t)__builtin_clz(out) - (32 - W) : W;
        s -= k;
        n += k;
        if (k < W) break;
    }
    while (s > from && !(v->max && n >= v->max)) {
        size_t k = 1;
        if (hay[s - 1] < 0x80) { if (!set_has(v->set, hay[s - 1])) break; }
        else if (v->high == HIGH_NONE) break;
        else if (v->high != HIGH_BYTES) {
            while (k < 4 && s - k > from && (hay[s - k] & 0xC0) == 0x80) k++;
            if (high_member(v->high, v->ranges, v->nranges, hay, s - k, to) != k) break;
        }
        s -= k;
        n++;
    }
    if (v->max && n > v->max) s += n - v->max;      /* the last ones were all of one byte */
    return n < v->min ? RX_NONE : s;
}
/* The same for all runs before the first word, if there are several. Such as \s* are mostly empty, or one character. */
static __attribute__((noinline)) bool NAME(runs_start)(const rx_batch_chain *restrict c, const uint8_t *restrict hay, size_t last, size_t *restrict begin)
{
    for (uint32_t j = c->lead; j-- > 0;) {
        const rx_batch_step *const v = &c->v[j];
        size_t s = begin[j + 1];
        if (j && v->min <= 1 && !v->max) {
            const bool one = s > last && set_has(v->set, hay[s - 1]) && hay[s - 1] < 0x80;
            const size_t t = s - one;
            if (one >= v->min && (t == last || (hay[t - 1] < 0x80 && !set_has(v->set, hay[t - 1])))) { begin[j] = t; continue; }
        }
        if ((s = NAME(run_start)(v, hay, last, s)) == RX_NONE) return false;
        begin[j] = s;
    }
    return true;
}
/* Where the engines have to go on if nothing that was found up to s is a match: the next one can begin in the run before its first word, and s can
 * be anywhere in that. Not before `last`. */
static __attribute__((noinline)) size_t NAME(resume)(const rx_batch_chain *restrict c, const uint8_t *restrict hay, size_t last, size_t s)
{
    if (!c->lead) return s;
    while (s > last && (hay[s] & 0xC0) == 0x80) s--;        /* not from within a character */
    for (uint32_t i = c->lead; i-- > 0;) {
        rx_batch_step v = c->v[i];
        v.min = 0;
        v.max = 0;
        s = NAME(run_start)(&v, hay, last, s);
    }
    return s;
}
/* Where the first word of a match can begin at the earliest that has `other` at z: from there over what comes before it, as far as each can go. */
static __attribute__((noinline)) size_t NAME(before_other)(const rx_batch_chain *restrict c, const uint8_t *restrict hay, size_t from, size_t z)
{
    size_t s = z - from > c->other_off ? z - c->other_off : from;
    for (uint32_t i = c->other_step; i-- > c->lead && s > from;) {
        rx_batch_step v = c->v[i];
        if (v.words) { s = s - from > (size_t)v.words->max ? s - v.words->max : from; continue; }
        v.min = 0;
        v.max = 0;
        s = NAME(run_start)(&v, hay, from, s);
    }
    return s;
}
/* Words after a run that they can also be in: where one of them is, first or last, with its start in from..to. */
static ALWAYS uint32_t NAME(spots)(const rx_batch_words *restrict w, const uint8_t *restrict p, bool single)
{
    if (single) return BITS(AND(AND(NAME(letter)(p + w->rare[0], SET1(w->byte[0]), SET1(w->fold[0])), NAME(letter)(p + w->rare[1], SET1(w->byte[1]), SET1(w->fold[1]))),
                                NAME(letter)(p + w->rare[2], SET1(w->byte[2]), SET1(w->fold[2]))));
    V fit = SET1(0xFF);
    for (uint32_t k = 0; k < 3; k++) { const V v = LOAD(p + k); fit = AND(fit, AND(SHUFFLE(HALVES(w->lo[k]), AND(v, SET1(15))), SHUFFLE(HALVES(w->hi[k]), AND(HIGH(v), SET1(15))))); }
    return BITS(EQ(fit, SET1(0))) ^ (W == 32 ? 0xFFFFFFFFu : 0xFFFFu);
}
static ALWAYS bool NAME(fits)(const rx_batch_words *restrict w, const uint8_t *restrict hay, size_t s, size_t end, size_t *restrict len)
{
    uint8_t rest[BATCH_WORD_LEN];
    const uint8_t *text = hay + s;
    if (RX_UNLIKELY(end - s < sizeof rest)) { memset(rest, 0, sizeof rest); if (end > s) memcpy(rest, text, end - s); text = rest; }
    for (uint32_t k = 0; k < w->n; k++) if (is_word(w, k, text) && w->len[k] <= end - s) { *len = w->len[k]; return true; }
    return false;
}
static ALWAYS size_t NAME(first_of)(const rx_batch_words *restrict w, const uint8_t *restrict hay, size_t from, size_t to, size_t end, size_t *restrict len)
{
    const bool single = w->n == 1 && w->min > 1;
    size_t s = from;
    for (; s <= to && end - s >= W + BATCH_WORD_LEN; s += W) {
        uint32_t hit = NAME(spots)(w, hay + s, single);
        if (to - s < W - 1) hit &= (2u << (to - s)) - 1;
        for (; hit; hit &= hit - 1) { const size_t p = s + (size_t)__builtin_ctz(hit); if (NAME(fits)(w, hay, p, end, len)) return p; }
    }
    for (; s <= to && s < end; s++) if (NAME(fits)(w, hay, s, end, len)) return s;
    return RX_NONE;
}
static ALWAYS size_t NAME(last_of)(const rx_batch_words *restrict w, const uint8_t *restrict hay, size_t from, size_t to, size_t end, size_t *restrict len)
{
    const bool single = w->n == 1 && w->min > 1;
    size_t e = to + 1;                          /* those from there on are done */
    while (e > from && e + BATCH_WORD_LEN > end) if (e--, NAME(fits)(w, hay, e, end, len)) return e;
    while (e > from) {
        const size_t s = e - from >= W ? e - W : from;
        if (end - s < W + BATCH_WORD_LEN) { if (e--, NAME(fits)(w, hay, e, end, len)) return e; continue; }
        uint32_t hit = NAME(spots)(w, hay + s, single);
        if (e - s < W) hit &= (1u << (e - s)) - 1;
        while (hit) {
            const uint32_t k = 31 - (uint32_t)__builtin_clz(hit);
            if (NAME(fits)(w, hay, s + k, end, len)) return s + k;
            hit ^= 1u << k;
        }
        e = s;
    }
    return RX_NONE;
}
static __attribute__((noinline)) size_t NAME(without)(const uint8_t *restrict p, size_t most, const rx_batch_words *restrict q);
static __attribute__((noinline)) size_t NAME(seek)(const rx_batch_words *restrict w, const uint8_t *restrict hay, size_t at, size_t end)
{
    size_t len;
    while (at < end) {
        if (w->n == 1 && w->min > 1 && end - at >= 256 + 128) at += 256 * NAME(without)(hay + at, (end - at - 128) / 256, w);
        const size_t to = end - at > 255 ? at + 255 : end, s = NAME(first_of)(w, hay, at, to, end, &len);
        if (s != RX_NONE) return s;
        at = to + 1;
    }
    return RX_NONE;
}
/* Step i, a run, the words after it, which it can have in it too, and all that follows. What failed once is not tried again: from there to the end
 * of the run nothing matches, whatever came before; so no text is searched twice. */
static __attribute__((noinline)) size_t NAME(gap)(const rx_batch_chain *restrict c, uint32_t i, const uint8_t *restrict hay, size_t e, size_t end, chain_runs *restrict r, size_t *restrict begin);
/* The steps of a chain from `first` on, at e: where the match ends, or RX_NONE. begin: where each step does, and at last that end. */
static ALWAYS size_t NAME(steps)(const rx_batch_chain *restrict c, uint32_t first, const uint8_t *restrict hay, size_t e, size_t end, chain_runs *restrict r, size_t *restrict begin, bool gaps)
{
    uint32_t i = first;
    for (; i < c->n; i++) {
        const rx_batch_step *const v = &c->v[i];
        begin[i] = e;
        if (v->words) {
            const rx_batch_words *const w = v->words;
            uint8_t rest[BATCH_WORD_LEN];
            const uint8_t *text = hay + e;
            if (RX_UNLIKELY(end - e < sizeof rest)) { memset(rest, 0, sizeof rest); if (end > e) memcpy(rest, text, end - e); text = rest; }
            for (uint32_t k = 0;;) {
                if (is_word(w, k, text) && w->len[k] <= end - e) { e += w->len[k]; break; }
                if (w->odd) { const size_t z = odd_word(w, k, hay, e, end); if (z != RX_NONE) { e = z; break; } }
                if (++k == w->n) goto none;
            }
        } else if (gaps && v->gap) {
            if ((e = NAME(gap)(c, i, hay, e, end, r, begin)) == RX_NONE) goto none;
            return e;
        } else {
            size_t z;
            if (!v->min && e < end && hay[e] < 0x80 && !set_has(v->set, hay[e])) { r->from[i] = r->to[i] = e; r->failed[i] = false; continue; }      /* \s* */
            if (r->from[i] <= e && e <= r->to[i] && (e == r->to[i] || (hay[e] & 0xC0) != 0x80 || v->high == HIGH_BYTES)) {      /* not from within a character */
                if (r->failed[i]) goto none;
                z = r->to[i];
            } else {
                const bool before = gaps && e < r->from[i] && r->from[i] <= r->to[i];      /* when going back: then only up to the last one */
                z = NAME(run_end)(v->set, v->high, v->ranges, v->nranges, hay, e, before ? r->from[i] : end);
                const bool same = before && z == r->from[i];
                r->from[i] = e;
                if (same) { if (r->failed[i]) goto none; z = r->to[i]; }
                r->to[i] = z;
                r->failed[i] = false;
            }
            if ((e = limited(v, hay, e, z)) == RX_NONE) goto none;
            if (gaps && v->over && (e = give_back(v, hay, begin[i], e, end)) == RX_NONE) goto none;
        }
    }
    begin[i] = e;
    return e;
none:
    while (i-- > first) if (!c->v[i].words && !c->v[i].max) {   /* it went as far as it goes: from there on it is always the same */
        if (gaps && c->v[i].over && begin[i + 1] == begin[i]) continue;         /* but one that was empty has something to give back when it begins earlier */
        r->failed[i] = true;
    }
    return RX_NONE;
}

/* For a chain with `over`, in a function of its own: that makes the others slower. */
static __attribute__((noinline)) size_t NAME(steps_over)(const rx_batch_chain *restrict c, uint32_t first, const uint8_t *restrict hay, size_t e, size_t end, chain_runs *restrict r, size_t *restrict begin)
{
    return NAME(steps)(c, first, hay, e, end, r, begin, true);
}

/* run_end for what can be a lot of text: with all characters in the set, 64 bytes are checked to be valid at once. */
static ALWAYS size_t NAME(long_end)(const rx_batch_step *restrict v, const uint8_t *restrict hay, size_t at, size_t end)
{
    if (v->high == HIGH_CHARS && end - at >= 64) {
        static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
        const V t = HALVES(v->set), b = HALVES(bit), high = SET1(0x80);
        const size_t from = at;
        V prev = SET1(0);
        do {
            const NAME(block) x = NAME(load)(hay + at);
            uint64_t out = 0;
            V any = prev;
            for (size_t i = 0; i < 64 / W; i++) { out |= (uint64_t)BITS(NAME(outside)(x.v[i], t, b, high)) << (i * W); any = OR(any, x.v[i]); }
            if (BITS(any) && !NAME(valid_utf8)(x, prev)) break;
            if (out) return at + (size_t)__builtin_ctzll(out);
            prev = x.v[64 / W - 1];
            at += 64;
        } while (end - at >= 64);
        if (at > from) for (at--; (hay[at] & 0xC0) == 0x80; at--) {}        /* the last character could go on */
    }
    return NAME(run_end)(v->set, v->high, v->ranges, v->nranges, hay, at, end);
}
static __attribute__((noinline)) size_t NAME(gap)(const rx_batch_chain *restrict c, uint32_t i, const uint8_t *restrict hay, size_t e, size_t end, chain_runs *restrict r, size_t *restrict begin)
{
    static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
    enum { NEAR_BY = 64 };                      /* the first bytes are looked at for the end of the run and the words at once: most gaps are short */
    const rx_batch_step *const v = &c->v[i];
    const rx_batch_words *const w = c->v[i + 1].words;
    const bool lazy = v->gap == 2;
    size_t more = NEAR_BY, z, s = e, from, len, p, t;       /* lazy: looks at the run a bit at a time */
    bool done = true, masked = false;
    uint64_t hit = 0;
    if (r->from[i] <= e && e <= r->to[i] && (e == r->to[i] || (hay[e] & 0xC0) != 0x80 || v->high == HIGH_BYTES)) z = r->to[i];
    else {
        size_t k = 0;                           /* so far all is in the run, and ASCII unless any byte will do */
        bool ends = false;
        if (end - e >= NEAR_BY + 2 * BATCH_WORD_LEN) {
            const V set = HALVES(v->set), b = HALVES(bit), high = SET1(v->high == HIGH_BYTES ? 0x80 : 0);
            const bool single = w->n == 1 && w->min > 1;
            uint64_t out = 0, wide = 0;
            #pragma GCC unroll 4
            for (size_t j = 0; j < NEAR_BY; j += W) {
                const V x = LOAD(hay + e + j);
                out |= (uint64_t)BITS(NAME(outside)(x, set, b, high)) << j;
                wide |= (uint64_t)BITS(x) << j;
                hit |= (uint64_t)NAME(spots)(w, hay + e + j, single) << j;
            }
            k = out ? (size_t)__builtin_ctzll(out) : NEAR_BY;
            ends = out && (v->high == HIGH_NONE || !(wide >> k & 1));
        }
        if (ends || (lazy && k)) {
            z = e + k;
            done = ends;
            masked = true;
        } else {
            const size_t stop = lazy && end - e > more ? e + more : end;
            const bool before = e < r->from[i] && r->from[i] <= r->to[i] && r->from[i] <= stop;     /* when going back: only up to the last one */
            z = before && r->from[i] <= e + k ? r->from[i] : NAME(long_end)(v, hay, e + k, before ? r->from[i] : stop);
            if (before && z == r->from[i]) z = r->to[i];
            done = before || stop == end || z + 4 <= stop;      /* else it can go on, perhaps from a character that is cut off */
        }
        if (done) { r->from[i] = e; r->to[i] = z; }
    }
    if (masked && s + v->min <= z) s += v->min;             /* all of one byte */
    else for (uint32_t k = 0; k < v->min; k++) {
        if (s >= z) {
            if (done) return RX_NONE;
            const size_t stop = end - z > NEAR_BY ? z + NEAR_BY : end;      /* a few characters before one that is not ASCII, and more are needed */
            z = NAME(long_end)(v, hay, z, stop);
            done = stop == end || z + 4 <= stop;
            masked = false;
            if (s >= z) return RX_NONE;
        }
        const uint8_t b = hay[s];
        s += v->high == HIGH_BYTES || b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
    }
    if (r->lost_from[i] <= s && s <= r->lost_to[i]) return RX_NONE;
    for (from = s;;) {
        const bool known = s < r->lost_from[i] && r->lost_from[i] <= z;
        size_t to = known ? r->lost_from[i] - 1 : z;
        if (masked) {
            hit = hit >> (from - e) << (from - e);
            if (to - e < 63) hit &= ((uint64_t)2 << (to - e)) - 1;
            while (hit) {
                const uint32_t k = lazy ? (uint32_t)__builtin_ctzll(hit) : 63 - (uint32_t)__builtin_clzll(hit);
                hit ^= (uint64_t)1 << k;
                if (!NAME(fits)(w, hay, p = e + k, end, &len)) continue;
                begin[i + 1] = p;
                if ((t = NAME(steps)(c, i + 2, hay, p + len, end, r, begin, true)) != RX_NONE) return t;
            }
            masked = false;
            from = z - e < NEAR_BY ? z + 1 : z;             /* what begins right after those bytes was not seen */
        } else {
            for (;;) {
                p = lazy ? NAME(first_of)(w, hay, from, to, end, &len) : NAME(last_of)(w, hay, from, to, end, &len);
                if (p == RX_NONE) break;
                begin[i + 1] = p;
                if ((t = NAME(steps)(c, i + 2, hay, p + len, end, r, begin, true)) != RX_NONE) return t;
                if (lazy) from = p + 1; else if (p == from) break; else to = p - 1;
            }
            from = z + 1;
        }
        if (known) { r->lost_from[i] = s; return RX_NONE; }
        if (done) break;
        const size_t stop = end - z > (more *= 4) ? z + more : end;
        z = NAME(long_end)(v, hay, z, stop);
        done = stop == end || z + 4 <= stop;
    }
    r->lost_from[i] = s;
    r->lost_to[i] = z;
    return RX_NONE;
}

/* Whether what comes before step `seek` can be there, going back from z, where that is. True if that is not certain. Words begin at `at` or later, a run
 * before the first at `last`. */
static __attribute__((noinline)) bool NAME(behind)(const rx_batch_chain *restrict c, const uint8_t *restrict hay, size_t last, size_t at, size_t z)
{
    enum { FAR_BACK = 256 };                    /* no further, or the same text could be looked at for every word in it */
    const size_t stop = z > FAR_BACK ? z - FAR_BACK : 0;
    for (uint32_t i = c->seek; i-- > 0;) {
        const rx_batch_step *const v = &c->v[i];
        const size_t first = i < c->lead ? last : at, from = first > stop ? first : stop;
        if (from > first && z - from < BATCH_WORD_LEN) return true;
        if (v->words) {
            const rx_batch_words *const w = v->words;
            size_t len = 0;
            if (w->odd) return true;
            for (uint32_t k = 0; k < w->n; k++) {
                const size_t n = w->len[k];
                if (n > z - from) continue;
                const uint8_t *const p = hay + z - n;
                size_t j = 0;
                while (j < n && (p[j] | w->v[k].low[j]) == w->v[k].text[j]) j++;
                if (j < n) continue;
                if (len && len != n) return true;
                len = n;
            }
            if (!len) return false;
            z -= len;
        } else {
            const size_t s = NAME(run_start)(v, hay, from, z);
            if (from > first && (s == RX_NONE ? z - from < 4 * (size_t)v->min : s - from < 4)) return true;
            if (s == RX_NONE) return false;
            if (!v->sharp && !(v->max && v->min == v->max)) return true;       /* max 0: no limit */
            z = s;
        }
    }
    return true;
}

/* From p on, how many times 256 bytes have none of two letters at the places r0 and r1. A function of its own, so that the loop has all registers. */
static __attribute__((noinline)) size_t NAME(without)(const uint8_t *restrict p, size_t most, const rx_batch_words *restrict q)
{
    const V b0 = SET1(q->byte[0]), b1 = SET1(q->byte[1]), f0 = SET1(q->fold[0]), f1 = SET1(q->fold[1]);
    const size_t r0 = q->rare[0], r1 = q->rare[1];
    size_t k = 0;
    for (; k < most; k++, p += 256) {
        V any = SET1(0);
        #pragma GCC unroll 16
        for (size_t i = 0; i < 256; i += W) any = OR(any, AND(NAME(letter)(p + i + r0, b0, f0), NAME(letter)(p + i + r1, b1, f1)));
        if (BITS(any)) break;
    }
    return k;
}

/* Where the run ends that has its last byte before `pos`: masks of it from `low` on. */
#if W == 16
static inline size_t run_back(const uint64_t *restrict b, size_t pos, size_t low)
{
    while (pos > low) {
        const size_t w = (pos - 1) / 64, k = (pos - 1) % 64;
        const uint64_t out = ~b[w] << (63 - k);
        if (out) { pos -= (size_t)__builtin_clzll(out); break; }
        pos = w * 64;
    }
    return pos > low ? pos : low;
}
#endif
/* The chain, by masks: every place where its first steps can end is found at once, a few operations for each 64 bytes, and only from there it
 * goes back to where they begin. As there is one way to match, those that begin later do not end earlier. */
static __attribute__((noinline)) size_t NAME(masked)(const rx_batch *restrict all, const uint8_t *restrict hay, const size_t at, size_t end, size_t len_all, rx_match *restrict m, size_t n, size_t want, size_t *unsure, rx_span *restrict groups, size_t ngroups)
{
    const bool stay = rx_masks_after == 1, checks = all->before || all->after || all->starts;
    size_t seen = 0, looked = 0, found = n;     /* attempts, in so many blocks; matches before those */
    enum { KEPT = 64, MOST = 64 };              /* blocks: before those looked at, and of those */
    const rx_batch_chain *const restrict c = all->chain;
    const rx_batch_masks *const restrict k = c->masks;
    const size_t worth = k->worth / (W == 32 ? 1 : 4);       /* measured: with SSE masks take longer */
    uint64_t bits[MASK_SETS][KEPT + MOST + 1], mark[MOST], high[MOST + 1], carry[MASK_OPS] = {0}, spill[MASK_SETS] = {0};
    chain_runs runs;
    size_t begin[BATCH_STEPS + 1], last = at, kept = 0, blocks = 8;
    bool any_high = false;
    for (uint32_t i = 0; i < c->n; i++) { runs.from[i] = runs.lost_from[i] = 1; runs.to[i] = runs.lost_to[i] = 0; }
    for (uint32_t s = 0; s < k->nsets; s++) any_high = any_high || k->set[s].high != HIGH_NONE;
    for (size_t base = at;;) {
        const size_t left = end - base, nb = left / 64 + 1 < blocks ? left / 64 + 1 : blocks, whole = left / 64 < nb ? left / 64 : nb;
        uint8_t rest[64] = {0};
        uint64_t some = 0;
        if (whole < nb) memcpy(rest, hay + base + whole * 64, left % 64);
        const uint64_t here = whole < nb ? ((uint64_t)1 << left % 64) - 1 : 0;
#define EACH(to, what) do { for (size_t j = 0; j < whole; j++) { const NAME(block) x = NAME(load)(hay + base + j * 64); (to)[j] = what; } \
        if (whole < nb) { const NAME(block) x = NAME(load)(rest); (to)[whole] = what & here; } } while (0)
        for (uint32_t s = 0; s < k->nsets; s++) {
            uint64_t *const b = bits[s] + KEPT;
            if (k->set[s].one) {
                const V low = SET1(k->set[s].low), text = SET1(k->set[s].text);
                for (size_t j = 0; j < nb; j++) {
                    NAME(block) x = NAME(load)(j < whole ? hay + base + j * 64 : rest);
                    for (size_t i = 0; i < 64 / W; i++) x.v[i] = EQ(OR(x.v[i], low), text);
                    b[j] = NAME(bits)(x);
                }
                if (whole < nb) b[whole] &= here;
            } else EACH(b, NAME(in)(x, k->set[s].set));
        }
        if (any_high) { EACH(high, NAME(bits)(x)); for (size_t j = 0; j < nb; j++) some |= high[j]; }
        for (uint32_t s = 0; s < k->nsets && any_high; s++) {
            uint64_t *const b = bits[s] + KEPT;
            uint64_t over = spill[s];
            spill[s] = 0;
            if (!some || k->set[s].high == HIGH_NONE) continue;
            if (k->set[s].high == HIGH_BYTES) { for (size_t j = 0; j < nb; j++) b[j] |= high[j]; continue; }
            for (size_t j = 0; j < nb; j++) {
                if (!high[j]) { b[j] |= over; over = 0; continue; }
                const NAME(block) x = NAME(load)(j < whole ? hay + base + j * 64 : rest);
                const uint64_t lead = NAME(leads)(x, k->set[s].more->lead);
                uint64_t in = over;
                if (!lead) over = 0;
                else in = high_members(k->set[s].more, hay, base + j * 64, end, lead, &over);
                if (k->set[s].counted && (in | over)) { *unsure = last; return n; }
                b[j] |= in;
            }
            spill[s] = over;
        }
        uint64_t any = 1;
        for (size_t j = 0; j < nb; j++) mark[j] = ~(uint64_t)0;
        for (uint32_t o = 0; o < k->nops; o++) {
            const uint64_t *const b = bits[k->op[o] & ~MASK_STAR] + KEPT;
            uint64_t in = carry[o];
            if (!any && !in) continue;
            any = 0;
            if (k->op[o] & MASK_STAR) {
                for (size_t j = 0; j < nb; j++) {
                    const uint64_t t = mark[j] & b[j], sum = t + b[j], r = sum + in;
                    in = (uint64_t)(sum < t) | (uint64_t)(r < sum);
                    mark[j] = (r | mark[j]) & ~b[j];
                    any |= mark[j];
                }
            } else {
                for (size_t j = 0; j < nb; j++) {
                    const uint64_t t = mark[j] & b[j];
                    mark[j] = t << 1 | in;
                    in = t >> 63;
                    any |= mark[j];
                }
            }
            carry[o] = in;
            if (o == k->probe) for (size_t j = 0; j < nb; j++) seen += (size_t)__builtin_popcountll(mark[j]);
        }
        const size_t first = (KEPT - kept) * 64;        /* that is where `bits` begin */
        const size_t so_far = n;
        for (size_t j = 0; j < nb && any; j++) for (uint64_t e = mark[j], from = base + j * 64; e; e &= e - 1) {
            const size_t to = from + (size_t)__builtin_ctzll(e);
            size_t s = to, z = to;
            if (to > end) break;
            if (to < last + k->shortest) {      /* the first that can be one */
                const size_t skip = last + k->shortest - from;
                if (skip >= 64) break;
                e = (e & ~(uint64_t)0 << skip) | (uint64_t)1 << (skip - 1);        /* the loop takes the lowest away; skip is not 0, as to >= from */
                continue;
            }
            for (uint32_t i = k->steps; i-- > 0;) {
                const rx_batch_step *const v = &c->v[i];
                const size_t len = v->words ? v->words->len[0] : v->max;
                if (len) { if (s - last < len) goto next; s -= len; }
                else {
                    const size_t after = s;
                    const size_t oldest = base - kept * 64;
                    if (s > oldest) s = run_back(bits[k->of[i]], s + KEPT * 64 - base, first) + base - KEPT * 64;
                    if (s <= oldest && s > last) {      /* what is before that has no masks any more */
                        rx_batch_step all_of = *v;
                        all_of.min = 0;
                        while (s < after && (hay[s] & 0xC0) == 0x80) s++;       /* they can begin within a character */
                        s = NAME(run_start)(&all_of, hay, last, s);
                    }
                    if (s <= last) {            /* the last match can have ended within a character: its rest is none */
                        s = last;
                        if (v->high != HIGH_BYTES) while (s < after && (hay[s] & 0xC0) == 0x80) s++;
                    }
                    if (after - s < v->min) goto next;
                }
                begin[i] = s;
            }
            if (k->steps == c->n) begin[c->n] = to;
            else if ((z = c->over ? NAME(steps_over)(c, k->steps, hay, to, end, &runs, begin) : NAME(steps)(c, k->steps, hay, to, end, &runs, begin, false)) == RX_NONE) continue;
            if (checks) { if (!edges(all, hay, len_all, begin, z)) continue; s = begin[0]; }
            if (groups) {
                rx_span *const g = groups + n * ngroups;
                if (ngroups) g[0] = (rx_span){s, z};
                for (size_t i = 1; i < ngroups; i++) {
                    if (i >= all->ngroups || c->at[i][0].step < 0) { g[i] = (rx_span){RX_NONE, RX_NONE}; continue; }
                    g[i] = (rx_span){begin[c->at[i][0].step] + c->at[i][0].off, begin[c->at[i][1].step] + c->at[i][1].off};
                }
            }
            m[n++] = (rx_match){s, z, 0};
            last = z;
            if (n == want) { return n; }
        next:;
        }
        if (whole < nb) return n;
        looked += nb;
        if (looked >= 64) {                     /* little to find: the other search is faster. Only where nothing has begun, so that it does not have to go back */
            uint64_t begun = 0;
            for (uint32_t o = 0; o < k->nops; o++) begun |= carry[o];
            if (!begun && !stay && (seen * worth < looked * 32 || (n == found && far_off(c, hay, base + nb * 64, end)))) {
                *unsure = (base + nb * 64 < last ? last : base + nb * 64) | BY_MASKS;
                return n;
            }
            if (!begun) { looked = 0; seen = 0; found = n; }
        }
        for (uint32_t s = 0; s < k->nsets; s++) if (k->set[s].run) memmove(bits[s], bits[s] + nb, KEPT * sizeof **bits);
        kept = kept + nb < KEPT ? kept + nb : KEPT;
        base += nb * 64;
        blocks = blocks < MOST / 2 ? blocks * 2 : MOST;
        if (n > so_far) { const size_t rest_of = (want - n) * nb / (n - so_far) + 2; if (rest_of < blocks) blocks = rest_of; }
    }
#undef EACH
}

/* Words. Every place where one can begin, by three of its bytes, is compared in full. many: more than BATCH_FEW; the vectors only tell
 * where one of a group of them can begin, and tables which. single: there is one, of 2 bytes or more. odd: see
 * rx_batch_words; what could have such a letter in it is left to the engines. bound: \b before or after. run: BATCH_PHRASE; mid: where
 * the runs begin, or NULL. link: BATCH_CHAIN; groups: n of them for each match, or NULL. That stops at `want` matches, the others after the block. */
static ALWAYS size_t NAME(words)(const rx_batch *restrict all, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, size_t want, size_t *unsure, size_t *restrict mid, rx_span *restrict groups, size_t ngroups, bool single, bool odd, bool bound, bool run, bool link, bool gaps, bool many)
{
    const rx_batch_chain *const restrict c = all->chain;
    const uint32_t lead = link ? c->lead : 0;
    chain_runs runs;
    size_t begin[BATCH_STEPS + 1], rare_at = 0, skipped = 0, known = RX_NONE;
    uint32_t tries = 0;
    uint64_t before = 0;                        /* which bytes of the last block can be in the first run, if at == known */
    enum { ATTEMPTS = 64 };
    uint32_t failed = 0;                        /* since the search was at mark, with n == had */
    size_t mark = at, had = 0;
    if (gaps && c->must != 0xFF && next_byte(hay, at, end, c->must) == RX_NONE) return 0;
    bool jump = link && c->rare != 0xFF, second = false;       /* second: jump to `other` */
    const bool deep = link && c->n > 3;         /* else what matches takes no longer than by masks */
    const bool checks = (link || run) && (all->before || all->after || all->starts);
    const uint32_t masks_after = link ? rx_masks_after : 0;
    size_t tried = 0, since = at;               /* attempts, all of them, since the search was there */
    size_t sixteen = at;                        /* where the last 16 attempts that failed began */
    bool by_word = gaps && c->seek && !c->check;       /* jump to the next one of `seek`, not to the next `rare` */
    if (link) for (uint32_t i = 0; i < c->n; i++) { runs.from[i] = runs.lost_from[i] = 1; runs.to[i] = runs.lost_to[i] = 0; }
    const rx_batch_words *const restrict q = all->words;
    const uint64_t (*const restrict by)[256] = q->by;
    size_t run_from = 1, run_to = 0;            /* the last one: what begins within it ends there too, so that no byte is looked at over and over */
    enum { PAST = 64 + 64 };                    /* how far from `at` this may read: 64, and a word or a vector more */
    uint8_t rest[2 * PAST];
    size_t n = 0, last = at, copied = RX_NONE;
    uint32_t idle = 0;
    const V low = SET1(15), none = SET1(0);
    V b[3], f[3], lo[3], hi[3];
    const size_t r0 = q->rare[0], r1 = q->rare[1], r2 = q->rare[2];
    #pragma GCC unroll 3
    for (uint32_t k = 0; k < 3; k++) { b[k] = SET1(q->byte[k]); f[k] = SET1(q->fold[k]); lo[k] = HALVES(q->lo[k]); hi[k] = HALVES(q->hi[k]); }
    for (; at < end && n < want && n + 64 <= cap; at += 64) {
        if (link && !odd && c->masks && tried >= masks_after && !(second && jump)) {
            if (at - since < tried * (c->masks->worth / (W == 32 ? 1 : 4)) && (by_word || !c->check || masks_after == 1)) {
                const size_t from = at < end ? NAME(resume)(c, hay, last, at) : last;
                *unsure = (from > last ? from : last) | BY_MASKS;
                return n;
            }
            tried = 0;
            since = at;
        }
        if (link && jump && at >= rare_at) {    /* to where a match can begin that has the next rare byte in it */
            size_t z = by_word ? NAME(seek)(c->v[c->seek].words, hay, at, end) : next_byte(hay, at, end, second ? c->other : c->rare);
            if (by_word && c->check) while (z != RX_NONE && !NAME(behind)(c, hay, last, at, z)) z = NAME(seek)(c->v[c->seek].words, hay, z + 1, end);
            if (z == RX_NONE) break;
            rx_batch_step upto = {.high = by_word ? c->word_high : c->upto_high};
            memcpy(upto.set, by_word ? c->word_upto : c->upto, sizeof upto.set);
            const size_t to = second && !by_word ? NAME(before_other)(c, hay, at, z) : NAME(run_start)(&upto, hay, at, z);
            skipped += to - at;
            at = to;
            rare_at = z + 1;
            const uint32_t worth = by_word ? c->word_worth : c->worth;
            if (++tries == (worth > 256 ? 4u : 16u)) {
                jump = skipped >= tries * (size_t)worth;
                tries = 0;
                skipped = 0;
            }
        }
        if (many && !odd && idle >= IDLE && q->first != 0xFF) {         /* none for a while, and they all begin with that */
            const size_t z = next_byte(hay, at, end, q->first);
            if (z == RX_NONE) break;
            at = z;
            idle = 0;
        }
        const uint8_t *p = hay + at;
        uint64_t hit = 0;
        uint8_t which[64];
        if (RX_UNLIKELY(end - at < PAST)) {
            if (copied == RX_NONE) { copied = at; memset(rest, 0, sizeof rest); memcpy(rest, p, end - at); }
            p = rest + (at - copied);           /* a zero byte in a word can match what is past the end: see FITS */
        }
        if (single) {
            if (idle >= IDLE) {                 /* none for a while: look for two of the bytes, in more text at a time */
                if (link && !odd && end - at >= 256 + PAST) {
                    const size_t k = 256 * NAME(without)(p, (end - at - PAST) / 256, q);
                    at += k;
                    p += k;
                } else
                while (end - at >= 128 + PAST) {
                    V any = none;
                    #pragma GCC unroll 8
                    for (size_t i = 0; i < 128; i += W) any = OR(any, AND(NAME(letter)(p + i + r0, b[0], f[0]), NAME(letter)(p + i + r1, b[1], f[1])));
                    if (odd) for (size_t i = 0; i < 128 + BATCH_WORD_LEN; i += W) {      /* one that begins here can have such a letter further on */
                        const V v = LOAD(p + i), w = LOAD(p + i + 1);
                        any = OR(any, OR(AND(EQ(v, SET1(0xC5)), EQ(w, SET1(0xBF))), AND(EQ(v, SET1(0xE2)), EQ(w, SET1(0x84)))));
                    }
                    if (BITS(any)) break;
                    at += 128;
                    p += 128;
                }
                idle = 0;
            }
            #pragma GCC unroll 4
            for (size_t i = 0; i < 64; i += W)
                hit |= (uint64_t)BITS(AND(AND(NAME(letter)(p + i + r0, b[0], f[0]), NAME(letter)(p + i + r1, b[1], f[1])), NAME(letter)(p + i + r2, b[2], f[2]))) << i;
        } else {
            #pragma GCC unroll 4
            for (size_t i = 0; i < 64; i += W) {
                V fit = SET1(0xFF);
                #pragma GCC unroll 3
                for (uint32_t k = 0; k < 3; k++) { const V v = LOAD(p + i + k); fit = AND(fit, AND(SHUFFLE(lo[k], AND(v, low)), SHUFFLE(hi[k], AND(HIGH(v), low)))); }
                if (!many) STORE(which + i, fit);
                hit |= (uint64_t)(BITS(EQ(fit, none)) ^ (W == 32 ? 0xFFFFFFFFu : 0xFFFFu)) << i;
            }
        }
        size_t sure = 64;                       /* what begins from there on could have such a letter in it */
        if (odd) {
            V any = none;
            #pragma GCC unroll 6
            for (size_t i = 0; i < 96; i += W) any = OR(any, LOAD(p + i));
            if (RX_UNLIKELY(BITS(any))) {
                for (size_t i = 0; i < 96; i += W) {
                    const V v = LOAD(p + i), w = LOAD(p + i + 1);
                    const uint32_t found = BITS(OR(AND(EQ(v, SET1(0xC5)), EQ(w, SET1(0xBF))), AND(EQ(v, SET1(0xE2)), EQ(w, SET1(0x84)))));
                    if (!found) continue;
                    const size_t o = i + (size_t)__builtin_ctz(found) + 1;
                    if (o < sure + q->max) sure = o < q->max ? 0 : o - q->max;
                    break;
                }
                if (sure < 64) hit &= ((uint64_t)1 << sure) - 1;
            }
        }
        if (lead && hit && c->near_min) {       /* what comes before has to be long enough: the first few of it are seen here */
            static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
            const V t = HALVES(c->near), o = HALVES(bit), high = SET1(c->near_high ? 0x80 : 0);
            uint64_t in = 0;
            #pragma GCC unroll 4
            for (size_t i = 0; i < 64; i += W) in |= (uint64_t)(BITS(NAME(outside)(LOAD(p + i), t, o, high)) ^ (W == 32 ? 0xFFFFFFFFu : 0xFFFFu)) << i;
            if (known != at) before = ~(uint64_t)0;
            for (uint32_t k = 1; k <= c->near_min; k++) hit &= in << k | before >> (64 - k);
            before = in;
            known = at + 64;
        }
        idle = !hit ? idle + 1 : link ? idle : 0;       /* link: only what is a word counts, see below */
        for (; hit; hit &= hit - 1) {
            const size_t i = (size_t)__builtin_ctzll(hit), s = at + i;
            if (s < last) continue;
            tried += deep;
            uint32_t w = 0;
            uint64_t left = single ? 1 : many ? by[0][p[i]] & by[1][p[i + 1]] & by[2][p[i + 2]] : which[i];
            if (many && !left) continue;
            size_t e, z;
#define FITS (is_word(q, w, p + i) && (e = s + q->len[w]) <= end && (!bound || bounds(q, hay, s, e, len)))
            for (;;) {
                if (!single) w = (uint32_t)__builtin_ctzll(left);
                if (FITS) {
                    if (link) {
                        idle = 0;
                        begin[0] = begin[lead] = s;
                        if (lead == 1) { if ((begin[0] = NAME(run_start)(&c->v[0], hay, last, s)) == RX_NONE) goto next; }
                        else if (lead && !NAME(runs_start)(c, hay, last, begin)) goto next;
                        if ((z = NAME(steps)(c, lead + 1u, hay, e, end, &runs, begin, gaps)) != RX_NONE && (!checks || edges(all, hay, len, begin, z))) break;
                    } else
                    if (!run) { z = e; break; }
                    else {
                        if (run_from <= e && e <= run_to) z = run_to;       /* and that was no match, or this would not be tried */
                        else { z = NAME(run_end)(all->set[0], all->high, all->ranges, all->nranges, hay, e, end); run_from = e; run_to = z; }
                        if (z - e >= all->min && (all->close == 0xFF || (z < end && hay[z++] == all->close)) && (!checks || (begin[0] = s, edges(all, hay, len, begin, z)))) break;
                    }
                }
                if (single || !(left &= left - 1)) goto next;
            }
#undef FITS
            if (run && mid) mid[n] = e;
            if (link && groups) {
                rx_span *const g = groups + n * ngroups;
                if (ngroups) g[0] = (rx_span){begin[0], z};
                for (size_t j = 1; j < ngroups; j++) {
                    if (j >= all->ngroups || c->at[j][0].step < 0) { g[j] = (rx_span){RX_NONE, RX_NONE}; continue; }
                    g[j] = (rx_span){begin[c->at[j][0].step] + c->at[j][0].off, begin[c->at[j][1].step] + c->at[j][1].off};
                }
            }
            m[n++] = (rx_match){link ? begin[0] : s, z, 0};
            last = z;
            if (link && n == want) return n;
            if ((run || link) && last >= at + 64) { at = last - 64; break; }
            if (link) continue;
        next:
            if (link) { failed++; tried += !deep; }
            if (link && !by_word && !(second && jump) && failed % 16 == 0 && far_off(c, hay, s, end)) { jump = second = true; rare_at = 0; tries = 0; skipped = 0; tried = 0; since = s; failed = 0; mark = s; had = n; }
            if (gaps && failed % 16 == 0 && c->seek) {
                if (by_word ? !jump && !c->masks : s - sixteen < 16 * 1024) { jump = by_word = true; rare_at = 0; tries = 0; skipped = 0; tried = 0; since = s; }      /* perhaps it is worth it here */
                sixteen = s;
            }
            if (link && failed == ATTEMPTS) {
                if (s - mark < ATTEMPTS * (size_t)c->dense && n - had < ATTEMPTS / 4) { *unsure = NAME(resume)(c, hay, last, s); return n; }
                failed = 0;
                mark = s;
                had = n;
            }
        }
        if (odd && RX_UNLIKELY(sure < 64) && at + sure < end) {
            if (!n) *unsure = at + sure <= last ? last : link ? NAME(resume)(c, hay, last, at + sure) : at + sure;
            break;
        }
    }
    return n;
}

static __attribute__((noinline)) size_t NAME(many)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, size_t want, size_t *unsure, size_t *restrict mid, rx_span *restrict groups, size_t n)
{
    const bool odd = q->words->odd;
#define MANY(odd, bound, run, link, gaps) return NAME(words)(q, hay, at, end, len, m, cap, want, unsure, mid, groups, n, false, odd, bound, run, link, gaps, true)
    if (q->kind == BATCH_CHAIN) MANY(odd, true, false, true, q->chain->gaps);
    if (q->kind == BATCH_PHRASE) MANY(odd, true, true, false, false);
    if (odd) MANY(true, true, false, false, false);
    if (q->words->before || q->words->after) MANY(false, true, false, false, false);
    MANY(false, false, false, false, false);
#undef MANY
}

/* A function of its own: as a part of the one below it made BATCH_WORDS slower by a tenth. */
static __attribute__((noinline)) size_t NAME(phrases)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, size_t want, size_t *unsure, size_t *restrict mid)
{
    const rx_batch_words *const l = q->words;
#define PHRASE(single, odd, many) return NAME(words)(q, hay, at, end, len, m, cap, want, unsure, mid, NULL, 0, single, odd, true, true, false, false, many)
    if (l->n == 1 && l->min > 1) { if (l->odd) PHRASE(true, true, false); PHRASE(true, false, false); }
    if (l->by) return NAME(many)(q, hay, at, end, len, m, cap, want, unsure, mid, NULL, 0);
    if (l->odd) PHRASE(false, true, false);
    PHRASE(false, false, false);
#undef PHRASE
}

static ALWAYS size_t NAME(links)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t want, rx_span *restrict groups, size_t n, size_t *unsure, bool gaps)
{
    const rx_batch_words *const l = q->words;
#define CHAIN(single, odd, many) return NAME(words)(q, hay, at, end, len, m, SIZE_MAX, want, unsure, NULL, groups, n, single, odd, true, false, true, gaps, many)
    if (l->n == 1 && (l->min > 1 || !l->odd)) { if (l->odd) CHAIN(true, true, false); CHAIN(true, false, false); }
    if (l->by) return NAME(many)(q, hay, at, end, len, m, SIZE_MAX, want, unsure, NULL, groups, n);
    if (l->odd) CHAIN(false, true, false);
    CHAIN(false, false, false);
#undef CHAIN
}
static __attribute__((noinline)) size_t NAME(chains)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t want, rx_span *restrict groups, size_t n, size_t *unsure)
{
    return NAME(links)(q, hay, at, end, len, m, want, groups, n, unsure, false);
}
static __attribute__((noinline)) size_t NAME(gapped)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t want, rx_span *restrict groups, size_t n, size_t *unsure)
{
    return NAME(links)(q, hay, at, end, len, m, want, groups, n, unsure, true);
}

/* ---- BATCH_PARTS ---------------------------------------------------------------------------- */

/* Where step v ends if it begins at `at`; RX_NONE: there are too few of them. */
static ALWAYS size_t NAME(part_end)(const rx_batch_step *restrict v, const uint8_t *restrict hay, size_t at, size_t end)
{
    if (!v->max) {
        size_t z = at;
        if (RX_LIKELY(end - at >= 16)) {        /* most are short */
            static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
            const rx_v16 x = V16_LOAD(hay + at);
            const uint32_t out = V16_BITS(V16_EQ(V16_AND(V16_SHUFFLE(V16_LOAD(v->set), x), V16_SHUFFLE(V16_LOAD(bit), V16_AND(V16_HIGH(x), V16_SET1(15)))), V16_SET1(0)));
            if (out) { z += (size_t)__builtin_ctz(out); if (hay[z] < 0x80 || !v->high) return z - at < v->min ? RX_NONE : z; }
        }
        return limited(v, hay, at, NAME(run_end)(v->set, v->high, v->ranges, v->nranges, hay, z, end));
    }
    uint32_t n = 0;
    for (; n < v->max && at < end; n++) {
        const uint8_t b = hay[at];
        size_t k = 1;
        if (b < 0x80) { if (!set_has(v->set, b)) break; }
        else if (!v->high || (v->high != HIGH_BYTES && !(k = high_member(v->high, v->ranges, v->nranges, hay, at, end)))) break;
        at += k;
    }
    return n < v->min ? RX_NONE : at;
}
/* The steps from i on, at `at`: where the match ends, or RX_NONE. begin: where each step does, and at last that end; far: the last place at which
 * a step was tried. Either can be NULL: not wanted. */
static ALWAYS size_t NAME(parts_on)(const rx_batch_parts *restrict p, uint32_t i, const uint8_t *restrict hay, size_t at, size_t end, size_t *restrict begin, size_t *restrict far)
{
    for (; i < p->n; i++) {
        const rx_batch_part *const v = &p->v[i];
        if (begin) begin[i] = at;
        if (far && at > *far) *far = at;
        if (v->kind == PART_RUN) { if ((at = NAME(part_end)(&v->run, hay, at, end)) == RX_NONE) return RX_NONE; continue; }
        const uint32_t in = v->inside;
        for (;;) {
            size_t e = at;
            for (uint32_t k = 1; k <= in; k++) {
                if (begin) begin[i + k] = e;
                if (far && e > *far) *far = e;
                if ((e = NAME(part_end)(&v[k].run, hay, e, end)) == RX_NONE) break;
            }
            if (e == RX_NONE) {
                if (begin && v->kind == PART_OPT) for (uint32_t k = 1; k <= in; k++) begin[i + k] = RX_NONE;       /* in the others no group begins */
                break;
            }
            at = e;
            if (v->kind == PART_OPT) break;
        }
        i += in;
    }
    if (begin) begin[i] = at;
    return at;
}
/* The steps before the key, from there back: where the match begins, but not before `last`. */
static ALWAYS size_t NAME(part_start)(const rx_batch_step *restrict v, const uint8_t *restrict hay, size_t last, size_t s)
{
    if (!v->max || v->max > 8 || (s > last && hay[s - 1] >= 0x80)) return NAME(run_start)(v, hay, last, s);
    uint32_t n = 0;
    for (; n < v->max && s > last; n++, s--) {
        const uint8_t b = hay[s - 1];
        if (b >= 0x80) { rx_batch_step rest = *v; rest.min = v->min > n ? v->min - n : 0; rest.max = v->max - n; return NAME(run_start)(&rest, hay, last, s); }
        if (!set_has(v->set, b)) break;
    }
    return n < v->min ? RX_NONE : s;
}
static ALWAYS size_t NAME(parts_back)(const rx_batch_parts *restrict p, const uint8_t *restrict hay, size_t s, size_t last)
{
    for (uint32_t i = p->key; i-- > 0;) {
        const rx_batch_part *const v = &p->v[i];
        if (!v->of) { if ((s = NAME(part_start)(&v->run, hay, last, s)) == RX_NONE) return RX_NONE; continue; }
        const uint32_t g = v->of - 1u;
        size_t b = s;
        for (; i > g && b != RX_NONE; i--) b = NAME(part_start)(&p->v[i].run, hay, last, b);
        if (b != RX_NONE) s = b;
        i = g;
    }
    return s;
}
/* A bit for each byte from q on that can be the key. two: also looks at `second`, by the top bit of each byte: what is not ASCII may be one. */
static ALWAYS NAME(block) NAME(keys)(const rx_batch_parts *restrict p, const uint8_t *restrict q, bool two)
{
    static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
    const V low = SET1(p->low), byte = SET1(p->byte);
    NAME(block) x = NAME(load)(q);
    for (size_t i = 0; i < 64 / W; i++) x.v[i] = EQ(OR(x.v[i], low), byte);
    if (!two) return x;
    const V t = HALVES(p->second), b = HALVES(bit);
    const NAME(block) y = NAME(load)(q + p->off);
    for (size_t i = 0; i < 64 / W; i++) {
        V in = XOR(EQ(AND(SHUFFLE(t, y.v[i]), SHUFFLE(b, AND(HIGH(y.v[i]), SET1(15)))), SET1(0)), SET1(0xFF));
        if (p->high) in = OR(in, y.v[i]);
        if (p->via) for (int k = p->off > 0 ? 1 : p->off + 1; k < (p->off > 0 ? p->off : 0); k++) in = OR(in, LOAD(q + (ptrdiff_t)(i * W) + k));
        x.v[i] = AND(x.v[i], in);
    }
    return x;
}
/* The next places from *at on that can be the key, as bits from there; 0: there are none. */
static ALWAYS uint64_t NAME(next_keys)(const rx_batch_parts *restrict p, const uint8_t *restrict hay, size_t *restrict at, size_t end, bool two, bool starts)
{
    const rx_batch_step *const v = &p->v[p->key].run;
    size_t i = *at;
    for (; i < end; i += 64) {
        uint64_t e = 0;
        if (RX_LIKELY(i >= PART_NEAR && end - i >= 64 + PART_NEAR)) {
            if (starts) {
                const NAME(block) x = NAME(load)(hay + i);
                const uint64_t in = NAME(in)(x, v->set);
                e = in & ~(in << 1 | set_has(v->set, hay[i - 1]));
                if (v->high) e |= NAME(leads)(x, p->lead);
            } else {
                for (uint32_t idle = 0; end - i >= 128 + PART_NEAR; idle++) {
                    if (idle == IDLE && !p->low) {          /* none for a while: just that byte is found faster */
                        const size_t far = next_byte(hay, i, end, p->byte);
                        if (far == RX_NONE) { *at = end; return 0; }
                        if (far - i >= 64) { i = far - far % 64 + i % 64; if (i > far) i -= 64; }
                        idle = 0;
                        if (end - i < 128 + PART_NEAR) break;
                    }
                    const NAME(block) x = NAME(keys)(p, hay + i, two), y = NAME(keys)(p, hay + i + 64, two);
                    V any = OR(x.v[0], y.v[0]);
                    for (size_t k = 1; k < 64 / W; k++) any = OR(any, OR(x.v[k], y.v[k]));
                    if (!BITS(any)) { i += 128; continue; }
                    if (!(e = NAME(bits)(x))) { i += 64; e = NAME(bits)(y); }
                    break;
                }
                if (!e && end - i >= 64 + PART_NEAR) e = NAME(bits)(NAME(keys)(p, hay + i, two));
                else if (!e) { i -= 64; continue; }          /* near the end: byte by byte */
            }
        } else for (size_t k = 0; k < 64 && k < end - i; k++) {          /* the start and the end of the text */
            const uint8_t b = hay[i + k];
            const bool in = !starts ? (b | p->low) == p->byte : b >= 0x80 ? v->high != HIGH_NONE : set_has(v->set, b) && !(i + k && hay[i + k - 1] < 0x80 && set_has(v->set, hay[i + k - 1]));
            e |= (uint64_t)in << k;
        }
        if (e) { *at = i; return e; }
    }
    *at = end;
    return 0;
}
static ALWAYS size_t NAME(parts_by)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups, bool starts)
{
    enum { FAILS = 16, APART = 256 };           /* so many that are no match, closer together than this: it is worth to look at `second`, unless that does not help */
    const rx_batch_parts *const restrict p = q->parts;
    size_t n = 0, last = at, since = at, before = 0, fails = 0;
    bool two = false, help = p->off != 0, first = starts;           /* first: a run can start at `last` though there is more of it before that */
    uint64_t e = 0;
    while (n < cap) {
        size_t k = last;
        if (starts && first) first = false;
        else {
            if (!e) { if (!(e = NAME(next_keys)(p, hay, &at, end, two, starts))) break; }
            k = at + (size_t)__builtin_ctzll(e);
            e &= e - 1;
            if (!e) at += 64;
            if (k < last) continue;
        }
        size_t z = NAME(parts_on)(p, p->key, hay, k, end, NULL, NULL), s = z == RX_NONE ? RX_NONE : NAME(parts_back)(p, hay, k, last);
        if (s == RX_NONE) {
            if (++fails < FAILS) continue;
            const size_t apart = k - since;
            if (two) help = apart > 2 * before;     /* it stays if there are half as many now */
            else before = apart;
            two = help && (two || apart < FAILS * APART);
            since = k;
            fails = 0;
            continue;
        }
        if (RX_UNLIKELY(p->look)) for (size_t i = k + 1, to = end - s > p->look ? s + p->look : end; i < to; i++) {       /* one with its key later, that begins earlier */
            if (to - i >= 16) {
                const uint32_t in = V16_BITS(V16_EQ(V16_OR(V16_LOAD(hay + i), V16_SET1(p->low)), V16_SET1(p->byte)));
                if (!in) { i += 15; continue; }
                i += (size_t)__builtin_ctz(in);
            } else if ((hay[i] | p->low) != p->byte) continue;
            const size_t s2 = NAME(parts_back)(p, hay, i, last), z2 = s2 < s ? NAME(parts_on)(p, p->key, hay, i, end, NULL, NULL) : RX_NONE;
            if (z2 != RX_NONE) { s = s2; z = z2; }
        }
        if (groups) {
            size_t begin[PART_STEPS + 1];
            rx_span *const g = groups + n * ngroups;
            NAME(parts_on)(p, 0, hay, s, end, begin, NULL);
            part_groups(p, q->ngroups, begin, s, z, g, ngroups);
        }
        m[n++] = (rx_match){s, z, 0};
        last = z;
        if (starts) first = z < end && (hay[z] >= 0x80 || set_has(p->v[p->key].run.set, hay[z]));
    }
    return n;
}

static __attribute__((noinline)) size_t NAME(parts)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups)
{
    return q->parts->starts ? NAME(parts_by)(q, hay, at, end, m, cap, groups, ngroups, true) : NAME(parts_by)(q, hay, at, end, m, cap, groups, ngroups, false);
}

/* ---- BATCH_LINES ---------------------------------------------------------------------------- */

/* Whether the key can be at i; and the same for all bytes from q on, by the top bit of each. */
static ALWAYS bool NAME(line_key)(const rx_batch_lines *restrict p, const uint8_t *restrict hay, size_t i, int mode)
{
    if (mode == LINES_KEY) return (hay[i] | p->low) == p->key;
    if (mode == LINES_END) return hay[i] == '\n' && i && (hay[i - 1] < 0x80 ? set_has(p->first, hay[i - 1]) : p->high);
    return (!i || hay[i - 1] == '\n') && (hay[i] < 0x80 ? set_has(p->first, hay[i]) : p->high);
}
static ALWAYS V NAME(line_keys)(const rx_batch_lines *restrict p, const uint8_t *restrict q, int mode)
{
    static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
    if (mode == LINES_KEY) return EQ(OR(LOAD(q), SET1(p->low)), SET1(p->key));
    const V a = LOAD(q - 1), b = LOAD(q), end = mode == LINES_END ? b : a, by = mode == LINES_END ? a : b;
    const V out = NAME(outside)(by, HALVES(p->first), HALVES(bit), SET1(p->high ? 0x80 : 0));
    return AND(EQ(end, SET1('\n')), EQ(out, SET1(0)));
}
/* The next places from *at on that can be the key, as bits from there; 0: there are none. */
static ALWAYS uint64_t NAME(next_lines)(const rx_batch_lines *restrict p, const uint8_t *restrict hay, size_t *restrict at, size_t end, int mode, uint32_t *restrict wait, size_t *restrict known)
{
    size_t i = *at;
    uint32_t idle = 0;
    while (i < end) {
        if (RX_LIKELY(i && end - i >= 128)) {
            NAME(block) x, y;
            for (size_t k = 0; k < 64 / W; k++) { x.v[k] = NAME(line_keys)(p, hay + i + k * W, mode); y.v[k] = NAME(line_keys)(p, hay + i + 64 + k * W, mode); }
            V any = OR(x.v[0], y.v[0]);
            for (size_t k = 1; k < 64 / W; k++) any = OR(any, OR(x.v[k], y.v[k]));
            if (!BITS(any)) {
                i += 128;
                if (mode != LINES_KEY && p->musts && ++idle >= *wait) {      /* none for a while: perhaps there is none for long */
                    const size_t to = next_line_with(p, hay, i, end, known);
                    if (to == RX_NONE) break;
                    *wait = to - i >= 1024 ? 1 : *wait < 1024 ? 2 * *wait : 1024;
                    idle = 0;
                    i = to;
                }
                continue;
            }
            uint64_t e = NAME(bits)(x);
            if (!e) { i += 64; e = NAME(bits)(y); }
            *at = i;
            return e;
        }
        uint64_t e = 0;
        for (size_t k = 0; k < 64 && k < end - i; k++) e |= (uint64_t)NAME(line_key)(p, hay, i + k, mode) << k;
        if (e) { *at = i; return e; }
        i += 64;
    }
    *at = end;
    return 0;
}
static ALWAYS bool NAME(line_ends)(const uint8_t *restrict hay, size_t at, size_t len) { return at == len || hay[at] == '\n'; }
/* A way from k on, its steps from i on: where the match ends, or RX_NONE. *cut: that is not certain, as there is more text than it was to look at. */
static ALWAYS size_t NAME(line_way)(const rx_batch_lines *restrict p, const rx_batch_parts *restrict w, uint32_t i, const uint8_t *restrict hay, size_t k, size_t end, size_t len, size_t *restrict far, bool *restrict cut)
{
    const size_t to = end - k > rx_long_line ? k + rx_long_line : end;
    const size_t z = NAME(parts_on)(w, i, hay, k, to, NULL, far);
    if (RX_UNLIKELY(to < end) && ((z != RX_NONE && z > *far ? z : *far) + p->slack >= to)) { *cut = true; return RX_NONE; }
    return z != RX_NONE && p->to && !NAME(line_ends)(hay, z, len) ? RX_NONE : z;
}
static ALWAYS size_t NAME(lines_by)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups, size_t *restrict unsure, int mode)
{
    const rx_batch_lines *const restrict p = q->lines;
    const size_t begun = at;
    size_t n = 0, last = at, waste = 0, known = 0;
    uint32_t wait = rx_lines_idle, fails = 0;
    uint64_t e = 0;
    while (n < cap) {
        if (!e && !(e = NAME(next_lines)(p, hay, &at, end, mode, &wait, &known))) break;
        const size_t k = at + (size_t)__builtin_ctzll(e);
        e &= e - 1;
        if (!e) at += 64;
        if (k < last) continue;
        size_t s = k, z;
        uint32_t w = 0;
        if (mode == LINES_END) {
            s = NAME(run_start)(&p->run, hay, last, k);
            if (s == RX_NONE || s == k) continue;
            z = k;
            if (set_has(p->run.set, '\n')) {            /* on to the last line end that it has */
                z = NAME(run_end)(p->run.set, p->run.high, p->run.ranges, p->run.nranges, hay, k, end);
                if (z < end || !NAME(line_ends)(hay, z, len)) while (hay[--z] != '\n') {}
            }
        } else {
            if (mode == LINES_KEY) {
                while (s > last && hay[s - 1] < 0x80 && set_has(p->run.set, hay[s - 1])) s--;
                if (s > last && hay[s - 1] >= 0x80) { rx_batch_step rest = p->run; rest.min = 0; s = NAME(run_start)(&rest, hay, last, s); }
                if (s && hay[s - 1] != '\n') { while (s < k && hay[s] != '\n') s++; if (s == k) continue; s++; }
                if (s == k && p->run.min) continue;
            }
            size_t far = k;
            bool cut = false;
            z = NAME(line_way)(p, p->way[0], mode == LINES_KEY, hay, k, end, len, &far, &cut);
            if (z == RX_NONE && !cut && p->way[1]) z = NAME(line_way)(p, p->way[w = 1], 0, hay, k, end, len, &far, &cut);
            if (z == RX_NONE) {                         /* attempts can go far past the next line, over and over */
                waste += far - k;
                if (RX_UNLIKELY(cut || waste > 8 * (k - begun) + rx_long_line)) { *unsure = mode == LINES_KEY ? last : k; return n; }
                if (mode == LINES_FROM && p->musts && ++fails >= wait) {
                    const size_t to = next_line_with(p, hay, k + 1, end, &known);
                    if (to == RX_NONE) break;
                    wait = to - k >= 1024 ? 1 : wait < 1024 ? 2 * wait : 1024;
                    fails = 0;
                    if (to >= at + 64) { at = to; e = 0; }
                }
                continue;
            }
        }
        if (groups) {
            size_t begin[PART_STEPS + 1];
            if (mode == LINES_END) { begin[0] = s; begin[1] = z; }
            else NAME(parts_on)(p->way[w], 0, hay, s, end, begin, NULL);
            part_groups(p->way[w], q->ngroups, begin, s, z, groups + n * ngroups, ngroups);
        }
        m[n++] = (rx_match){s, z, 0};
        last = z;
    }
    if (mode == LINES_END && n < cap && end > last && NAME(line_ends)(hay, end, len)) {        /* the end of the text is one, too */
        const size_t s = NAME(run_start)(&p->run, hay, last, end);
        if (s != RX_NONE && s < end) {
            if (groups) part_groups(p->way[0], q->ngroups, (const size_t[2]){s, end}, s, end, groups + n * ngroups, ngroups);
            m[n++] = (rx_match){s, end, 0};
        }
    }
    return n;
}
static __attribute__((noinline)) size_t NAME(lines_from)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups, size_t *restrict unsure)
{
    return NAME(lines_by)(q, hay, at, end, len, m, cap, groups, ngroups, unsure, LINES_FROM);
}
static __attribute__((noinline)) size_t NAME(lines_key)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups, size_t *restrict unsure)
{
    return NAME(lines_by)(q, hay, at, end, len, m, cap, groups, ngroups, unsure, LINES_KEY);
}
static __attribute__((noinline)) size_t NAME(lines_end)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups, size_t *restrict unsure)
{
    return NAME(lines_by)(q, hay, at, end, len, m, cap, groups, ngroups, unsure, LINES_END);
}
/* ^.*error.*$ */
static __attribute__((noinline)) size_t NAME(lines_word)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups)
{
    const rx_batch_lines *const restrict p = q->lines;
    const rx_batch_step *const v = &p->run;
    size_t n = 0, last = at;
    while (n < cap && at < end) {
        size_t z;
        const size_t k = NAME(seek)(p->words, hay, at, end), s = k == RX_NONE ? RX_NONE : NAME(run_start)(v, hay, last, k);
        if (s == RX_NONE) break;
        if (p->from && s && hay[s - 1] != '\n') {       /* nor from any other word in this line */
            at = next_byte(hay, k, end, '\n');
            if (at == RX_NONE) break;
            continue;
        }
        uint32_t w = 0;
        while (w < p->words->n && !(p->words->len[w] <= end - k && one_word(p->words, w, hay + k))) w++;
        z = NAME(run_end)(v->set, v->high, v->ranges, v->nranges, hay, k + p->words->len[w], end);
        if (p->to && !NAME(line_ends)(hay, z, len)) { at = z - k > p->words->max ? z - p->words->max + 1 : k + 1; continue; }     /* a word that ends before z leads there again */
        if (groups && ngroups) part_groups(NULL, 0, NULL, s, z, groups + n * ngroups, ngroups);
        m[n++] = (rx_match){s, z, 0};
        at = last = z;
    }
    return n;
}
static size_t NAME(lines)(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, size_t len, rx_match *restrict m, size_t cap, rx_span *restrict groups, size_t ngroups, size_t *restrict unsure)
{
    switch (q->lines->mode) {
    case LINES_FROM: return NAME(lines_from)(q, hay, at, end, len, m, cap, groups, ngroups, unsure);
    case LINES_KEY:  return NAME(lines_key)(q, hay, at, end, len, m, cap, groups, ngroups, unsure);
    case LINES_END:  return NAME(lines_end)(q, hay, at, end, len, m, cap, groups, ngroups, unsure);
    default:         return NAME(lines_word)(q, hay, at, end, len, m, cap, groups, ngroups);
    }
}

static size_t NAME(batch)(const rx_batch *q, const uint8_t *hay, size_t at, size_t end, size_t len, rx_match *m, size_t cap, size_t want, size_t *mid, size_t *unsure, bool *wider)
{
    switch (q->kind) {
    case BATCH_RUN: case BATCH_WORD:
#define RUNS(mode) case mode: return q->high ? NAME(runs)(q, hay, at, end, m, cap, want, wider, mode, true) : NAME(runs)(q, hay, at, end, m, cap, want, wider, mode, false)
        switch (q->mode) { RUNS(MODE_ALL); RUNS(MODE_FIRST); RUNS(MODE_ANY); RUNS(MODE_LONG); default: RUNS(MODE_AFTER); }
#undef RUNS
    case BATCH_BETWEEN:
        return q->min || q->high >= HIGH_WORD ? NAME(between)(q, hay, at, end, m, cap, want, true) : NAME(between)(q, hay, at, end, m, cap, want, false);
    case BATCH_PHRASE: return NAME(phrases)(q, hay, at, end, len, m, cap, want, unsure, mid);
    case BATCH_WORDS: {
        const rx_batch_words *const l = q->words;
        const bool bound = l->before || l->after;
#define WORDS(single, odd, many) return bound ? NAME(words)(q, hay, at, end, len, m, cap, want, unsure, NULL, NULL, 0, single, odd, true, false, false, false, many) : NAME(words)(q, hay, at, end, len, m, cap, want, unsure, NULL, NULL, 0, single, odd, false, false, false, false, many)
        if (l->n == 1 && l->min > 1) { if (l->odd) WORDS(true, true, false); WORDS(true, false, false); }
        if (l->by) return NAME(many)(q, hay, at, end, len, m, cap, want, unsure, NULL, NULL, 0);
    if (l->odd) WORDS(false, true, false);
    WORDS(false, false, false);
#undef WORDS
    }
    case BATCH_FIXED:
#if W == 32
        switch (q->fours ? q->nsets * 2 + q->fours : 0) {
        case 3: return NAME(fixed)(q, hay, at, end, len, m, cap, want, unsure, 1, 1);
        case 4: return NAME(fixed)(q, hay, at, end, len, m, cap, want, unsure, 1, 2);
        case 5: return NAME(fixed)(q, hay, at, end, len, m, cap, want, unsure, 2, 1);
        case 6: return NAME(fixed)(q, hay, at, end, len, m, cap, want, unsure, 2, 2);
        }
#endif
        return NAME(fixed)(q, hay, at, end, len, m, cap, want, unsure, 0, 0);
#define PAIR(bound) return q->high ? NAME(pair)(q, hay, at, end, len, m, cap, want, mid, true, bound) : NAME(pair)(q, hay, at, end, len, m, cap, want, mid, false, bound)
    default:
        if (q->before) PAIR(true);
        PAIR(false);
#undef PAIR
    }
}
#undef BLOCK
#undef WITH_HIGH
#undef NAME
#undef W
#undef V
#undef LOAD
#undef STORE
#undef SET1
#undef EQ
#undef OR
#undef AND
#undef XOR
#undef SUBS
#undef BITS
#undef HALVES
#undef SHUFFLE
#undef HIGH
#undef BEFORE
