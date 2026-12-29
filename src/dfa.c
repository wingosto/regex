/* The lazy DFA: determinizes the NFA as the haystack demands, and caches what it finds.
 *
 * A state is the ordered list of NFA states reached by the last byte, *before* following epsilons,
 * plus what the lookaround assertions need to know about that byte (its CTX_ bits). Epsilons are
 * followed when the next byte is known: by then both neighbours of the position are, so every
 * assertion is decided on the spot. The price is that matches show up one byte late: a state marked
 * MATCH says a match ended just before the byte that led into it. The end of the text is one more
 * symbol, class number nclasses, so that the last position is seen too.
 *
 * Unicode word boundaries need whole codepoints. Where the next state depends on one, the table says ID_WIDE, and wide_fwd()
 * or wide_rev() looks at the text itself; those have more columns for such states, for bytes of characters that are part of a word
 * and those that are not. Without `wide`, all non-ASCII bytes are quit bytes then: meeting one makes the DFA give up, and the
 * caller falls back to the Pike VM. It also gives up when the cache keeps filling without the search getting anywhere. */
#include "rx_int.h"
#if RX_WITH_LAZY_DFA || RX_WITH_FULL_DFA

#define NIL         UINT32_MAX
enum { MIN_STATES = 16, FIRST_POOL = 128, RUNS = 32, RUN_AFTER = 64 };

/* The NFA list is pool[off..off + n], and after it come the np patterns that match. */
typedef struct {
    uint32_t off, n, np, chain, hash;
    int32_t  worth;                     /* of skipping: see skipped(). Of states without that: how often they were stayed in, see stay() */
    uint8_t  ctx, exit[3];              /* the bytes that lead out of it, */
    uint8_t  asked;                     /* whether it is one to skip in: ASKED, or TIRED: it was, but that did not pay */
    bool     skip, high;                /* high: also all bytes that are not ASCII */
    uint8_t  run;                       /* n: runs[n - 1] is for it */
} dstate;
_Static_assert(sizeof(dstate) == 32, "searches look these up for every match");
typedef struct { size_t trans, st, pool, hash, stack, sets, side; } room;     /* bytes there are for each */

struct rx_dfa {
    uint32_t *trans;
    const rx_nfa *nfa;
    const uint8_t *cls, *rep;           /* as in rx_nfa, which they usually belong to */
    uint32_t  shift, eoi;
    bool      all, tag_start;
    dstate   *st;
    uint32_t  nst, cap_st, max_st;      /* cap: that there is room for now. It grows up to max, then the cache is cleared */
    uint32_t *pool;                     /* the states' NFA lists */
    size_t    npool, cap_pool, max_pool;
    uint32_t *hash, hash_mask;
    uint32_t  start_cache[2][CTX_ALL];        /* unanchored forward starts, and anchored ones */
    rx_luck   luck;                     /* of rx_dfa_hop */
    size_t    rested;                   /* how much text searches had before them since a state got TIRED, only counting long ones; */
    uint32_t  rests;                    /* and how often such have been given another chance */
    rx_sparse seen, next;
    uint32_t *stack, *pids;
    uint32_t  clears, min_clears, min_bytes;
    size_t    mark, bytes;              /* where this search last cleared; bytes before `mark` */
    size_t    why_at;
    uint32_t  why;
    bool      quits, quit[256];         /* quits: any at all */
    uint8_t   special;                  /* what a search has to see to first: SPECIAL_... */
    bool      wide;                     /* there are Unicode word assertions, to be decided everywhere */
    uint8_t   mask;                     /* the CTX_ bits that matter */
    uint32_t  first_high;               /* class: this and all after it are not ASCII, if wide */
    uint32_t *side;                     /* for ID_WIDE: [side_of[state] + 3 * (class - first_high) + kind] */
    size_t    nside, max_side;
    uint32_t *side_of, cap_side_of;     /* NIL: it has no row there */
    bool      borrows;                  /* seen, next, stack and pids are another's */
    uint32_t  lo, hi;                   /* the patterns it is for: lo to hi - 1 */
    uint8_t   own_cls[256], own_rep[256];
    room      room;
    /* For match states that lead to themselves, as in \w+: the ASCII bytes for that. Bit h of [l] is for byte 16 * h + l. */
    uint32_t  nruns, wants_run;         /* wants_run: a state */
    uint8_t   runs[RUNS][16];
    /* What the patterns can start with: starts[first_at[class]..+ first_n[class]] are the states that come after such a byte */
    uint8_t   use_starts;               /* STARTS_... */
    uint32_t *starts, *first_at, *first_n;      /* the last two are part of one allocation */
    size_t    nstarts, cap_starts;
};
enum { SPECIAL_WIDE = 1, SPECIAL_RUN = 2, SPECIAL_TIRED = 4, LONG_TEXT = 4096 };      /* the same as `wide`; wants_run is to be made; some state is TIRED */
enum { ASKED = 1, TIRED };
enum { STARTS_ASK, STARTS_YES, STARTS_NO };

static uint32_t shift_for(uint32_t ncls) { uint32_t s = 0; while ((1u << s) < ncls + 1) s++; return s; }

size_t rx_dfa_min_budget(const rx_nfa *nfa)
{
    size_t rows = MIN_STATES * (sizeof(uint32_t) << shift_for(nfa->nclasses)), pool = MIN_STATES * ((size_t)nfa->n + nfa->npat) * sizeof(uint32_t);
    return 2 * (rows > pool ? rows : pool);
}

/* Quit bytes that were given need a class of their own; and wide_fwd() needs ASCII, continuation bytes and the others apart. */
static void classify(rx_dfa *d, const bool *quit)
{
    const rx_nfa *nfa = d->nfa;
    const bool wordu = (nfa->looks & LOOKS_WORD_U) != 0 && !d->wide;
    d->special = d->wide ? SPECIAL_WIDE : 0;
    d->mask = nfa->ctx_mask | (d->wide ? CTX_WORD_U | CTX_BAD : 0);
    d->cls = nfa->cls;
    d->rep = nfa->rep;
    d->eoi = nfa->nclasses;
    for (uint32_t b = 0; b < 256; b++) d->quits |= d->quit[b] = (quit && quit[b]) || (wordu && b >= 0x80);
    if (!quit && !d->wide) return;
    uint32_t ids[3 * 257], n = 0;                       /* [256]: the quit class */
    memset(ids, 0xFF, sizeof ids);
    for (uint32_t b = 0; b < 256; b++) {
        const uint32_t part = !d->wide || b < 0x80 ? 0 : b < 0xC0 ? 1 : 2;
        uint32_t *id = &ids[257 * part + (d->quit[b] ? 256 : nfa->cls[b])];
        if (b == 0x80) d->first_high = n;
        if (*id == NIL) { d->own_rep[n] = (uint8_t)b; *id = n++; }
        d->own_cls[b] = (uint8_t)*id;
    }
    d->cls = d->own_cls;
    d->rep = d->own_rep;
    d->eoi = n;
}

/* The rest of making one: an empty cache. most: what one state can take of the pool. */
static rx_dfa *set_up(rx_dfa *d, size_t budget, size_t most)
{
    d->shift = shift_for(d->eoi);
    size_t max = budget / 2 / (sizeof(uint32_t) << d->shift), lim = OFFSET_MASK >> d->shift;
    d->max_st = (uint32_t)(max < MIN_STATES ? MIN_STATES : max > lim ? lim : max);
    d->max_pool = budget / 2 / sizeof(uint32_t);
    d->max_side = budget / 2 / sizeof(uint32_t);
    if (d->max_pool < MIN_STATES * most) d->max_pool = MIN_STATES * most;
    const uint32_t first = d->max_st < MIN_STATES ? d->max_st : MIN_STATES;
    d->trans = rx_fit(d->trans, &d->room.trans, ((size_t)first << d->shift) * sizeof *d->trans);
    d->st = rx_fit(d->st, &d->room.st, first * sizeof *d->st);
    d->pool = rx_fit(d->pool, &d->room.pool, FIRST_POOL * sizeof *d->pool);
    /* a cache that has been used before may have room for more */
    size_t cap = d->room.trans / sizeof *d->trans >> d->shift;
    if (cap > d->room.st / sizeof *d->st) cap = d->room.st / sizeof *d->st;
    d->cap_st = cap < d->max_st ? (uint32_t)cap : d->max_st;
    d->cap_pool = d->room.pool / sizeof *d->pool;
    if (d->cap_pool > d->max_pool) d->cap_pool = d->max_pool;
    uint32_t buckets = 16;
    while (buckets < d->cap_st) buckets *= 2;
    d->hash_mask = buckets - 1;
    d->hash = rx_fit(d->hash, &d->room.hash, buckets * sizeof *d->hash);
    if (!d->trans || !d->st || !d->pool || !d->hash) { rx_dfa_free(d); return NULL; }
    memset(d->hash, 0xFF, buckets * sizeof *d->hash);
    memset(d->start_cache, 0xFF, sizeof d->start_cache);
    return d;
}

/* The byte classes that some of the patterns need, which can be far fewer. Returns how many NFA states those have. */
static uint32_t classify_part(rx_dfa *d)
{
    const rx_nfa *const nfa = d->nfa;
    bool cut[257] = {false};                            /* a class begins here */
    rx_sparse *const seen = &d->seen;
    seen->n = 0;
    for (uint32_t p = d->lo; p < d->hi; p++) rx_sparse_add(seen, nfa->pat_start[p]);
    for (uint32_t i = 0; i < seen->n; i++) {            /* grows as it goes */
        const rx_nstate *const s = &nfa->st[seen->dense[i]];
        switch (s->kind) {
        case RX_N_RANGE: cut[s->lo] = cut[s->hi + 1] = true; rx_sparse_add(seen, s->next); break;
        case RX_N_SPARSE:
            for (const rx_trans *t = nfa->trans + s->next, *e = t + s->arg; t < e; t++) { cut[t->lo] = cut[t->hi + 1] = true; rx_sparse_add(seen, t->next); }
            break;
        case RX_N_LOOK: case RX_N_CAP: rx_sparse_add(seen, s->next); break;
        case RX_N_BIN: rx_sparse_add(seen, s->next); rx_sparse_add(seen, s->arg); break;
        case RX_N_UNION: for (uint32_t k = 0; k < s->arg; k++) rx_sparse_add(seen, nfa->alts[s->next + k]); break;
        default: break;
        }
    }
    uint32_t n = 0;
    for (uint32_t b = 0; b < 256; b++) {
        if (b == 0x80) d->first_high = n;
        if (!b || cut[b] || (d->wide && (b == 0x80 || b == 0xC0)) || ((nfa->ctx[b] ^ nfa->ctx[b - 1]) & nfa->ctx_mask) || d->quit[b] != d->quit[b - 1]) d->own_rep[n++] = (uint8_t)b;
        d->own_cls[b] = (uint8_t)(n - 1);
    }
    d->cls = d->own_cls;
    d->rep = d->own_rep;
    d->eoi = n;
    return seen->n + 2;                                 /* and the loop before them */
}

/* A DFA for the patterns lo to hi - 1 alone, of three or more. It has no work space of its own, but uses that of `whole`, which
 * has to stay as long; so only one of the two can be at work. */
rx_dfa *rx_dfa_part(const rx_dfa *whole, size_t budget, uint32_t lo, uint32_t hi)
{
    rx_dfa *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    const rx_nfa *const nfa = whole->nfa;
    *d = (rx_dfa){.nfa = nfa, .all = whole->all, .wide = whole->wide, .tag_start = whole->tag_start, .min_clears = RX_MIN_CLEARS, .min_bytes = RX_MIN_BYTES_PER_STATE,
                  .borrows = true, .stack = whole->stack, .seen = whole->seen, .next = whole->next, .pids = whole->pids, .lo = lo, .hi = hi};
    classify(d, NULL);
    const size_t n = classify_part(d) + (size_t)(hi - lo);
    return set_up(d, budget, n);
}

rx_dfa *rx_dfa_new(rx_dfa *old, const rx_nfa *nfa, size_t budget, bool all, bool tag_start, const bool *quit, bool wide)
{
    rx_dfa *d = old ? old : calloc(1, sizeof *d);
    if (!d) return NULL;
    free(d->starts);
    free(d->first_at);
    free(d->side_of);
    *d = (rx_dfa){.nfa = nfa, .all = all, .wide = wide && (nfa->looks & LOOKS_WORD_U), .side = d->side, .tag_start = tag_start, .min_clears = RX_MIN_CLEARS, .min_bytes = RX_MIN_BYTES_PER_STATE, .hi = nfa->npat,
                  .trans = d->trans, .st = d->st, .pool = d->pool, .hash = d->hash, .stack = d->stack, .seen.dense = d->seen.dense, .room = d->room};
    classify(d, quit);
    const size_t sets = (4 * (size_t)nfa->n + nfa->npat) * sizeof(uint32_t);
    d->stack = rx_fit(d->stack, &d->room.stack, ((size_t)nfa->nalts + nfa->n + 1) * sizeof *d->stack);
    d->seen.dense = rx_fit(d->seen.dense, &d->room.sets, sets);
    if (!d->stack || !d->seen.dense) { rx_dfa_free(d); return NULL; }
    memset(d->seen.dense, 0, sets);                     /* sparse sets read what they never wrote */
    d->seen.sparse = d->seen.dense + nfa->n;
    d->next.dense = d->seen.dense + 2 * (size_t)nfa->n;
    d->next.sparse = d->seen.dense + 3 * (size_t)nfa->n;
    d->pids = d->seen.dense + 4 * (size_t)nfa->n;
    return set_up(d, budget, (size_t)nfa->n + nfa->npat);
}

void rx_dfa_free(rx_dfa *d)
{
    if (!d) return;
    free(d->trans); free(d->st); free(d->pool); free(d->hash); free(d->side); free(d->side_of); free(d->starts); free(d->first_at);
    if (!d->borrows) { free(d->stack); free(d->seen.dense); }
    free(d);
}

static void forget(rx_dfa *d)
{
    d->nst = 0;
    d->npool = d->nside = 0;
    d->nruns = 0;
    d->special &= (uint8_t)~(SPECIAL_RUN | SPECIAL_TIRED);
    if (d->cap_side_of) memset(d->side_of, 0xFF, d->cap_side_of * sizeof *d->side_of);
    memset(d->hash, 0xFF, ((size_t)d->hash_mask + 1) * sizeof *d->hash);
    memset(d->start_cache, 0xFF, sizeof d->start_cache);
}

static RX_COLD bool clear(rx_dfa *d, size_t at)
{
    size_t bytes = d->bytes + (at > d->mark ? at - d->mark : d->mark - at);
    bool ok = ++d->clears < d->min_clears || bytes >= (size_t)d->nst * d->min_bytes;
    RX_TRACE("lazy DFA: cache of %u states cleared for the %u. time, %zu bytes further%s", d->nst, d->clears, bytes, ok ? "" : "; giving up");
    d->bytes = 0;
    d->mark = at;
    forget(d);
    return ok;
}

/* Makes room for one more state, and for n more of the pool; false if there is no memory for that, and all stays as it is. This
 * moves the table, so whoever holds on to d->trans has to look again after anything that can add a state. */
static RX_COLD bool grow(rx_dfa *d, size_t n)
{
    if (d->nst == d->cap_st) {
        const uint32_t cap = d->cap_st < d->max_st / 2 ? 2 * d->cap_st : d->max_st;
        const size_t trans = ((size_t)cap << d->shift) * sizeof *d->trans, st = cap * sizeof *d->st;
        uint32_t buckets = d->hash_mask + 1;
        while (buckets < cap) buckets *= 2;
        void *p = trans > d->room.trans ? realloc(d->trans, trans) : d->trans;
        if (!p) return false;
        d->trans = p;
        if (trans > d->room.trans) d->room.trans = trans;
        if (!(p = st > d->room.st ? realloc(d->st, st) : d->st)) return false;
        d->st = p;
        if (st > d->room.st) d->room.st = st;
        if (buckets > d->hash_mask + 1) {
            if (buckets * sizeof *d->hash > d->room.hash) {
                if (!(p = malloc(buckets * sizeof *d->hash))) return false;
                free(d->hash);
                d->hash = p;
                d->room.hash = buckets * sizeof *d->hash;
            }
            d->hash_mask = buckets - 1;
            memset(d->hash, 0xFF, buckets * sizeof *d->hash);
            for (uint32_t i = 0; i < d->nst; i++) {
                uint32_t *const slot = &d->hash[d->st[i].hash & d->hash_mask];
                d->st[i].chain = *slot;
                *slot = i;
            }
        }
        d->cap_st = cap;
    }
    if (n > d->cap_pool - d->npool) {
        size_t cap = d->cap_pool;
        while (n > cap - d->npool) cap = cap < d->max_pool / 2 ? 2 * cap : d->max_pool;
        if (cap * sizeof *d->pool > d->room.pool) {
            uint32_t *const p = realloc(d->pool, cap * sizeof *p);
            if (!p) return false;
            d->pool = p;
            d->room.pool = cap * sizeof *p;
        }
        d->cap_pool = cap;
    }
    return true;
}

/* The state for the NFA list in d->next and the np matches in d->pids. May clear the cache, which invalidates every other id. */
static uint32_t intern(rx_dfa *d, uint32_t ctx, uint32_t np, size_t at)
{
    const uint32_t *list = d->next.dense;
    const uint32_t n = d->next.n;
    if (!n && !np) return ID_DEAD;
    uint32_t h = (2166136261u ^ ctx) * 16777619u ^ np;
    for (uint32_t i = 0; i < n; i++) h = (h * 16777619u ^ list[i]) + (h >> 15);
    for (uint32_t i = 0; i < np; i++) h = (h * 16777619u ^ d->pids[i]) + (h >> 15);
    h ^= h >> 16;
    uint32_t tags = (np ? TAG_MATCH : 0)
                  | (d->tag_start && !np && n == 1 && list[0] == d->nfa->start_unanchored ? TAG_START : 0);     /* and TAG_SKIP */
    for (uint32_t i = d->hash[h & d->hash_mask]; i != NIL; i = d->st[i].chain) {
        const dstate *s = &d->st[i];
        if (s->n == n && s->ctx == ctx && s->np == np && memcmp(d->pool + s->off, list, n * sizeof *list) == 0
            && memcmp(d->pool + s->off + n, d->pids, np * sizeof *list) == 0)
            return i << d->shift | tags | (s->skip ? TAG_SKIP : 0);
    }
    const size_t more = (size_t)n + np;
    if (d->nst == d->max_st || more > d->max_pool - d->npool)
        if (!clear(d, at)) return ID_GAVE_UP;
    if (RX_UNLIKELY(d->nst == d->cap_st || more > d->cap_pool - d->npool) && !grow(d, more))        /* go on with what there is */
        if (!clear(d, at) || more > d->cap_pool) return ID_GAVE_UP;
    uint32_t i = d->nst++;
    d->st[i] = (dstate){.off = (uint32_t)d->npool, .n = n, .np = np, .chain = d->hash[h & d->hash_mask], .hash = h, .ctx = (uint8_t)ctx};
    d->hash[h & d->hash_mask] = i;
    memcpy(d->pool + d->npool, list, n * sizeof *list);
    memcpy(d->pool + d->npool + n, d->pids, np * sizeof *list);
    d->npool += more;
    uint32_t *row = d->trans + ((size_t)i << d->shift);
    for (uint32_t k = 0; k <= d->eoi; k++) row[k] = ID_UNKNOWN;
    return i << d->shift | tags;
}

/* Every state but those of anchored searches ends with the loop that makes a match possible anywhere, and following that means to go
 * through the starts of all patterns. What comes of it only depends on the byte, unless there are assertions; so it is
 * worked out once for each class. */
static bool walk_starts(rx_dfa *d, int b, bool *plain)          /* b: a byte, or -1. Leaves what that leads to in d->next. False: it did not finish */
{
    const rx_nfa *const nfa = d->nfa;
    uint32_t *const stack = d->stack;
    size_t sp = 0;
    d->seen.n = d->next.n = 0;
    *plain = true;
    stack[sp++] = nfa->start_unanchored;
    while (sp) {
        const uint32_t sid = stack[--sp];
        if (!rx_sparse_add(&d->seen, sid)) continue;
        const rx_nstate *const s = &nfa->st[sid];
        switch (s->kind) {
        case RX_N_RANGE: if (b >= s->lo && b <= s->hi) rx_sparse_add(&d->next, s->next); break;
        case RX_N_SPARSE:
            for (const rx_trans *t = nfa->trans + s->next, *e = t + s->arg; b >= 0 && t < e; t++) if (b >= t->lo && b <= t->hi) { rx_sparse_add(&d->next, t->next); break; }
            break;
        case RX_N_CAP: stack[sp++] = s->next; break;
        case RX_N_BIN: stack[sp++] = s->arg; stack[sp++] = s->next; break;
        case RX_N_UNION:
            if (sid == nfa->start && d->borrows) for (uint32_t i = d->hi; i-- > d->lo;) stack[sp++] = nfa->pat_start[i];
            else for (uint32_t i = s->arg; i-- > 0;) stack[sp++] = nfa->alts[s->next + i];
            break;
        case RX_N_LOOK: case RX_N_MATCH: *plain = false; return false;
        default: break;
        }
    }
    return true;
}
enum { STARTS_WORTH = 8 };          /* NFA states */
static RX_COLD void ask_starts(rx_dfa *d)
{
    bool plain;
    d->use_starts = STARTS_NO;
    if (!walk_starts(d, -1, &plain) || d->seen.n < STARTS_WORTH) return;
    if (!(d->first_at = malloc(2 * ((size_t)d->eoi + 1) * sizeof *d->first_at))) return;
    d->first_n = d->first_at + d->eoi + 1;
    memset(d->first_n, 0xFF, ((size_t)d->eoi + 1) * sizeof *d->first_n);
    d->use_starts = STARTS_YES;
}
static bool know_starts(rx_dfa *d, uint32_t cls)
{
    if (RX_LIKELY(d->first_n[cls] != NIL)) return true;
    bool plain;
    walk_starts(d, d->rep[cls], &plain);
    if (d->next.n > d->cap_starts - d->nstarts) {
        const size_t cap = 2 * (d->cap_starts + d->next.n);
        uint32_t *const p = cap <= d->max_pool ? realloc(d->starts, cap * sizeof *p) : NULL;
        if (!p) return false;
        d->starts = p;
        d->cap_starts = cap;
    }
    d->first_at[cls] = (uint32_t)d->nstarts;
    d->first_n[cls] = d->next.n;
    if (d->next.n) memcpy(d->starts + d->nstarts, d->next.dense, d->next.n * sizeof *d->starts);      /* else starts can be NULL */
    d->nstarts += d->next.n;
    return true;
}

/* Whether anything reached from the list in d->next depends on a Unicode word assertion. */
static bool minds(rx_dfa *d)
{
    const rx_nfa *const nfa = d->nfa;
    uint32_t *const stack = d->stack;
    size_t sp = 0;
    d->seen.n = 0;
    for (uint32_t k = 0; k < d->next.n; k++) {
        stack[sp++] = d->next.dense[k];
        while (sp) {
            const uint32_t sid = stack[--sp];
            if (!rx_sparse_add(&d->seen, sid)) continue;
            const rx_nstate *const s = &nfa->st[sid];
            switch (s->kind) {
            case RX_N_LOOK: if (s->look >= RX_L_WORD_U) return true; stack[sp++] = s->next; break;
            case RX_N_CAP: stack[sp++] = s->next; break;
            case RX_N_BIN: stack[sp++] = s->arg; stack[sp++] = s->next; break;
            case RX_N_UNION: for (uint32_t i = 0; i < s->arg; i++) stack[sp++] = nfa->alts[s->next + i]; break;
            default: break;
            }
        }
    }
    return false;
}

/* Works out the transition from id on a class, and caches it. kind: for bytes that are not ASCII, if d->wide, what is known of the
 * character: KIND_ANY, that is nothing; or KIND_BAD, KIND_WORD or KIND_OTHER, for one that starts at a lead byte or ends at a
 * continuation byte. (Between two bytes of a character there is nothing valid on either side.) */
enum { KIND_BAD, KIND_WORD, KIND_OTHER, KIND_ANY };
static __attribute__((noinline)) uint32_t step_as(rx_dfa *d, uint32_t id, uint32_t cls, uint32_t kind, size_t at)
{
    const rx_nfa *nfa = d->nfa;
    const uint32_t off = id & OFFSET_MASK;
    const dstate cur = d->st[off >> d->shift];
    const bool eoi = cls == d->eoi;
    const uint8_t b = eoi ? 0 : d->rep[cls];
    if (!eoi && d->quit[b]) return d->trans[off + cls] = ID_GAVE_UP;
    const bool high = d->wide && !eoi && b >= 0x80;
    uint32_t bctx = eoi ? CTX_EDGE : nfa->ctx[b], ctx = eoi ? 0 : bctx & nfa->ctx_mask;     /* what the byte is here, and to what comes next */
    if (high) {
        static const uint8_t as[] = {CTX_BAD, CTX_WORD_U, 0, CTX_BAD};
        const bool outer = (b < 0xC0) == nfa->reverse;      /* whether the character's end is here, or after the byte */
        bctx |= outer ? as[kind] : CTX_BAD;
        ctx |= outer ? CTX_BAD : as[kind];
    }
    const uint32_t before = nfa->reverse ? bctx : cur.ctx, after = nfa->reverse ? cur.ctx : bctx;

    bool asked = false;                         /* a Unicode word assertion */
    uint32_t np = 0, *stack = d->stack;
    size_t sp = 0;
    uint32_t n = cur.n;
    bool starts = false;                        /* they are left for the end */
    if (n && d->pool[cur.off + n - 1] == nfa->start_unanchored) {
        if (RX_UNLIKELY(d->use_starts == STARTS_ASK)) ask_starts(d);
        if (d->use_starts == STARTS_YES && (eoi || know_starts(d, cls))) { n--; starts = !eoi; }
    }
    d->seen.n = d->next.n = 0;
    for (uint32_t k = 0; k < n; k++) {
        stack[sp++] = d->pool[cur.off + k];
        while (sp) {
            uint32_t sid = stack[--sp];
            while (rx_sparse_add(&d->seen, sid)) {
                const rx_nstate *s = &nfa->st[sid];
                switch (s->kind) {
                case RX_N_RANGE:
                    if (!eoi && b >= s->lo && b <= s->hi) rx_sparse_add(&d->next, s->next);
                    goto next;
                case RX_N_SPARSE:
                    if (!eoi)
                        for (const rx_trans *t = nfa->trans + s->next, *e = t + s->arg; t < e && t->lo <= b; t++)
                            if (b <= t->hi) { rx_sparse_add(&d->next, t->next); break; }
                    goto next;
                case RX_N_LOOK:
                    if (s->look >= RX_L_WORD_U) { asked = true; if (!rx_look_uni(s->look, before, after)) goto next; }
                    else if (!rx_look_ok(s->look, before, after)) goto next;
                    sid = s->next;
                    break;
                case RX_N_BIN:
                    stack[sp++] = s->arg;
                    sid = s->next;
                    break;
                case RX_N_UNION:
                    if (RX_UNLIKELY(sid == nfa->start) && d->borrows) {     /* where all patterns start, in order */
                        for (uint32_t i = d->hi; --i > d->lo;) stack[sp++] = nfa->pat_start[i];
                        sid = nfa->pat_start[d->lo];
                        break;
                    }
                    for (uint32_t i = s->arg; i-- > 1;) stack[sp++] = nfa->alts[s->next + i];
                    sid = nfa->alts[s->next];
                    break;
                case RX_N_CAP: sid = s->next; break;
                case RX_N_MATCH:
                    d->pids[np++] = s->arg;
                    if (!d->all) goto done;     /* everything after this has lower priority */
                    goto next;
                default: goto next;
                }
            }
        next:;
        }
    }
    if (starts && d->first_n[cls]) for (const uint32_t *p = d->starts + d->first_at[cls], *e = p + d->first_n[cls]; p < e; p++) rx_sparse_add(&d->next, *p);
done:;
    if (high) {
        const bool later = (kind != KIND_ANY || !asked) && minds(d);
        if (kind == KIND_ANY && (asked || later)) return d->trans[off + cls] = ID_WIDE;
        if (!later) ctx &= ~(uint32_t)(CTX_WORD_U | CTX_BAD);
    }
    uint32_t clears = d->clears;
    uint32_t to = intern(d, ctx, np, at);
    if (d->clears == clears) *(kind == KIND_ANY ? &d->trans[off + cls] : &d->side[d->side_of[off >> d->shift] + 3 * (cls - d->first_high) + kind]) = to;
    return to;
}
static uint32_t step(rx_dfa *d, uint32_t id, uint32_t cls, size_t at) { return step_as(d, id, cls, KIND_ANY, at); }

/* ---- characters that are not ASCII ----------------------------------------------------------- */

/* Gives a state a row in d->side. That may clear the cache, so this returns the state, or ID_GAVE_UP. */
static RX_COLD uint32_t add_side(rx_dfa *d, uint32_t id, size_t at)
{
    const size_t row = 3 * (size_t)(d->eoi - d->first_high);
    if (d->nside + row > d->room.side / sizeof *d->side) {
        size_t cap = 2 * d->room.side / sizeof *d->side;
        if (cap < MIN_STATES * row) cap = MIN_STATES * row;
        if (cap > d->max_side) cap = d->max_side;
        uint32_t *const p = d->nside + row <= cap ? realloc(d->side, cap * sizeof *p) : NULL;
        if (p) {
            d->side = p;
            d->room.side = cap * sizeof *p;
        } else {
            const dstate s = d->st[id >> d->shift];
            if (!d->nside) return ID_GAVE_UP;           /* a clear would not help */
            memcpy(d->next.dense, d->pool + s.off, s.n * sizeof *d->pool);
            memcpy(d->pids, d->pool + s.off + s.n, s.np * sizeof *d->pool);
            d->next.n = s.n;
            if (!clear(d, at) || (id = intern(d, s.ctx, s.np, at)) >= ID_DEAD) return ID_GAVE_UP;
            id &= OFFSET_MASK;
        }
    }
    if (d->cap_side_of < d->cap_st) {
        uint32_t *const p = realloc(d->side_of, d->cap_st * sizeof *p);
        if (!p) return ID_GAVE_UP;
        memset(p + d->cap_side_of, 0xFF, (d->cap_st - d->cap_side_of) * sizeof *p);
        d->side_of = p;
        d->cap_side_of = d->cap_st;
    }
    d->side_of[id >> d->shift] = (uint32_t)d->nside;
    for (size_t i = 0; i < row; i++) d->side[d->nside + i] = ID_UNKNOWN;
    d->nside += row;
    return id;
}
/* step(), when the kind is known. */
static inline uint32_t step_wide(rx_dfa *d, uint32_t id, uint32_t cls, uint32_t kind, size_t at)
{
    uint32_t to = d->trans[id + cls];
    if (RX_UNLIKELY(to == ID_UNKNOWN)) to = step(d, id, cls, at);
    if (to != ID_WIDE) return to;
    const uint32_t side = id >> d->shift < d->cap_side_of ? d->side_of[id >> d->shift] : NIL;
    if (RX_LIKELY(side != NIL)) {
        to = d->side[side + 3 * (cls - d->first_high) + kind];
        if (RX_LIKELY(to != ID_UNKNOWN)) return to;
    } else if ((id = add_side(d, id, at)) == ID_GAVE_UP) return id;
    return step_as(d, id, cls, kind, at);
}
static inline uint32_t kind_of(uint32_t ctx) { return ctx & CTX_BAD ? KIND_BAD : ctx ? KIND_WORD : KIND_OTHER; }

/* Goes on from id with the byte at *at, that led to ID_WIDE, and the rest of its character: until something but an ordinary state
 * comes of it, or `stop`. *at is then where to go on. */
static __attribute__((noinline)) uint32_t wide_fwd(rx_dfa *d, const uint8_t *hay, size_t len, size_t stop, uint32_t id, size_t *at)
{
    const size_t first = *at;
    size_t p = first, n = 0;
    uint32_t cp, kind;
    if (hay[p] >= 0xC0) kind = !(n = rx_utf8_decode(hay + p, len - p, &cp)) ? KIND_BAD : rx_uni_is_word(cp) ? KIND_WORD : KIND_OTHER;
    else kind = kind_of(rx_look_before(hay, p + 1));
    const size_t last = n ? first + n - 1 : first;
    do {
        id = step_wide(d, id, d->cls[hay[p]], p == first || p == last ? kind : KIND_BAD, p + 1);
        p++;
    } while (id < TAG_MIN && p <= last && p < stop);
    *at = p;
    return id;
}
/* The same backwards. *at is then the last byte that was looked at. */
static __attribute__((noinline)) uint32_t wide_rev(rx_dfa *d, const uint8_t *hay, size_t len, size_t stop, uint32_t id, size_t *at)
{
    const size_t last = *at;
    size_t p = last, first = last;
    uint32_t cp, kind;
    if (hay[p] >= 0xC0) kind = kind_of(rx_look_after(hay, len, p));
    else {
        const size_t limit = last > 3 ? last - 3 : 0;
        while (first > limit && (hay[first] & 0xC0) == 0x80) first--;
        const size_t n = rx_utf8_decode(hay + first, last + 1 - first, &cp);
        kind = !n ? KIND_BAD : rx_uni_is_word(cp) ? KIND_WORD : KIND_OTHER;
        if (n != last + 1 - first) first = last;
    }
    for (;; p--) {
        id = step_wide(d, id, d->cls[hay[p]], p == first || p == last ? kind : KIND_BAD, p);
        if (id >= TAG_MIN || p == first || p == stop) break;
    }
    *at = p;
    return id;
}
/* step() for the byte just past the end of a search, or before its start. */
static uint32_t step_past(rx_dfa *d, const uint8_t *hay, size_t len, uint32_t id, size_t at)
{
    const uint32_t to = step(d, id, d->cls[hay[at]], at);
    if (to != ID_WIDE) return to;
    return d->nfa->reverse ? wide_rev(d, hay, len, at, id, &at) : wide_fwd(d, hay, len, at + 1, id, &at);
}

static inline uint32_t ctx_before(const rx_dfa *d, const uint8_t *hay, size_t at, bool wide)
{
    if (RX_LIKELY(!d->nfa->looks_prefix)) return 0;
    if (!at) return CTX_EDGE & d->mask;
    const uint32_t b = hay[at - 1], ctx = d->nfa->ctx[b];
    return (wide && b >= 0x80 ? ctx | rx_look_before(hay, at) : ctx) & d->mask;
}
static inline uint32_t ctx_after(const rx_dfa *d, const uint8_t *hay, size_t len, size_t at, bool wide)
{
    if (RX_LIKELY(!d->nfa->looks_prefix)) return 0;
    if (at == len) return CTX_EDGE & d->mask;
    const uint32_t b = hay[at], ctx = d->nfa->ctx[b];
    return (wide && b >= 0x80 ? ctx | rx_look_after(hay, len, at) : ctx) & d->mask;
}

/* ---- skipping -------------------------------------------------------------------------------- */

static void tag_loops(rx_dfa *d, uint32_t off, bool skip)
{
    uint32_t *const row = d->trans + off;
    for (uint32_t c = 0; c < d->eoi; c++) if (row[c] < ID_DEAD && (row[c] & OFFSET_MASK) == off) row[c] = skip ? row[c] | TAG_SKIP : row[c] & ~TAG_SKIP;
}
/* States that lead to themselves on most bytes, as in "[^"]*", need not look at every one of them. When a state is
 * first seen to do that, this works out which bytes lead elsewhere. If they are few, or few and all that are not
 * ASCII, the state is tagged, and searches look for those with vectors. */
static RX_COLD uint32_t ask(rx_dfa *d, uint32_t id, size_t at)
{
    const uint32_t off = id & OFFSET_MASK, i = off >> d->shift;
    if (d->st[i].asked) return id;
    d->st[i].asked = ASKED;
    /* step() must not clear the cache here */
    if (d->nst + d->eoi > d->max_st || d->npool + (size_t)d->eoi * (d->nfa->n + d->nfa->npat) > d->max_pool) return id;
    const uint32_t clears = d->clears;          /* that leaves running out of memory */
    uint8_t out[3] = {0}, n = 0;
    bool high = false;
    for (uint32_t b = 0; b < 256 && !high; b++) {
        uint32_t to = d->trans[off + d->cls[b]];
        if (to == ID_UNKNOWN) to = step(d, id, d->cls[b], at);
        if (RX_UNLIKELY(d->clears != clears)) return ID_GAVE_UP;
        if (to < ID_DEAD && (to & OFFSET_MASK) == off) continue;
        if (n < 3 && b != ' ') out[n++] = (uint8_t)b;           /* a space is never far: not worth it */
        else if (b < 0x80) return id;
        else high = true;
    }
    if (high) while (n && out[n - 1] >= 0x80) n--;
    if (!n) { out[0] = high ? 0x80 : 0; n = 1; }        /* no byte at all: stopping at some does no harm */
    dstate *const s = &d->st[i];
    for (uint32_t k = 0; k < 3; k++) s->exit[k] = out[k < n ? k : 0];
    s->high = high;
    s->skip = true;
    tag_loops(d, off, true);
    return id | TAG_SKIP;
}

/* step() for searches. */
static __attribute__((noinline)) uint32_t explore(rx_dfa *d, uint32_t prev, uint32_t cls, size_t at)
{
    const uint32_t clears = d->clears, to = step(d, prev, cls, at);
    return to < ID_DEAD && (to & OFFSET_MASK) == prev && d->clears == clears ? ask(d, to, at) : to;
}

/* Keeps account of whether skipping pays; if it is only by a few bytes at a time, no more of it for now: see wake(). */
enum { SKIP_COST = 8, RESTS = 12 };         /* SKIP_COST: measured */
static inline void skipped(rx_dfa *d, uint32_t id, size_t n)
{
    dstate *const s = &d->st[(id & OFFSET_MASK) >> d->shift];
    s->worth += n > 1024 ? 1024 : (int32_t)n - SKIP_COST;
    if (s->worth > 4096) s->worth = 4096;
    if (RX_LIKELY(s->worth > -512) || !s->skip) return;
    s->skip = false;
    s->asked = TIRED;
    d->rested = 0;
    if (d->rests < RESTS) d->special |= SPECIAL_TIRED;
    tag_loops(d, id & OFFSET_MASK, false);
}
/* In short texts there is little to skip, but the next one can be long. So states get another chance there, each time after twice as much text. For the
 * beginning of a search in at least LONG_TEXT bytes. */
static RX_COLD void wake(rx_dfa *d)
{
    if ((d->rested += LONG_TEXT) < (size_t)LONG_TEXT << d->rests) return;
    d->special &= (uint8_t)~SPECIAL_TIRED;
    d->rests++;
    for (uint32_t i = 0; i < d->nst; i++) if (d->st[i].asked == TIRED) {
        d->st[i].asked = ASKED;
        d->st[i].skip = true;
        d->st[i].worth = 0;
        tag_loops(d, i << d->shift, true);
    }
}
/* Transitions from other states keep the tag when a state loses it, until they are taken. */
static RX_COLD void untag(rx_dfa *d, uint32_t id, uint32_t prev, uint8_t b)
{
    uint32_t *const t = &d->trans[prev + d->cls[b]];
    if (*t == id) *t &= ~TAG_SKIP;
}
/* Which of 16 bytes lead out of the state, as bits. Most exits are this near, and a call would cost more than the looking. */
static inline uint32_t exits16(const dstate *s, const uint8_t *p)
{
    const rx_v16 x = V16_LOAD(p), hit = V16_OR(V16_OR(V16_EQ(x, V16_SET1(s->exit[0])), V16_EQ(x, V16_SET1(s->exit[1]))), V16_EQ(x, V16_SET1(s->exit[2])));
    return V16_BITS(V16_OR(hit, s->high ? x : V16_SET1(0)));
}
/* Makes a run for the state that wants one. It has to know where all bytes lead for that, so this can move the table and even clear the
 * cache: it is for the beginning of a search. */
static RX_COLD void make_run(rx_dfa *d, size_t at)
{
    const uint32_t off = d->wants_run, id = off;
    d->special &= (uint8_t)~SPECIAL_RUN;
    if (d->nruns == RUNS || d->nst + d->eoi > d->max_st || d->npool + (size_t)d->eoi * (d->nfa->n + d->nfa->npat) > d->max_pool) return;
    const uint32_t clears = d->clears;
    uint8_t run[16] = {0};
    uint32_t n = 0;
    for (uint32_t b = 0; b < 0x80; b++) {
        uint32_t to = d->trans[off + d->cls[b]];
        if (to == ID_UNKNOWN) to = step(d, id, d->cls[b], at);
        if (RX_UNLIKELY(d->clears != clears)) return;
        if (to >= ID_DEAD || (to & OFFSET_MASK) != off) continue;
        run[b & 15] |= (uint8_t)(1u << (b >> 4));
        n++;
    }
    if (n < 2) return;
    memcpy(d->runs[d->nruns], run, sizeof run);
    d->st[off >> d->shift].run = (uint8_t)++d->nruns;
}
/* Match states tend to lead to themselves, as in \w+. Where such a one is left, or somewhere before. Words have few letters: a loop over them costs more for the wrong guess of where it ends. */
static inline size_t stay(rx_dfa *d, const uint8_t *hay, uint32_t id, size_t at, size_t stop)
{
    const uint32_t *const row = d->trans + (id & OFFSET_MASK);
    const uint8_t *const cls = d->cls;
    if (at == stop || row[cls[hay[at]]] != id) return at;           /* most others are left at once */
    dstate *const s = &d->st[(id & OFFSET_MASK) >> d->shift];
    if (RX_LIKELY(s->run && stop - at >= 16)) {
        const uint8_t *const run = d->runs[s->run - 1];
        do {
            const uint32_t out = rx_run_exits(run, hay + at);
            if (RX_LIKELY(out)) return at + (size_t)__builtin_ctz(out);
            at += 16;
        } while (stop - at >= 16);
    }
    while (at < stop && row[cls[hay[at]]] == id) at++;
    if (!s->run && ++s->worth == RUN_AFTER) { d->wants_run = id & OFFSET_MASK; d->special |= SPECIAL_RUN; }
    return at;
}
/* Where the state is left at the earliest, going forwards or backwards. It was entered from prev, by the byte just passed. */
static inline size_t skip(rx_dfa *d, const uint8_t *hay, uint32_t id, uint32_t prev, size_t at, size_t stop)
{
    const dstate *const s = &d->st[(id & OFFSET_MASK) >> d->shift];
    if (RX_UNLIKELY(!s->skip)) { untag(d, id, prev, hay[at - 1]); return at; }
    size_t to;
    const uint32_t near = stop - at >= 16 ? exits16(s, hay + at) : 0;
    if (RX_LIKELY(near)) to = at + (size_t)__builtin_ctz(near);
    else to = rx_skip_bytes(hay, stop - at >= 16 ? at + 16 : at, stop, s->exit, s->high);
    skipped(d, id, to - at);
    return to;
}
static inline size_t rskip(rx_dfa *d, const uint8_t *hay, uint32_t id, uint32_t prev, size_t at, size_t stop)
{
    const dstate *const s = &d->st[(id & OFFSET_MASK) >> d->shift];
    if (RX_UNLIKELY(!s->skip)) { untag(d, id, prev, hay[at]); return at; }
    size_t to;
    const uint32_t near = at - stop >= 16 ? exits16(s, hay + at - 16) : 0;
    if (RX_LIKELY(near)) to = at - 16 + (32 - (size_t)__builtin_clz(near));
    else to = rx_rskip_bytes(hay, stop, at - stop >= 16 ? at - 16 : at, s->exit, s->high);
    skipped(d, id, at - to);
    return to;
}

/* ---- searching ------------------------------------------------------------------------------- */

static inline uint32_t first_pid(const rx_dfa *d, uint32_t id)
{
    const dstate *s = &d->st[(id & OFFSET_MASK) >> d->shift];
    return d->pool[s->off + s->n];
}

static __attribute__((noinline)) uint32_t make_start(rx_dfa *d, uint32_t nfa_state, uint32_t ctx, uint32_t *slot, size_t at)
{
    d->next.dense[0] = nfa_state;
    d->next.n = 1;
    uint32_t id = intern(d, ctx, 0, at);
    if (slot && id != ID_GAVE_UP) *slot = id;
    return id;
}
/* ctx: what comes before. It only matters to assertions that are checked right there, so it is 0 if there are none. */
static inline uint32_t start_id(rx_dfa *d, uint32_t nfa_state, uint32_t ctx, size_t at)
{
    uint32_t *const slot = nfa_state == d->nfa->start_unanchored ? &d->start_cache[0][ctx] : nfa_state == d->nfa->start ? &d->start_cache[1][ctx] : NULL;
    if (RX_LIKELY(slot && *slot != NIL)) return *slot;
    return make_start(d, nfa_state, ctx, slot, at);
}

/* b: the byte at `at` that led to it, or -1 */
static RX_COLD int give_up(rx_dfa *d, int b, size_t at)
{
    d->why = b >= 0 && d->quit[b] ? RX_WHY_QUIT | (uint32_t)b : RX_WHY_CACHE;
    d->why_at = at;
    return DFA_GAVE_UP;
}

static inline void end_search(rx_dfa *d, size_t at) { d->bytes += at > d->mark ? at - d->mark : d->mark - at; }

/* The state without the way to matches that start later; the same one if a match has been found already. */
static uint32_t no_more_starts(rx_dfa *d, uint32_t id, size_t at)
{
    const dstate s = d->st[id >> d->shift];
    const uint32_t *const list = d->pool + s.off;
    if (!s.n || list[s.n - 1] != d->nfa->start_unanchored) return id;       /* it comes last, if it is there */
    memcpy(d->next.dense, list, (s.n - 1) * sizeof *list);
    d->next.n = s.n - 1;
    return intern(d, s.ctx, 0, at);
}

/* limit: matches may start there, but no later (except that they may just before the end); RX_NONE: anywhere. */
static inline __attribute__((always_inline)) int forward(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t limit, size_t *end, uint32_t *pattern, bool wide)
{
    const rx_nfa *const nfa = d->nfa;
    const uint8_t *const restrict hay = in->hay;
    const uint32_t *trans;                      /* d->trans, which moves when a state is added */
    const uint8_t *const cls = d->cls;
    size_t stop = in->end > limit ? limit + 1 : in->end;
    const bool quits = d->quits, earliest = in->earliest;
    const uint32_t nfa_start = rx_nfa_start_for(nfa, in);
    size_t at = in->start, far = 0;
    /* The last match state, and where that was. Whose match it is gets looked up once, at the end; or before the
     * cache can be cleared, as the state would be gone then. */
    uint32_t id, prev = 0, last = 0;
    int found = DFA_NOMATCH;
#define SETTLE() do { if (last) { found = DFA_MATCH; *end = far; *pattern = first_pid(d, last); last = 0; } } while (0)

    d->mark = at;
    if (in->anchored || nfa_start == nfa->start || pf->kind == PF_NONE) pf = NULL;
    if (pf && (at = rx_pf_start(pf, hay, at, stop)) == RX_NONE) { *end = stop; return DFA_NOMATCH; }
    if (quits && at > 0 && d->quit[hay[at - 1]]) return give_up(d, hay[at - 1], at - 1);
    id = start_id(d, nfa_start, ctx_before(d, hay, at, wide), at);
    trans = d->trans;
    if (id >= ID_DEAD) return give_up(d, -1, at);
    id &= OFFSET_MASK;                          /* the prefilter has already run */

go_on:
    while (at < stop) {
        prev = id;
        id = rx_follow(trans, id, cls[hay[at++]]);
        if (RX_LIKELY(id < TAG_MIN)) continue;
        if (RX_UNLIKELY(id == ID_UNKNOWN)) { SETTLE(); id = explore(d, prev, cls[hay[at - 1]], at); trans = d->trans; }
        if (id >= ID_DEAD) {
            SETTLE();
            if (wide && id == ID_WIDE) {
                at--;
                id = wide_fwd(d, hay, in->len, stop, prev, &at);
                trans = d->trans;
                if (id < TAG_MIN) continue;
                if (id < ID_DEAD) goto tagged;
            }
            end_search(d, at);
            if (!found) *end = at;
            return id == ID_DEAD ? found : give_up(d, hay[at - 1], at - 1);
        }
    tagged:
        if (id & TAG_MATCH) {
            last = id;
            if (earliest) { far = at - 1; SETTLE(); end_search(d, at); return found; }
            /* Match states tend to lead to themselves, as in \w+. Expecting that, rather than waiting for each
             * state to look up the next, lets the processor work on several bytes at once. */
            if (id & TAG_SKIP) at = skip(d, hay, id, prev, at, stop);
            else at = stay(d, hay, id, at, stop);
            far = at - 1;
        } else if ((id & TAG_START) && pf) {    /* nothing in progress: skip ahead */
            SETTLE();
            size_t to = rx_pf_start(pf, hay, at, stop);
            if (to == RX_NONE) { if (!found) *end = stop; end_search(d, stop); return found; }
            if (to != at) {
                at = to;
                if (quits && d->quit[hay[at - 1]]) { end_search(d, at); return give_up(d, hay[at - 1], at - 1); }
                id = start_id(d, nfa_start, ctx_before(d, hay, at, wide), at);
                trans = d->trans;
                if (id >= ID_DEAD) return give_up(d, -1, at);
            }
        } else if (id & TAG_SKIP) at = skip(d, hay, id, prev, at, stop);
        id &= OFFSET_MASK;
    }
    if (limit != RX_NONE && stop < in->end) {
        SETTLE();
        id = no_more_starts(d, id, at);
        trans = d->trans;
        if (id >= ID_DEAD) {
            end_search(d, at);
            if (!found) *end = at;
            return id == ID_DEAD ? found : give_up(d, -1, at);
        }
        id &= OFFSET_MASK;
        stop = in->end;
        goto go_on;
    }
    SETTLE();
#undef SETTLE
    end_search(d, at);
    uint32_t c = stop < in->len ? cls[hay[stop]] : d->eoi;
    uint32_t to = trans[id + c];
    if (RX_UNLIKELY(to >= ID_WIDE)) to = wide && stop < in->len ? step_past(d, hay, in->len, id, stop) : step(d, id, c, at);
    if (to == ID_GAVE_UP) return give_up(d, stop < in->len ? hay[stop] : -1, stop);
    if (to != ID_DEAD && (to & TAG_MATCH)) {
        found = DFA_MATCH;
        *end = stop;
        *pattern = first_pid(d, to);
    }
    if (!found) *end = stop;
    return found;
}

/* All searches are there twice: for a DFA with `wide`, and without what that takes, which would cost the others up to 8%. Those for
 * outside must not be called from here as well, or the compiler no longer puts them where they are used: as much again. */
/* Short texts have nothing to do with SPECIAL_TIRED. */
static inline bool is_special(const rx_dfa *d, size_t left) { return d->special != SPECIAL_TIRED || left >= LONG_TEXT; }
static __attribute__((noinline)) int fwd_special(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t limit, size_t *end, uint32_t *pattern)
{
    if (d->special & SPECIAL_RUN) make_run(d, in->start);
    if ((d->special & SPECIAL_TIRED) && in->end - in->start >= LONG_TEXT) wake(d);
    return d->wide ? forward(d, in, pf, limit, end, pattern, true) : forward(d, in, pf, limit, end, pattern, false);
}
int rx_dfa_fwd(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *end, uint32_t *pattern)
{
    if (RX_UNLIKELY(d->special) && is_special(d, in->end - in->start)) return fwd_special(d, in, pf, RX_NONE, end, pattern);
    return forward(d, in, pf, RX_NONE, end, pattern, false);
}
int rx_dfa_fwd_until(rx_dfa *d, const rx_input *in, size_t limit, size_t *end, uint32_t *pattern)
{
    static const rx_prefilter none = {0};
    if (RX_UNLIKELY(d->special) && is_special(d, in->end - in->start)) return fwd_special(d, in, &none, limit, end, pattern);
    return forward(d, in, &none, limit, end, pattern, false);
}

/* The leftmost match starts at the first place that a match can start at. So this goes from place to place, and tries
 * them with the DFA for anchored searches: when it matches, that is the match, and there is no need to go back
 * for its start. Most places are ruled out by one byte. */
enum { HOP_SKIP = 4096 };

/* What that is worth, in bytes: a match saves going back over it, and the calls for that; places tried in vain cost a
 * little more than the bytes looked at. If it does not pay it is left alone for a while. */
enum { HOP_GAIN = 12, HOP_TRY = 4 };          /* measured, but not sensitive */
static inline void account(rx_dfa *d, size_t gain, size_t waste)
{
    d->luck.luck += (int32_t)(gain > 64 ? 64 : gain) - (int32_t)waste;
    if (d->luck.luck > 512) d->luck.luck = 512;
    else if (RX_UNLIKELY(d->luck.luck < -512)) d->luck = (rx_luck){0, HOP_REST};
}
static int unlucky(rx_dfa *d, size_t p, size_t *start)
{
    account(d, 0, HOP_WASTE);
    *start = p;
    return DFA_UNSURE;
}
static inline __attribute__((always_inline)) int hop(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *start, size_t *end, uint32_t *pattern, bool wide)
{
    const rx_nfa *const nfa = d->nfa;
    const uint8_t *const restrict hay = in->hay;
    const uint32_t *trans;
    const uint8_t *const cls = d->cls;
    const size_t stop = in->end;
    const bool same_start = !nfa->looks_prefix;
    const uint32_t clears = d->clears;
    size_t p = in->start, left = HOP_WASTE, waste = 0;
    if (d->luck.rest) { d->luck.rest--; *start = p; return DFA_UNSURE; }
    if (pf->kind == PF_NONE) pf = NULL;
    for (;; p++) {
        if (pf && (p = p < stop ? rx_pf_start(pf, hay, p, stop) : RX_NONE) == RX_NONE) return DFA_NOMATCH;
        if (p > stop) return DFA_NOMATCH;
        *start = p;
        if (d->quits && p > 0 && d->quit[hay[p - 1]]) return DFA_UNSURE;
        uint32_t id = start_id(d, nfa->start, ctx_before(d, hay, p, wide), p), last = 0;
        trans = d->trans;
        if (id >= ID_DEAD || d->clears != clears) return DFA_UNSURE;
        id &= OFFSET_MASK;
        if (same_start && !pf) {
            const uint32_t *const row = trans + id;
            while (p < stop && row[cls[hay[p]]] == ID_DEAD) p++;
            *start = p;
        }
        size_t at = p, far = 0, lim = stop - p > left ? p + left : stop;
        bool dead = false;
        while (at < lim) {
            const uint32_t prev = id;
            id = rx_follow(trans, id, cls[hay[at++]]);
            if (RX_LIKELY(id < TAG_MIN)) continue;
            if (RX_UNLIKELY(id == ID_UNKNOWN)) {
                /* there is no going on after a clear: `last` is gone */
                id = explore(d, prev, cls[hay[at - 1]], at); trans = d->trans;
                if (d->clears != clears) return DFA_UNSURE;
            }
            if (id == ID_DEAD) { dead = true; break; }
            if (id > ID_DEAD) {
                if (wide && id == ID_WIDE) {
                    at--;
                    id = wide_fwd(d, hay, in->len, stop, prev, &at);
                    trans = d->trans;
                    if (d->clears != clears) return DFA_UNSURE;
                    if (id < TAG_MIN) continue;
                    if (id < ID_DEAD) goto tagged;
                }
                if (id != ID_DEAD) return DFA_UNSURE;           /* the ordinary search will see why */
                dead = true;
                break;
            }
        tagged:
            if (id & TAG_MATCH) {
                last = id;
                lim = stop;                                     /* it is here, wherever it ends */
                if (id & TAG_SKIP) at = skip(d, hay, id, prev, at, stop);
                else at = stay(d, hay, id, at, stop);
                far = at - 1;
            } else if (id & TAG_SKIP) {
                const size_t to = skip(d, hay, id, prev, at, last || stop - at < HOP_SKIP ? stop : at + HOP_SKIP);
                lim = stop - lim > to - at ? lim + (to - at) : stop;    /* cheap, so not counted */
                at = to;
            }
            id &= OFFSET_MASK;
        }
        if (!dead) {
            if (at < stop) return unlucky(d, p, start);         /* no match so far, and that is far enough */
            const uint32_t c = stop < in->len ? cls[hay[stop]] : d->eoi;
            uint32_t to = trans[id + c];
            if (RX_UNLIKELY(to >= ID_WIDE)) to = wide && stop < in->len ? step_past(d, hay, in->len, id, stop) : step(d, id, c, at);
            if (to == ID_GAVE_UP || d->clears != clears) return DFA_UNSURE;
            if (to != ID_DEAD && (to & TAG_MATCH)) { last = to; far = stop; }
        }
        if (last) {
            *end = far;
            *pattern = first_pid(d, last);
            d->bytes += at - p;
            account(d, far - p + HOP_GAIN, waste);
            return DFA_MATCH;
        }
        if (at - p > 1) {
            if (at - p >= left) return unlucky(d, p, start);
            left -= at - p;
            waste += at - p + HOP_TRY;
        }
        if (!same_start && !--left) return unlucky(d, p, start);
    }
}
static __attribute__((noinline)) int hop_special(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *start, size_t *end, uint32_t *pattern)
{
    const bool once = d->special & SPECIAL_RUN;
    if (once) make_run(d, in->start);
    if ((d->special & SPECIAL_TIRED) && in->end - in->start >= LONG_TEXT) wake(d);
    if (!d->wide && once) { *start = in->start; return DFA_UNSURE; }     /* that is, search the ordinary way, for this once */
    if (!d->wide) return hop(d, in, pf, start, end, pattern, false);
    return hop(d, in, pf, start, end, pattern, true);
}
int rx_dfa_hop(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *start, size_t *end, uint32_t *pattern) { return RX_UNLIKELY(d->special) && is_special(d, in->end - in->start) ? hop_special(d, in, pf, start, end, pattern) : hop(d, in, pf, start, end, pattern, false); }

static inline __attribute__((always_inline)) int reverse(rx_dfa *d, const rx_input *in, size_t from, uint32_t pattern, size_t floor, size_t *start, uint32_t *which, bool wide)
{
    const rx_nfa *const nfa = d->nfa;
    const uint8_t *const restrict hay = in->hay;
    const uint32_t *trans;
    const uint8_t *const cls = d->cls;
    const size_t stop = floor != RX_NONE && floor > in->start ? floor : in->start;
    size_t at = from, far = 0;
    uint32_t last = 0;                          /* as above */
    int found = DFA_NOMATCH;
#define SETTLE() do { if (last) { found = DFA_MATCH; *start = far; *which = first_pid(d, last); last = 0; } } while (0)

    d->mark = at;
    if (d->quits && at < in->len && d->quit[hay[at]]) return give_up(d, hay[at], at);
    uint32_t id = start_id(d, pattern == RX_INF ? nfa->start : nfa->pat_start[pattern], ctx_after(d, hay, in->len, at, wide), at);
    trans = d->trans;
    if (id >= ID_DEAD) return give_up(d, -1, at);
    id &= OFFSET_MASK;

    while (at > stop) {
        uint32_t prev = id;
        id = rx_follow(trans, id, cls[hay[--at]]);
        if (RX_LIKELY(id < TAG_MIN)) continue;
        if (RX_UNLIKELY(id == ID_UNKNOWN)) { SETTLE(); id = explore(d, prev, cls[hay[at]], at); trans = d->trans; }
        if (id >= ID_DEAD) {
            SETTLE();
            if (wide && id == ID_WIDE) {
                id = wide_rev(d, hay, in->len, stop, prev, &at);
                trans = d->trans;
                if (id < TAG_MIN) continue;
                if (id < ID_DEAD) goto tagged;
            }
            end_search(d, at);
            return id == ID_DEAD ? found : give_up(d, hay[at], at);
        }
    tagged:
        if (id & TAG_MATCH) {                   /* keep going: want the furthest */
            const uint32_t *const row = trans + (id & OFFSET_MASK);
            if (id & TAG_SKIP) at = rskip(d, hay, id, prev, at, stop);
            else while (at > stop && row[cls[hay[at - 1]]] == id) at--;
            last = id;
            far = at + 1;
        } else if (id & TAG_SKIP) at = rskip(d, hay, id, prev, at, stop);
        id &= OFFSET_MASK;
    }
    SETTLE();
#undef SETTLE
    end_search(d, at);
    if (stop > in->start) return DFA_GAVE_UP;
    uint32_t c = stop > 0 ? cls[hay[stop - 1]] : d->eoi;
    uint32_t to = trans[id + c];
    if (RX_UNLIKELY(to >= ID_WIDE)) to = wide && stop > 0 ? step_past(d, hay, in->len, id, stop - 1) : step(d, id, c, at);
    if (to == ID_GAVE_UP) return give_up(d, stop > 0 ? hay[stop - 1] : -1, stop - (stop > 0));
    if (to != ID_DEAD && (to & TAG_MATCH)) { found = DFA_MATCH; *start = stop; *which = first_pid(d, to); }
    else if (floor != RX_NONE && found && to != ID_DEAD) return DFA_GAVE_UP;     /* might match more if it could see it */
    return found;
}
static __attribute__((noinline)) int reverse_special(rx_dfa *d, const rx_input *in, size_t from, uint32_t pattern, size_t floor, size_t *start, uint32_t *which)
{
    if (d->special & SPECIAL_RUN) make_run(d, from);
    if ((d->special & SPECIAL_TIRED) && from - floor >= LONG_TEXT) wake(d);
    return d->wide ? reverse(d, in, from, pattern, floor, start, which, true) : reverse(d, in, from, pattern, floor, start, which, false);
}
int rx_dfa_rev(rx_dfa *d, const rx_input *in, size_t from, uint32_t pattern, size_t floor, size_t *start, uint32_t *which) { return RX_UNLIKELY(d->special) && is_special(d, from - in->start) ? reverse_special(d, in, from, pattern, floor, start, which) : reverse(d, in, from, pattern, floor, start, which, false); }

static inline __attribute__((always_inline)) int has(rx_dfa *d, const uint8_t *restrict hay, size_t len, const rx_prefilter *pf, bool wide)
{
    const rx_nfa *const nfa = d->nfa;
    const uint32_t *trans;
    const uint8_t *const cls = d->cls;
    size_t at = 0;
    if (pf->kind == PF_NONE || nfa->start == nfa->start_unanchored) pf = NULL;
    if (pf && (at = rx_pf_start(pf, hay, 0, len)) == RX_NONE) return DFA_NOMATCH;
    if (d->quits && at > 0 && d->quit[hay[at - 1]]) goto gave_up;
    d->mark = at;
    uint32_t id = start_id(d, nfa->start_unanchored, ctx_before(d, hay, at, wide), at);
    trans = d->trans;
    if (id >= ID_DEAD) goto gave_up;
    id &= OFFSET_MASK;
    while (at < len) {
        const uint32_t prev = id;
        id = rx_follow(trans, id, cls[hay[at++]]);
        if (RX_LIKELY(id < TAG_MIN)) continue;
        if (RX_UNLIKELY(id == ID_UNKNOWN)) { id = explore(d, prev, cls[hay[at - 1]], at); trans = d->trans; }
        if (wide && id == ID_WIDE) {
            at--;
            id = wide_fwd(d, hay, len, len, prev, &at);
            trans = d->trans;
            if (id < TAG_MIN) continue;
        }
        if (id >= ID_DEAD || (id & TAG_MATCH)) {
            end_search(d, at);
            if (id > ID_DEAD) goto gave_up;
            return id == ID_DEAD ? DFA_NOMATCH : DFA_MATCH;
        }
        if ((id & TAG_START) && pf) {
            const size_t to = rx_pf_start(pf, hay, at, len);
            if (to == RX_NONE) { end_search(d, len); return DFA_NOMATCH; }
            if (to != at) {
                at = to;
                if (d->quits && d->quit[hay[at - 1]]) { end_search(d, at); goto gave_up; }
                id = start_id(d, nfa->start_unanchored, ctx_before(d, hay, at, wide), at);
                trans = d->trans;
                if (id >= ID_DEAD) goto gave_up;
            }
        } else if (id & TAG_SKIP) at = skip(d, hay, id, prev, at, len);
        id &= OFFSET_MASK;
    }
    end_search(d, at);
    uint32_t to = trans[id + d->eoi];
    if (to == ID_UNKNOWN) to = step(d, id, d->eoi, at);
    if (to == ID_GAVE_UP) goto gave_up;
    return to != ID_DEAD && (to & TAG_MATCH) ? DFA_MATCH : DFA_NOMATCH;
gave_up:                                /* a quit byte is always the one before */
    return give_up(d, at > 0 ? hay[at - 1] : -1, at > 0 ? at - 1 : 0);
}
static __attribute__((noinline)) int has_special(rx_dfa *d, const uint8_t *restrict hay, size_t len, const rx_prefilter *pf)
{
    if (d->special & SPECIAL_RUN) make_run(d, 0);
    if ((d->special & SPECIAL_TIRED) && len >= LONG_TEXT) wake(d);
    return d->wide ? has(d, hay, len, pf, true) : has(d, hay, len, pf, false);
}
int rx_dfa_has(rx_dfa *d, const uint8_t *restrict hay, size_t len, const rx_prefilter *pf) { return RX_UNLIKELY(d->special) && is_special(d, len) ? has_special(d, hay, len, pf) : has(d, hay, len, pf, false); }

/* Marks the patterns of a match state; true if that is enough. */
static inline bool mark(const rx_dfa *d, uint32_t id, bool earliest, uint8_t *restrict matched, size_t *restrict count)
{
    const dstate *const s = &d->st[(id & OFFSET_MASK) >> d->shift];
    const uint32_t *const pid = d->pool + s->off + s->n;
    size_t n = *count;
    for (uint32_t k = 0; k < s->np; k++) {
        n += !matched[pid[k]];
        matched[pid[k]] = 1;
    }
    *count = n;
    return n == d->hi - d->lo || (earliest && n);
}

static inline __attribute__((always_inline)) int which(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count, bool wide)
{
    const rx_nfa *const nfa = d->nfa;
    const uint8_t *const hay = in->hay;
    const uint32_t *trans;
    const uint8_t *const cls = d->cls;
    const size_t stop = in->end;
    const bool empty = nfa->utf8_empty, earliest = in->earliest;        /* empty: matches inside a codepoint do not count */
    const uint32_t nfa_start = rx_nfa_start_for(nfa, in);
    size_t at = in->start;
    *count = 0;
    if (in->anchored || nfa_start == nfa->start || pf->kind == PF_NONE) pf = NULL;
    if (pf && (at = rx_pf_start(pf, hay, at, stop)) == RX_NONE) return DFA_NOMATCH;
    d->mark = at;
    if (d->quits && at > 0 && d->quit[hay[at - 1]]) return give_up(d, hay[at - 1], at - 1);
    uint32_t id = start_id(d, nfa_start, ctx_before(d, hay, at, wide), at);
    trans = d->trans;
    if (id >= ID_DEAD) return give_up(d, -1, at);
    id &= OFFSET_MASK;
    while (at < stop) {
        const uint32_t prev = id;
        id = rx_follow(trans, id, cls[hay[at++]]);
        if (RX_LIKELY(id < TAG_MIN)) continue;
        if (RX_UNLIKELY(id == ID_UNKNOWN)) { id = explore(d, prev, cls[hay[at - 1]], at); trans = d->trans; }
        if (id >= ID_DEAD) {
            if (wide && id == ID_WIDE) {
                at--;
                id = wide_fwd(d, hay, in->len, stop, prev, &at);
                trans = d->trans;
                if (id < TAG_MIN) continue;
                if (id < ID_DEAD) goto tagged;
            }
            end_search(d, at);
            return id == ID_DEAD ? *count > 0 : give_up(d, hay[at - 1], at - 1);
        }
    tagged:
        if (id & TAG_MATCH) {
            if (!empty) {
                if (mark(d, id, earliest, matched, count)) { d->why_at = at - 1; end_search(d, at); return DFA_MATCH; }
                /* staying there has nothing new to say */
                if (id & TAG_SKIP) at = skip(d, hay, id, prev, at, stop);
                else at = stay(d, hay, id, at, stop);
            } else if ((hay[at - 1] & 0xC0) != 0x80 && mark(d, id, earliest, matched, count)) { d->why_at = at - 1; end_search(d, at); return DFA_MATCH; }
        } else if ((id & TAG_START) && pf) {
            const size_t to = rx_pf_start(pf, hay, at, stop);
            if (to == RX_NONE) { end_search(d, stop); return *count > 0; }
            if (to != at) {
                at = to;
                if (d->quits && d->quit[hay[at - 1]]) { end_search(d, at); return give_up(d, hay[at - 1], at - 1); }
                id = start_id(d, nfa_start, ctx_before(d, hay, at, wide), at);
                trans = d->trans;
                if (id >= ID_DEAD) return give_up(d, -1, at);
            }
        } else if (id & TAG_SKIP) at = skip(d, hay, id, prev, at, stop);
        id &= OFFSET_MASK;
    }
    end_search(d, at);
    d->why_at = stop;
    const uint32_t c = stop < in->len ? cls[hay[stop]] : d->eoi;
    uint32_t to = trans[id + c];
    if (RX_UNLIKELY(to >= ID_WIDE)) to = wide && stop < in->len ? step_past(d, hay, in->len, id, stop) : step(d, id, c, at);
    if (to == ID_GAVE_UP) return give_up(d, stop < in->len ? hay[stop] : -1, stop);
    if (to != ID_DEAD && (to & TAG_MATCH) && !(empty && stop < in->len && (hay[stop] & 0xC0) == 0x80)) mark(d, to, earliest, matched, count);
    return *count > 0;
}

/* Twice, as the ordinary searches are up to 8% slower on short texts when they have to share theirs: it is then no longer inlined. */
static __attribute__((noinline)) int which_special(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count)
{
    if (d->special & SPECIAL_RUN) make_run(d, in->start);
    if ((d->special & SPECIAL_TIRED) && in->end - in->start >= LONG_TEXT) wake(d);
    return d->wide ? which(d, in, pf, matched, count, true) : which(d, in, pf, matched, count, false);
}
int rx_dfa_which(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count) { return RX_UNLIKELY(d->special) && is_special(d, in->end - in->start) ? which_special(d, in, pf, matched, count) : which(d, in, pf, matched, count, false); }
__attribute__((noinline)) int rx_dfa_part_which(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count) { return RX_UNLIKELY(d->special) && is_special(d, in->end - in->start) ? which_special(d, in, pf, matched, count) : which(d, in, pf, matched, count, false); }

/* ---- one step at a time --------------------------------------------------------------------- */

uint32_t rx_dfa_start(rx_dfa *d, uint32_t nfa_state, uint32_t ctx, size_t at) { const uint32_t id = start_id(d, nfa_state, d->nfa->looks_prefix ? ctx & d->mask : 0, at); return id < ID_DEAD ? id & ~TAG_SKIP : id; }
uint32_t rx_dfa_step(rx_dfa *d, uint32_t id, uint32_t cls, size_t at)
{
    uint32_t to = d->trans[(id & OFFSET_MASK) + cls];
    if (to == ID_UNKNOWN) to = step(d, id, cls, at);
    return to < ID_DEAD ? to & ~TAG_SKIP : to;
}
size_t rx_dfa_matches(const rx_dfa *d, uint32_t id, const uint32_t **patterns)
{
    const dstate *s = &d->st[(id & OFFSET_MASK) >> d->shift];
    *patterns = d->pool + s->off + s->n;
    return s->np;
}
const uint8_t *rx_dfa_classes(const rx_dfa *d, uint32_t *n) { *n = d->eoi; return d->cls; }
bool rx_dfa_quits(const rx_dfa *d, uint8_t b) { return d->quit[b]; }
uint32_t rx_dfa_why(const rx_dfa *d, size_t *at) { *at = d->why_at; return d->why; }
void rx_dfa_begin(rx_dfa *d, size_t at) { d->mark = at; }
void rx_dfa_end(rx_dfa *d, size_t at) { end_search(d, at); d->mark = at; }
size_t rx_dfa_progress(const rx_dfa *d, size_t at) { return d->bytes + (at > d->mark ? at - d->mark : d->mark - at); }
size_t rx_dfa_memory(const rx_dfa *d)
{
    return sizeof *d + d->room.trans + d->room.st + d->room.pool + d->room.hash + d->room.stack + d->room.sets + d->room.side + d->cap_side_of * sizeof *d->side_of + d->cap_starts * sizeof *d->starts + (d->first_at ? 2 * ((size_t)d->eoi + 1) * sizeof *d->first_at : 0);
}
void rx_dfa_reset(rx_dfa *d) { forget(d); d->clears = 0; d->bytes = d->mark = 0; }
void rx_dfa_patience(rx_dfa *d, uint32_t min_clears, uint32_t min_bytes_per_state)
{
    d->min_clears = min_clears ? min_clears : RX_MIN_CLEARS;
    d->min_bytes = min_bytes_per_state ? min_bytes_per_state : RX_MIN_BYTES_PER_STATE;
}
size_t rx_dfa_clears(const rx_dfa *d) { return d->clears; }
uint32_t rx_dfa_count(const rx_dfa *d) { return d->nst; }
uint32_t rx_dfa_index(const rx_dfa *d, uint32_t id) { return (id & OFFSET_MASK) >> d->shift; }
uint32_t rx_dfa_id(const rx_dfa *d, uint32_t index) { return index << d->shift; }
#endif
