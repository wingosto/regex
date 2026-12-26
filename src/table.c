/* Fully compiled DFAs: built by driving the lazy DFA until it has nothing left to discover.
 *
 * A table is one block: the header, then
 *     uint8_t  cls[256], ctx[256], quit[256], accel[nspecial - first_accel][4]
 *     uint32_t starts[rows][CTX_COUNT], match_off[nmatch + 1], pids[npids], trans[ntrans]
 * States are ordered dead, quit, matching, accelerated, start, others; the matching ones that are also
 * accelerated are the last of those. A state's id is where its row begins in trans. So one comparison,
 * id <= max_special, tells whether there is anything to do besides going on. A dense row has a target per
 * class. A sparse row is run-length encoded:
 *     n | number of the state << 9, then n run ends (classes, 16 bits each), then n targets
 * (the number only if it is special). The last class stands for the end of the text. As in dfa.c,
 * matches show one byte late.
 *
 * An accelerated state is one that at most three bytes lead out of. A search in one looks for those
 * with SIMD. An entry of accel is how many, then the bytes; unused ones repeat the first. */
#include "rx_int.h"

#if RX_WITH_FULL_DFA || RX_WITH_LAZY_DFA
static bool splits(const rx_input *in, size_t at) { return at < in->len && at > 0 && (in->hay[at] & 0xC0) == 0x80; }
static int quit_at(const rx_input *in, size_t at, rx_half *h) { *h = (rx_half){at, RX_WHY_QUIT | in->hay[at]}; return RX_GAVE_UP; }
#endif

#if RX_WITH_FULL_DFA

#define NIL UINT32_MAX
enum { VERSION = 2, F_SPARSE = 1, F_REVERSE = 2, F_UTF8_EMPTY = 4, F_ANCHORED = 8, F_START = 16, F_EMPTY = 32 };
enum { ORDER = 0x01020304, RUNS = 511, NO_NUMBER = 0x7FFFFF };
enum { ROW_UNANCHORED, ROW_ANCHORED, ROW_PATTERN };

typedef struct {
    char     magic[8];
    uint32_t order, version, flags;
    uint32_t total;                     /* bytes */
    uint32_t ncls, shift, nstates, npat, nmatch, npids, ntrans, rows, edge;
    uint32_t nspecial, first_accel, first_start;        /* numbers of states... */
    uint32_t max_match, max_special, accel_id, start_id;    /* ...and ids; the last two NIL if there are none */
} head;

struct rx_table {
    const uint32_t *trans;
    const uint8_t  *cls, *ctx, *quit, *accel;
    const uint32_t *starts, *match_off, *pids;
    const head     *h;
    uint32_t max_special, max_match, quit_id, eoi, shift;
    bool     sparse, utf8_empty;
    void    *own;                       /* the block, if it is ours */
    const rx_prefilter *pf;             /* only if it can be of use */
};

static const char magic[8] = "rxtable";

static size_t accel_bytes(const head *h) { return ((size_t)h->nspecial - h->first_accel) * 4; }

static size_t total_words(const head *h)        /* after the byte maps; cannot overflow 64 bits */
{
    return (size_t)h->rows * CTX_COUNT + h->nmatch + 1 + h->npids + h->ntrans;
}

static void attach(rx_table *t, const void *block)
{
    const head *h = block;
    t->h = h;
    t->cls = (const uint8_t *)block + sizeof *h;
    t->ctx = t->cls + 256;
    t->quit = t->ctx + 256;
    t->accel = t->quit + 256;
    t->starts = (const uint32_t *)(const void *)(t->accel + accel_bytes(h));
    t->match_off = t->starts + (size_t)h->rows * CTX_COUNT;
    t->pids = t->match_off + h->nmatch + 1;
    t->trans = t->pids + h->npids;
    t->sparse = (h->flags & F_SPARSE) != 0;
    t->utf8_empty = (h->flags & F_UTF8_EMPTY) != 0;
    t->max_special = h->max_special;
    t->max_match = h->max_match;
    t->shift = h->shift;
    t->quit_id = t->sparse ? 3 : 1u << h->shift;    /* a sparse dead state takes 3 words */
    t->eoi = h->ncls - 1;
}

/* ---- building ------------------------------------------------------------------------------- */

typedef struct {
    uint32_t n, ncls;                   /* states; 0 is dead, 1 is quit */
    uint32_t *next;                     /* n * ncls */
    uint32_t *moff, *pids;              /* the patterns state i matches: pids[moff[i]..moff[i + 1]] */
    uint32_t *starts, rows;
} work;

/* Moore's algorithm: split states that differ in what they match, then those whose targets have been
 * told apart, until nothing changes. */
static void minimize(rx_ctx *x, work *w)
{
    uint32_t *part = rx_alloc(x, w->n * sizeof *part), *np = rx_alloc(x, w->n * sizeof *np);
    uint32_t *rep = rx_alloc(x, w->n * sizeof *rep), nparts = 0, buckets = 16;
    while (buckets < 2 * w->n) buckets *= 2;
    uint32_t *hash = rx_alloc(x, buckets * sizeof *hash);
    for (bool first = true;; first = false) {
        uint32_t count = 0;
        memset(hash, 0xFF, buckets * sizeof *hash);
        for (uint32_t s = 0; s < w->n; s++) {
            const uint32_t *row = w->next + (size_t)s * w->ncls, nm = w->moff[s + 1] - w->moff[s];
            uint64_t h = first ? (s < 2 ? s : 2) : part[s];
            if (first) for (uint32_t k = 0; k < nm; k++) h = (h ^ w->pids[w->moff[s] + k]) * 0x9E3779B97F4A7C15u;
            else for (uint32_t c = 0; c < w->ncls; c++) h = (h ^ part[row[c]]) * 0x9E3779B97F4A7C15u;
            uint32_t b = (uint32_t)(h >> 32) & (buckets - 1), r;
            for (; (r = hash[b]) != NIL; b = (b + 1) & (buckets - 1)) {     /* r: a state heading a part */
                if (first) {
                    if ((s < 2 || r < 2) || w->moff[r + 1] - w->moff[r] != nm
                        || (nm && memcmp(w->pids + w->moff[r], w->pids + w->moff[s], nm * sizeof *w->pids))) continue;
                } else {
                    if (part[r] != part[s]) continue;
                    const uint32_t *q = w->next + (size_t)r * w->ncls;
                    uint32_t c = 0;
                    while (c < w->ncls && part[row[c]] == part[q[c]]) c++;
                    if (c < w->ncls) continue;
                }
                break;
            }
            if (r == NIL) { hash[b] = s; rep[count] = s; np[s] = count++; }
            else np[s] = np[r];
        }
        uint32_t *t = part; part = np; np = t;
        if (count == nparts) break;
        nparts = count;
    }
    /* parts are numbered by their first state, so dead and quit stay 0 and 1, and everything moves down */
    uint32_t m = 0;
    for (uint32_t p = 0; p < nparts; p++) {
        const uint32_t *row = w->next + (size_t)rep[p] * w->ncls, a = w->moff[rep[p]], z = w->moff[rep[p] + 1];
        for (uint32_t c = 0; c < w->ncls; c++) w->next[(size_t)p * w->ncls + c] = part[row[c]];
        w->moff[p] = m;
        for (uint32_t k = a; k < z; k++) w->pids[m++] = w->pids[k];
    }
    w->moff[nparts] = m;
    w->n = nparts;
    for (size_t i = 0; i < (size_t)w->rows * CTX_COUNT; i++) if (w->starts[i] != NIL) w->starts[i] = part[w->starts[i]];
}

/* p, with room for want elements, the first `used` of them kept. */
static void *reserve(rx_ctx *x, void *p, size_t used, size_t want, size_t *cap, size_t elem)
{
    if (want <= *cap) return p;
    *cap = want < 32 ? 64 : 2 * want;
    void *q = rx_alloc(x, *cap * elem);
    if (used) memcpy(q, p, used * elem);
    return q;
}

/* Our number for a state of the lazy DFA. */
static uint32_t number(const rx_dfa *d, uint32_t id) { return id == ID_DEAD ? 0 : id == ID_GAVE_UP ? 1 : rx_dfa_index(d, id) + 2; }

/* Runs the lazy DFA over every state and class. False if it ran out of room. */
static bool explore(rx_ctx *x, const rx_nfa *nfa, rx_dfa *d, uint32_t flags, work *w)
{
    bool both = !(flags & (RX_T_UNANCHORED | RX_T_ANCHORED)), possible[CTX_COUNT] = {false};
    possible[CTX_EDGE & nfa->ctx_mask] = true;
    for (uint32_t b = 0; b < 256; b++) if (!rx_dfa_quits(d, (uint8_t)b)) possible[nfa->ctx[b] & nfa->ctx_mask] = true;
    w->rows = ROW_PATTERN + (flags & RX_T_PER_PATTERN ? nfa->npat : 0);
    w->starts = rx_alloc(x, (size_t)w->rows * CTX_COUNT * sizeof *w->starts);
    for (uint32_t r = 0; r < w->rows; r++) {
        bool want = r == ROW_UNANCHORED ? both || (flags & RX_T_UNANCHORED) : r == ROW_ANCHORED ? both || (flags & RX_T_ANCHORED) : true;
        uint32_t from = r == ROW_UNANCHORED ? nfa->start_unanchored : r == ROW_ANCHORED ? nfa->start : nfa->pat_start[r - ROW_PATTERN];
        for (uint32_t c = 0; c < CTX_COUNT; c++) {
            uint32_t *slot = &w->starts[r * CTX_COUNT + c];
            *slot = want ? 0 : NIL;
            if (want && possible[c]) *slot = number(d, rx_dfa_start(d, from, c, 0));
        }
    }
    if (rx_dfa_clears(d)) return false;
    size_t cap = 0, pcap = 0, npids = 0, n = 0, mcap = 0;
    w->next = reserve(x, NULL, 0, 2 * w->ncls, &cap, sizeof *w->next);
    w->moff = reserve(x, NULL, 0, 3, &mcap, sizeof *w->moff);
    for (uint32_t c = 0; c < w->ncls; c++) { w->next[c] = 0; w->next[w->ncls + c] = 1; }
    w->moff[0] = w->moff[1] = 0;
    for (; n < rx_dfa_count(d); n++) {
        w->next = reserve(x, w->next, (n + 2) * w->ncls, (n + 3) * w->ncls, &cap, sizeof *w->next);
        w->moff = reserve(x, w->moff, n + 2, n + 4, &mcap, sizeof *w->moff);
        const uint32_t *pids;
        size_t np = rx_dfa_matches(d, rx_dfa_id(d, (uint32_t)n), &pids);
        w->moff[n + 2] = (uint32_t)npids;
        w->pids = reserve(x, w->pids, npids, npids + np, &pcap, sizeof *w->pids);
        for (size_t k = 0; k < np; k++) w->pids[npids++] = pids[k];
        uint32_t *row = w->next + (n + 2) * w->ncls;
        for (uint32_t c = 0; c < w->ncls; c++) {
            uint32_t to = rx_dfa_step(d, rx_dfa_id(d, (uint32_t)n), c, 0);
            if (rx_dfa_clears(d)) return false;
            row[c] = number(d, to);
        }
    }
    w->n = (uint32_t)n + 2;
    w->moff[w->n] = (uint32_t)npids;
    return true;
}

static rx_table *new_table(rx_ctx *x, head *h, size_t limit)
{
    size_t bytes = sizeof *h + 768 + accel_bytes(h) + total_words(h) * 4;
    if (bytes > UINT32_MAX || (limit && bytes > limit)) rx_fail(x, RX_E_TOO_BIG, 0, 0);
    h->total = (uint32_t)bytes;
    memcpy(h->magic, magic, sizeof magic);
    h->order = ORDER;
    h->version = VERSION;
    rx_table *t = calloc(1, sizeof *t);
    void *block = malloc(bytes);
    if (!t || !block) { free(t); free(block); rx_fail(x, RX_E_NOMEM, 0, 0); }
    memcpy(block, h, sizeof *h);
    t->own = block;
    attach(t, block);
    return t;
}

/* The block is ours and still being filled in, so these casts are honest. */
#define MUT8(p)  ((uint8_t *)(uintptr_t)(p))
#define MUT32(p) ((uint32_t *)(uintptr_t)(p))

/* The bytes that lead out of state s: how many, 0 if none or more than three. A space is so common that
 * looking for one is not worth it. */
static uint32_t exits(const work *w, uint32_t s, const uint8_t *cls, uint8_t out[4])
{
    uint32_t n = 0;
    for (uint32_t b = 0; b < 256; b++) {
        if (w->next[(size_t)s * w->ncls + cls[b]] == s) continue;
        if (n == 3 || b == ' ') return 0;
        out[1 + n++] = (uint8_t)b;
    }
    for (uint32_t i = n; n && i < 3; i++) out[1 + i] = out[1];
    out[0] = (uint8_t)n;
    return n;
}

static rx_table *lay_out(rx_ctx *x, const rx_nfa *nfa, const work *w, const rx_table_options *opt, const rx_dfa *d)
{
    enum { MATCH, MATCH_ACCEL, ACCEL, START, OTHER, KINDS };
    uint32_t ncls, count[KINDS] = {0}, first[KINDS];
    const uint8_t *cls = rx_dfa_classes(d, &ncls);
    const bool mark = (opt->flags & RX_T_START) || opt->prefilter;
    uint32_t *order = rx_alloc(x, w->n * sizeof *order);
    uint8_t *kind = rx_alloc(x, w->n), (*acc)[4] = rx_alloc(x, w->n * sizeof *acc);
    memset(kind, OTHER, w->n);
    if (mark) for (size_t i = 0; i < (size_t)w->rows * CTX_COUNT; i++) if (w->starts[i] != NIL) kind[w->starts[i]] = START;
    for (uint32_t s = 2; s < w->n; s++) {
        bool a = !(opt->flags & RX_T_NO_ACCEL) && exits(w, s, cls, acc[s]);
        if (!a) memset(acc[s], 0, 4);
        if (w->moff[s] != w->moff[s + 1]) kind[s] = a ? MATCH_ACCEL : MATCH;
        else if (a && kind[s] != START) kind[s] = ACCEL;
        count[kind[s]]++;
    }
    for (uint32_t k = 0, at = 2; k < KINDS; k++) { first[k] = at; at += count[k]; }
    head h = {.flags = (nfa->reverse ? F_REVERSE : 0u) | (nfa->utf8_empty ? F_UTF8_EMPTY : 0u) | (nfa->has_empty ? F_EMPTY : 0u)
                     | (nfa->start == nfa->start_unanchored ? F_ANCHORED : 0u) | (mark ? F_START : 0u),
              .ncls = w->ncls, .nstates = w->n, .npat = nfa->npat, .nmatch = count[MATCH] + count[MATCH_ACCEL], .npids = w->moff[w->n],
              .rows = w->rows, .edge = CTX_EDGE & nfa->ctx_mask, .nspecial = first[OTHER], .first_accel = first[MATCH_ACCEL], .first_start = first[START]};
    order[0] = 0;
    order[1] = 1;
    for (uint32_t s = 2; s < w->n; s++) order[s] = first[kind[s]]++;
    while ((1u << h.shift) < w->ncls) h.shift++;
    if ((uint64_t)w->n << h.shift > UINT32_MAX / 4) rx_fail(x, RX_E_TOO_BIG, 0, 0);
    h.ntrans = w->n << h.shift;
    h.max_match = (h.nmatch + 1) << h.shift;
    h.max_special = (h.nspecial - 1) << h.shift;
    h.accel_id = h.first_accel < h.nspecial ? h.first_accel << h.shift : NIL;
    h.start_id = h.first_start < h.nspecial ? h.first_start << h.shift : NIL;
    uint32_t np = 0, *at = rx_alloc(x, h.nspecial * sizeof *at);    /* special number -> ours */
    rx_table *t = new_table(x, &h, opt->table_limit);                /* nothing may fail from here on, as nobody would free it */
    memcpy(MUT8(t->cls), cls, 256);
    for (uint32_t b = 0; b < 256; b++) { MUT8(t->ctx)[b] = nfa->ctx[b] & nfa->ctx_mask; MUT8(t->quit)[b] = rx_dfa_quits(d, (uint8_t)b); }
    for (size_t i = 0; i < (size_t)w->rows * CTX_COUNT; i++) MUT32(t->starts)[i] = w->starts[i] == NIL ? NIL : order[w->starts[i]] << h.shift;
    memset(MUT32(t->trans), 0, h.ntrans * sizeof(uint32_t));    /* the padding of rows */
    for (uint32_t s = 0; s < w->n; s++) {
        if (order[s] < h.nspecial) at[order[s]] = s;
        uint32_t *row = MUT32(t->trans) + ((size_t)order[s] << h.shift);
        for (uint32_t c = 0; c < w->ncls; c++) row[c] = order[w->next[(size_t)s * w->ncls + c]] << h.shift;
    }
    for (uint32_t m = 0; m < h.nmatch; m++) {
        uint32_t s = at[m + 2];
        MUT32(t->match_off)[m] = np;
        for (uint32_t i = w->moff[s]; i < w->moff[s + 1]; i++) MUT32(t->pids)[np++] = w->pids[i];
    }
    MUT32(t->match_off)[h.nmatch] = np;
    for (uint32_t i = h.first_accel; i < h.nspecial; i++) memcpy(MUT8(t->accel) + 4 * (size_t)(i - h.first_accel), acc[at[i]], 4);
    return t;
}

/* d is the caller's, to be freed when this fails. */
static void build(rx_ctx *x, const rx_nfa *nfa, const rx_table_options *opt, rx_dfa *volatile *d, rx_table **out)
{
    const size_t limit = opt->size_limit ? opt->size_limit : (size_t)32 << 20;
    for (size_t budget = limit < 1 << 16 ? limit : 1 << 16;; budget = budget > limit / 8 ? limit : budget * 8) {
        *d = rx_dfa_new(NULL, nfa, budget, (opt->flags & RX_T_ALL) != 0, false, opt->quit, false);
        if (!*d) rx_fail(x, RX_E_NOMEM, 0, 0);
        work w = {0};
        rx_dfa_classes(*d, &w.ncls);
        w.ncls++;
        if (explore(x, nfa, *d, opt->flags, &w)) {
            if (opt->flags & RX_T_MINIMIZE) minimize(x, &w);
            *out = lay_out(x, nfa, &w, opt, *d);
            rx_table_set_prefilter(*out, opt->prefilter);
            RX_DEBUG("%s DFA worked out: %zu states, %zu bytes", nfa->reverse ? "reverse" : "forward", rx_table_state_count(*out), rx_table_describe(*out).memory);
            return;
        }
        rx_dfa_free(*d);
        *d = NULL;
        rx_ctx_free(x);
        if (budget == limit) rx_fail(x, RX_E_TOO_BIG, 0, 0);
    }
}

rx_status rx_table_new(const rx_nfa *nfa, const rx_table_options *opt, rx_table **out)
{
    static const rx_table_options defaults = {0};
    if (!opt) return rx_table_new(nfa, &defaults, out);
    *out = NULL;
    if ((nfa->looks & LOOKS_WORD_U) && !(opt->flags & RX_T_WORD_ASCII)) {
        bool quits = opt->quit != NULL;                 /* or say so by making all non-ASCII bytes quit bytes */
        for (uint32_t b = 0x80; b < 256 && quits; b++) quits = opt->quit[b];
        if (!quits) return RX_E_DFA_WORD;
    }
    rx_dfa *volatile d = NULL;
    rx_ctx x;
    memset(&x, 0, sizeof x);
    if (rx_setjmp(x.fail)) { rx_dfa_free(d); rx_ctx_free(&x); return x.err.code; }
    build(&x, nfa, opt, &d, out);
    rx_dfa_free(d);
    rx_ctx_free(&x);
    return RX_OK;
}

rx_status rx_table_pair(const rx_str *pats, size_t n, const rx_options *opt, const rx_table_options *topt,
                        rx_table **fwd, rx_table **rev, rx_error *err)
{
    *fwd = *rev = NULL;
    rx_error e = {0};
    for (int r = 0; r < 2 && !e.code; r++) {
        rx_nfa *nfa;
        if (rx_nfa_new(pats, n, opt, r, &nfa, &e) != RX_OK) break;
        rx_table_options o = topt ? *topt : (rx_table_options){0};
        if (r) {
            o.flags = (o.flags & (RX_T_MINIMIZE | RX_T_WORD_ASCII | RX_T_NO_ACCEL)) | RX_T_ALL | RX_T_ANCHORED | (n > 1 ? RX_T_PER_PATTERN : 0);
            o.prefilter = NULL;
        }
        e.code = rx_table_new(nfa, &o, r ? rev : fwd);
        rx_nfa_free(nfa);
    }
    if (e.code) { rx_table_free(*fwd); *fwd = NULL; }
    if (err) *err = e;
    return e.code;
}

rx_status rx_table_trivial(bool always, rx_table **out)
{
    *out = NULL;
    rx_syntax *s = rx_syntax_new();
    const rx_hir *h = !s ? NULL : always ? rx_hir_empty(s) : rx_hir_fail(s);
    rx_nfa *nfa = NULL;
    rx_status e = h ? rx_nfa_from_hir(&h, 1, &(rx_options){.flags = RX_BYTES}, false, &nfa, NULL) : RX_E_NOMEM;
    if (!e) e = rx_table_new(nfa, &(rx_table_options){.flags = RX_T_MINIMIZE}, out);
    rx_nfa_free(nfa);
    rx_syntax_free(s);
    return e;
}

void rx_table_set_prefilter(rx_table *t, const rx_prefilter *p) { t->pf = t->h->flags & (F_ANCHORED | F_REVERSE) ? NULL : p; }

void rx_table_free(rx_table *t) { if (t) { free(t->own); free(t); } }

/* ---- stepping ------------------------------------------------------------------------------- */

static inline uint32_t sparse_end(const uint32_t *s, uint32_t k) { return s[1 + k / 2] >> (k % 2 * 16) & 0xFFFF; }
static inline __attribute__((always_inline)) uint32_t next_of(const uint32_t *restrict trans, bool sparse, uint32_t id, uint32_t c)
{
    if (!sparse) return rx_follow(trans, id, c);
    const uint32_t *s = trans + id;
    uint32_t n = s[0] & RUNS, k = 0;
    while (sparse_end(s, k) < c) k++;                   /* the last run ends with the last class */
    return s[1 + (n + 1) / 2 + k];
}

/* id must be special */
static inline uint32_t number_of(const rx_table *t, uint32_t id) { return t->sparse ? t->trans[id] >> 9 : id >> t->shift; }
static inline uint32_t match_index(const rx_table *t, uint32_t id) { return number_of(t, id) - 2; }
static inline bool is_match(const rx_table *t, uint32_t id) { return id <= t->max_match && id > t->quit_id; }
/* Its entry in accel; [0] is 0 if it has none to speak of. */
static inline const uint8_t *accel_of(const rx_table *t, uint32_t id)
{
    static const uint8_t none[4] = {0};
    return id >= t->h->accel_id && id <= t->max_special ? t->accel + 4 * (size_t)(number_of(t, id) - t->h->first_accel) : none;
}

static uint32_t start_of(const rx_table *t, uint32_t row, int before)
{
    if (row >= t->h->rows || (before >= 0 && t->quit[before])) return t->quit_id;
    uint32_t id = t->starts[row * CTX_COUNT + (before < 0 ? t->h->edge : t->ctx[before])];
    return id == NIL ? t->quit_id : id;
}
static uint32_t row_of(const rx_input *in) { return !in->anchored ? ROW_UNANCHORED : in->only_pattern ? ROW_PATTERN - 1 + in->only_pattern : ROW_ANCHORED; }
static bool row_built(const rx_table *t, uint32_t row) { return row < t->h->rows && t->starts[row * CTX_COUNT + t->h->edge] != NIL; }

uint32_t rx_table_start(const rx_table *t, bool anchored, int before) { return start_of(t, anchored ? ROW_ANCHORED : ROW_UNANCHORED, before); }
bool rx_table_start_universal(const rx_table *t, bool anchored, uint32_t *state)
{
    const uint32_t id = rx_table_start(t, anchored, -1);
    for (int b = 0; b < 256; b++) if (rx_table_start(t, anchored, b) != id) return false;
    *state = id;
    return id != t->quit_id;
}
uint32_t rx_table_step(const rx_table *t, uint32_t id, uint8_t b) { return next_of(t->trans, t->sparse, id, t->cls[b]); }
uint32_t rx_table_eoi(const rx_table *t, uint32_t id) { return next_of(t->trans, t->sparse, id, t->eoi); }
bool rx_table_is_dead(const rx_table *t, uint32_t id) { (void)t; return id == 0; }
bool rx_table_is_quit(const rx_table *t, uint32_t id) { return id == t->quit_id; }
bool rx_table_is_start(const rx_table *t, uint32_t id) { return id >= t->h->start_id && id <= t->max_special; }
bool rx_table_is_special(const rx_table *t, uint32_t id) { return id <= t->max_special; }
size_t rx_table_accelerator(const rx_table *t, uint32_t id, uint8_t bytes[3])
{
    const uint8_t *a = accel_of(t, id);
    memcpy(bytes, a + 1, 3);
    return a[0];
}
rx_table_info rx_table_describe(const rx_table *t)
{
    const head *h = t->h;
    rx_table_info r = {.states = h->nstates, .patterns = h->npat, .classes = h->ncls - 1, .stride = t->sparse ? 1 : (size_t)1 << h->shift,
                       .special = h->nspecial, .matching = h->nmatch, .sparse = t->sparse, .reverse = (h->flags & F_REVERSE) != 0,
                       .has_empty = (h->flags & F_EMPTY) != 0, .utf8_empty = t->utf8_empty, .always_anchored = (h->flags & F_ANCHORED) != 0, .start_unanchored = row_built(t, ROW_UNANCHORED),
                       .start_anchored = row_built(t, ROW_ANCHORED), .start_per_pattern = h->rows > ROW_PATTERN,
                       .start_states = (h->flags & F_START) != 0, .memory = sizeof *t + h->total};
    for (size_t i = 0; i < accel_bytes(h); i += 4) r.accelerated += t->accel[i] != 0;
    return r;
}
size_t rx_table_matches(const rx_table *t, uint32_t id, const uint32_t **patterns)
{
    if (!is_match(t, id)) { if (patterns) *patterns = NULL; return 0; }
    uint32_t m = match_index(t, id);
    if (patterns) *patterns = t->pids + t->match_off[m];
    return t->match_off[m + 1] - t->match_off[m];
}
size_t rx_table_state_count(const rx_table *t) { return t->h->nstates; }
size_t rx_table_pattern_count(const rx_table *t) { return t->h->npat; }
bool rx_table_is_sparse(const rx_table *t) { return t->sparse; }

/* ---- searching ------------------------------------------------------------------------------ */

/* Says why a search gives up: the quit byte at `at`. */

/* Both note the state of the last match, and only look up which pattern it is at the end. Special states
 * are in the order of what there is to do: `skip` is the first that may allow to skip ahead. */
static inline __attribute__((always_inline)) int scan_fwd(const rx_table *t, const bool sparse, const rx_input *in, const size_t start_at, uint32_t id, const rx_prefilter *pf, rx_half *h)
{
    const uint8_t *const restrict hay = in->hay, *const restrict cls = t->cls;
    const uint32_t *const restrict trans = t->trans;
    const uint32_t special = t->max_special, max_match = t->max_match, quit = t->quit_id, start = pf ? t->h->start_id : NIL;
    const uint32_t skip = t->h->accel_id < start ? t->h->accel_id : start;
    const size_t stop = in->end;
    const bool earliest = in->earliest;
    uint32_t last = 0;                                  /* 0: no match */
    size_t end = 0;
    for (size_t at = start_at; at <= stop; at++) {
        for (; at < stop; at++) {
            id = next_of(trans, sparse, id, cls[hay[at]]);
            if (RX_UNLIKELY(id <= special)) goto stopped;
        }
        id = next_of(trans, sparse, id, stop < in->len ? cls[hay[stop]] : t->eoi);
        if (id > special) break;
    stopped:
        if (id <= max_match) {
            if (id == 0) break;
            if (id == quit) return quit_at(in, at, h);
            last = id;
            end = at;
            if (earliest) break;
        }
        if (id < skip) continue;
        if (at >= stop) break;
        if (id >= start) {                              /* nothing in progress: skip ahead */
            size_t to = rx_pf_start(pf, hay, at + 1, stop);
            if (to == RX_NONE) break;
            if (to == at + 1) continue;
            at = to - 1;
            id = start_of(t, ROW_UNANCHORED, hay[at]);
            if (id == quit) return quit_at(in, at, h);
            continue;
        }
        const uint8_t *a = accel_of(t, id);
        if (!a[0]) continue;
        size_t to = rx_find_bytes(hay, at + 1, stop, a + 1);
        at = (to == RX_NONE ? stop : to) - 1;           /* every byte up to there stays in this state */
        if (id <= max_match) end = at;
    }
    if (!last) return RX_NOMATCH;
    *h = (rx_half){end, t->pids[t->match_off[match_index(t, last)]]};
    return RX_MATCH;
}

static inline __attribute__((always_inline)) int scan_rev(const rx_table *t, const bool sparse, const rx_input *in, const bool earliest, uint32_t id, rx_half *h)
{
    const uint8_t *const restrict hay = in->hay, *const restrict cls = t->cls;
    const uint32_t *const restrict trans = t->trans;
    const uint32_t special = t->max_special, max_match = t->max_match, quit = t->quit_id, skip = t->h->accel_id;
    const size_t stop = in->start;
    uint32_t last = 0;
    size_t start = 0;
    for (size_t at = in->end;; at--) {
        for (; at > stop; at--) {
            id = next_of(trans, sparse, id, cls[hay[at - 1]]);
            if (RX_UNLIKELY(id <= special)) goto stopped;
        }
        id = next_of(trans, sparse, id, stop > 0 ? cls[hay[stop - 1]] : t->eoi);
        if (id > special) break;
    stopped:
        if (id <= max_match) {
            if (id == 0) break;
            if (id == quit) return quit_at(in, at - 1, h);
            last = id;                                  /* keep going: want the furthest */
            start = at;
            if (earliest) break;
        }
        if (at == stop) break;
        if (id < skip) continue;
        const uint8_t *a = accel_of(t, id);
        if (!a[0]) continue;
        size_t to = rx_rfind_bytes(hay, stop, at - 1, a + 1);
        at = to == RX_NONE ? stop + 1 : to + 2;         /* hay[at - 1] is the last one that stays */
        if (id <= max_match) start = at;
    }
    if (!last) return RX_NOMATCH;
    *h = (rx_half){start, t->pids[t->match_off[match_index(t, last)]]};
    return RX_MATCH;
}

int rx_table_find_end(const rx_table *t, const rx_input *in, rx_half *h)
{
    if (in->end > in->len || (t->h->flags & F_REVERSE)) return in->end > in->len ? RX_NOMATCH : RX_UNSUPPORTED;
    if (in->anchored && in->only_pattern > t->h->npat) return RX_NOMATCH;
    if (!row_built(t, row_of(in))) return RX_UNSUPPORTED;
    const rx_prefilter *pf = in->anchored ? NULL : t->pf;
    for (size_t start = in->start; start <= in->end; start++) {
        if (pf && (start = rx_pf_start(pf, in->hay, start, in->end)) == RX_NONE) return RX_NOMATCH;
        uint32_t id = start_of(t, row_of(in), start ? in->hay[start - 1] : -1);
        if (id == t->quit_id) return quit_at(in, start - 1, h);
        int r = t->sparse ? scan_fwd(t, true, in, start, id, pf, h) : scan_fwd(t, false, in, start, id, pf, h);
        /* as in rx.h's search: an empty match inside a codepoint is not one */
        if (r != RX_MATCH || !t->utf8_empty || !splits(in, h->at)) return r;
        if (in->anchored) return RX_NOMATCH;
    }
    return RX_NOMATCH;
}

int rx_table_find_start(const rx_table *t, const rx_input *in, rx_half *h) { return rx_table_rev(t, in, in->only_pattern, in->earliest, h); }
int rx_table_rev(const rx_table *t, const rx_input *in, uint32_t only, bool earliest, rx_half *h)
{
    if (in->start > in->end || in->end > in->len) return RX_NOMATCH;
    if (!(t->h->flags & F_REVERSE)) return RX_UNSUPPORTED;
    if (only > t->h->npat) return RX_NOMATCH;
    uint32_t row = only && t->h->npat > 1 ? ROW_PATTERN - 1 + only : row_built(t, ROW_ANCHORED) ? ROW_ANCHORED : ROW_UNANCHORED;
    if (!row_built(t, row)) return RX_UNSUPPORTED;
    uint32_t id = start_of(t, row, in->end < in->len ? in->hay[in->end] : -1);
    if (id == t->quit_id) return quit_at(in, in->end, h);
    int r = t->sparse ? scan_rev(t, true, in, earliest, id, h) : scan_rev(t, false, in, earliest, id, h);
    return r == RX_MATCH && t->utf8_empty && splits(in, h->at) ? RX_NOMATCH : r;
}

int rx_table_find(const rx_table *fwd, const rx_table *rev, const rx_input *in, rx_match *m)
{
    rx_half e, s;
    int r = rx_table_find_end(fwd, in, &e);
    if (r == RX_GAVE_UP) *m = (rx_match){e.at, e.at, e.pattern};
    if (r != RX_MATCH) return r;
    *m = (rx_match){in->start, e.at, e.pattern};
    if (in->anchored) return r;
    rx_input back = *in;
    back.end = e.at;
    back.anchored = true;
    back.only_pattern = e.pattern + 1;
    back.earliest = false;
    r = rx_table_find_start(rev, &back, &s);
    if (r == RX_GAVE_UP) *m = (rx_match){s.at, s.at, s.pattern};
    else if (r == RX_MATCH) m->start = s.at;
    return r == RX_NOMATCH ? RX_UNSUPPORTED : r;        /* then rev is not the reverse of fwd */
}

int rx_table_next(const rx_table *fwd, const rx_table *rev, rx_iter *it, rx_match *m)
{
    int r = rx_table_find(fwd, rev, &it->in, m);
    if (r == RX_MATCH && m->start == m->end && m->end == it->last_end) {
        it->in.start++;
        r = rx_table_find(fwd, rev, &it->in, m);
    }
    if (r == RX_MATCH) it->in.start = it->last_end = m->end;
    return r;
}

#endif
/* ---- overlapping matches, for both kinds of DFA --------------------------------------------- */
#if RX_WITH_FULL_DFA || RX_WITH_LAZY_DFA

#if RX_WITH_FULL_DFA
static int overlap_start(const rx_table *t, const rx_input *in, bool reverse, int before, uint32_t *id, rx_half *h)
{
    uint32_t row = row_of(in);
    if (reverse && !row_built(t, row)) row = ROW_ANCHORED;
    if (in->anchored && in->only_pattern > t->h->npat) return RX_NOMATCH;
    if (!row_built(t, row)) return RX_UNSUPPORTED;
    *id = start_of(t, row, before);
    return *id == t->quit_id ? quit_at(in, reverse ? in->end : in->start - 1, h) : RX_MATCH;
}
#else
static int overlap_start(const rx_table *t, const rx_input *in, bool reverse, int before, uint32_t *id, rx_half *h)
{
    (void)t; (void)in; (void)reverse; (void)before; (void)id; (void)h;
    return RX_UNSUPPORTED;
}
#endif

typedef struct { const rx_table *t; rx_hybrid *h; } walker;

static uint32_t w_step(walker w, uint32_t id, const rx_input *in, size_t at, bool edge)
{
    if (w.t) return edge ? rx_table_eoi(w.t, id) : rx_table_step(w.t, id, in->hay[at]);
    return edge ? rx_hybrid_eoi(w.h, id) : rx_hybrid_step(w.h, id, in->hay[at]);
}
static size_t w_matches(walker w, uint32_t id, const uint32_t **p) { return w.t ? rx_table_matches(w.t, id, p) : rx_hybrid_matches(w.h, id, p); }

static int gave_up(const rx_hybrid *y, int byte, size_t at, rx_half *h)
{
    *h = (rx_half){at, byte >= 0 && rx_hybrid_quits(y, (uint8_t)byte) ? RX_WHY_QUIT | (uint32_t)byte : RX_WHY_CACHE};
    return RX_GAVE_UP;
}

static int next_overlap(walker w, const rx_input *in, bool reverse, bool utf8_empty, rx_overlap *o, rx_half *h)
{
    enum { FRESH, RUNNING, DONE };
    if (in->start > in->end || in->end > in->len) return RX_NOMATCH;
    if (o->phase == FRESH) {
        int before = reverse ? (in->end < in->len ? in->hay[in->end] : -1) : in->start ? in->hay[in->start - 1] : -1;
        if (w.t) {
            int r = overlap_start(w.t, in, reverse, before, &o->id, h);
            if (r != RX_MATCH) return r;
        } else {
            o->id = rx_hybrid_start_input(w.h, in, before);
            if (rx_hybrid_is_dead(o->id)) return RX_NOMATCH;
            if (rx_hybrid_is_quit(o->id)) return gave_up(w.h, before, reverse ? in->end : in->start - 1, h);
        }
        o->phase = RUNNING;
        o->at = reverse ? in->end : in->start;
        o->i = o->n = 0;
    }
    for (;;) {
        const uint32_t *pids;
        while (o->i < o->n) {
            w_matches(w, o->id, &pids);
            uint32_t p = pids[o->i++];
            if (utf8_empty && splits(in, o->pos)) continue;
            *h = (rx_half){o->pos, p};
            return RX_MATCH;
        }
        if (o->phase == DONE) return RX_NOMATCH;
        const size_t at = o->pos = o->at;
        const bool edge = reverse ? !at : at == in->len;
        if (w.h) rx_hybrid_search_update(w.h, at);
        if (reverse) { o->id = w_step(w, o->id, in, at - 1, at == 0); if (at == in->start) o->phase = DONE; else o->at--; }
        else { o->id = w_step(w, o->id, in, at, at == in->len); if (at == in->end) o->phase = DONE; else o->at++; }
        o->i = 0;
        o->n = w_matches(w, o->id, &pids);
        if (o->n) continue;
        if (w.t ? rx_table_is_dead(w.t, o->id) : rx_hybrid_is_dead(o->id)) o->phase = DONE;
        else if (w.t ? rx_table_is_quit(w.t, o->id) : rx_hybrid_is_quit(o->id)) {
            o->phase = DONE;
            return w.t ? quit_at(in, at - reverse, h) : gave_up(w.h, edge ? -1 : in->hay[at - reverse], at - reverse, h);
        }
    }
}

static int which(walker w, const rx_input *in, bool reverse, bool utf8_empty, size_t npat, uint8_t *matched, size_t *count)
{
    rx_overlap o = {0};
    rx_half h;
    int r = RX_NOMATCH;
    *count = 0;
    if (npat) memset(matched, 0, npat);
    while (*count < npat && (r = next_overlap(w, in, reverse, utf8_empty, &o, &h)) == RX_MATCH) {
        *count += !matched[h.pattern];
        matched[h.pattern] = 1;
        if (in->earliest) break;
    }
    return r < 0 ? r : *count > 0;
}
#if RX_WITH_LAZY_DFA
int rx_hybrid_next_overlap(rx_hybrid *y, const rx_input *in, rx_overlap *o, rx_half *h)
{
    const rx_nfa *nfa = rx_hybrid_nfa(y);
    return next_overlap((walker){NULL, y}, in, nfa->reverse, nfa->utf8_empty, o, h);
}
int rx_hybrid_which(rx_hybrid *y, const rx_input *in, uint8_t *matched, size_t *count)
{
    const rx_nfa *nfa = rx_hybrid_nfa(y);
    return which((walker){NULL, y}, in, nfa->reverse, nfa->utf8_empty, nfa->npat, matched, count);
}
#endif
#endif
#if RX_WITH_FULL_DFA
int rx_table_next_overlap(const rx_table *t, const rx_input *in, rx_overlap *o, rx_half *h)
{
    return next_overlap((walker){t, NULL}, in, (t->h->flags & F_REVERSE) != 0, t->utf8_empty, o, h);
}
int rx_table_which(const rx_table *t, const rx_input *in, uint8_t *matched, size_t *count)
{
    return which((walker){t, NULL}, in, (t->h->flags & F_REVERSE) != 0, t->utf8_empty, t->h->npat, matched, count);
}

/* ---- sparse form ---------------------------------------------------------------------------- */

rx_status rx_table_to_sparse(const rx_table *t, rx_table **out)
{
    *out = NULL;
    rx_ctx x;
    memset(&x, 0, sizeof x);
    if (rx_setjmp(x.fail)) { rx_ctx_free(&x); return x.err.code; }
    head h = *t->h;
    if (t->sparse) {
        *out = new_table(&x, &h, 0);
        memcpy((*out)->own, t->h, h.total);
        (*out)->pf = t->pf;
        return RX_OK;
    }
    uint32_t *map = rx_alloc(&x, h.nstates * sizeof *map);
    uint64_t words = 0;
#define EACH_RUN(row, body) for (uint32_t c = 0; c < h.ncls; c++) if (c + 1 == h.ncls || (row)[c + 1] != (row)[c]) { body; }
    for (uint32_t s = 0; s < h.nstates; s++) {
        const uint32_t *row = t->trans + ((size_t)s << h.shift);
        uint32_t n = 0;
        EACH_RUN(row, n++)
        if (words > UINT32_MAX / 8) rx_fail(&x, RX_E_TOO_BIG, 0, 0);
        map[s] = (uint32_t)words;
        words += 1 + (n + 1) / 2 + n;
    }
    if (h.nspecial >= NO_NUMBER) rx_fail(&x, RX_E_TOO_BIG, 0, 0);
    h.flags |= F_SPARSE;
    h.ntrans = (uint32_t)words;
    h.max_match = map[h.nmatch + 1];
    h.max_special = map[h.nspecial - 1];
    if (h.accel_id != NIL) h.accel_id = map[h.first_accel];
    if (h.start_id != NIL) h.start_id = map[h.first_start];
    h.shift = 0;
    rx_table *r = new_table(&x, &h, 0);
    r->pf = t->pf;
    memcpy(MUT8(r->cls), t->cls, 768 + accel_bytes(&h));
    memcpy(MUT32(r->match_off), t->match_off, ((size_t)h.nmatch + 1 + h.npids) * sizeof(uint32_t));
    for (size_t i = 0; i < (size_t)h.rows * CTX_COUNT; i++) MUT32(r->starts)[i] = t->starts[i] == NIL ? NIL : map[t->starts[i] >> t->shift];
    for (uint32_t s = 0; s < h.nstates; s++) {
        const uint32_t *row = t->trans + ((size_t)s << t->shift);
        uint32_t *w = MUT32(r->trans) + map[s], n = 0, k = 0;
        EACH_RUN(row, n++)
        w[0] = n | (s < h.nspecial ? s : (uint32_t)NO_NUMBER) << 9;
        memset(w + 1, 0, (n + 1) / 2 * sizeof *w);
        EACH_RUN(row, w[1 + k / 2] |= c << (k % 2 * 16); w[1 + (n + 1) / 2 + k] = map[row[c] >> t->shift]; k++)
    }
#undef EACH_RUN
    rx_ctx_free(&x);
    *out = r;
    return RX_OK;
}

/* ---- loading -------------------------------------------------------------------------------- */

const void *rx_table_bytes(const rx_table *t, size_t *len) { *len = t->h->total; return t->h; }

size_t rx_table_write(const rx_table *t, rx_endian order, void *buf, size_t cap)
{
    const head *h = t->h;
    const uint32_t probe = 1;
    const bool little = *(const uint8_t *)&probe == 1, swap = order != RX_NATIVE && (order == RX_LITTLE) != little;
    if (cap < h->total) return h->total;
    memcpy(buf, h, h->total);
    if (!swap) return h->total;
    uint8_t *p = buf;
    const size_t words = sizeof *h, maps = words + 768 + accel_bytes(h);
    for (size_t i = sizeof h->magic; i < h->total; i = i + 4 == words ? maps : i + 4) {     /* maps are of bytes */
        uint32_t v;
        memcpy(&v, p + i, 4);
        v = __builtin_bswap32(v);
        memcpy(p + i, &v, 4);
    }
    return h->total;
}

static bool bit(const uint8_t *set, uint32_t i) { return set[i / 8] >> (i % 8) & 1; }

/* Checks all that the searches take for granted. valid: one bit per word of trans, zeroed. */
static bool valid_table(const rx_table *t, uint8_t *valid)
{
    const head *h = t->h;
    uint32_t at = 0;
    for (uint32_t s = 0; s < h->nstates; s++) {
        if (at >= h->ntrans) return false;
        valid[at / 8] |= (uint8_t)(1u << (at % 8));
        if ((at <= h->max_special) != (s < h->nspecial) || (at <= h->max_match) != (s < h->nmatch + 2)) return false;
        if (s < h->nspecial && ((s == h->first_accel && at != h->accel_id) || (s == h->first_start && at != h->start_id))) return false;
        if (s == 1 && at != t->quit_id) return false;
        if (!t->sparse) { at += 1u << h->shift; continue; }
        const uint32_t *w = t->trans + at, n = w[0] & RUNS;
        if (!n || h->ntrans - at < 1 + (n + 1) / 2 + n) return false;
        if (w[0] >> 9 != (s < h->nspecial ? s : (uint32_t)NO_NUMBER)) return false;
        for (uint32_t k = 1; k < n; k++) if (sparse_end(w, k) <= sparse_end(w, k - 1)) return false;
        if (sparse_end(w, n - 1) != h->ncls - 1) return false;
        at += 1 + (n + 1) / 2 + n;
    }
    if (at != h->ntrans) return false;
#define STATE(id) ((id) < h->ntrans && bit(valid, (id)))
    for (uint32_t s = 0, i = 0; s < h->nstates; s++) {
        uint32_t n = t->sparse ? t->trans[i] & RUNS : h->ncls;
        const uint32_t *to = t->trans + i + (t->sparse ? 1 + (n + 1) / 2 : 0);
        for (uint32_t k = 0; k < n; k++) if (!STATE(to[k]) || (s < 2 && to[k] != i)) return false;
        i += t->sparse ? 1 + (n + 1) / 2 + n : 1u << h->shift;
    }
    for (size_t i = 0; i < (size_t)h->rows * CTX_COUNT; i++) if (t->starts[i] != NIL && !STATE(t->starts[i])) return false;
#undef STATE
    for (uint32_t b = 0; b < 256; b++) if (t->cls[b] >= h->ncls - 1 || t->ctx[b] >= CTX_COUNT) return false;
    if (t->match_off[0] != 0 || t->match_off[h->nmatch] != h->npids) return false;
    for (uint32_t m = 0; m < h->nmatch; m++) if (t->match_off[m + 1] <= t->match_off[m]) return false;
    for (uint32_t i = 0; i < h->npids; i++) if (t->pids[i] >= h->npat) return false;
    return true;
}

/* With only the header checked, all parts are known to lie within the bytes. */
static rx_status load(const void *bytes, size_t len, bool check, rx_table **out)
{
    const head *h = bytes;
    *out = NULL;
    if ((uintptr_t)bytes % 4 || len < sizeof *h + 768 || memcmp(h->magic, magic, sizeof magic) || h->order != ORDER || h->version != VERSION) return RX_E_BAD_TABLE;
    if (h->first_accel > h->nspecial || h->nspecial > h->nstates) return RX_E_BAD_TABLE;
    if (h->total > len || sizeof *h + 768 + accel_bytes(h) + (uint64_t)total_words(h) * 4 != h->total) return RX_E_BAD_TABLE;
    if (h->ncls < 2 || h->ncls > 257 || h->nstates < 2 || h->nmatch > h->nstates - 2 || h->rows < 2 || h->edge >= CTX_COUNT) return RX_E_BAD_TABLE;
    if (h->flags & F_SPARSE ? h->shift != 0
        : h->shift > 9 || (1u << h->shift) < h->ncls || (uint64_t)h->nstates << h->shift != h->ntrans) return RX_E_BAD_TABLE;
    /* the order of states; valid_table checks that the ids agree with it */
    if (h->first_accel < 2 || h->nspecial < h->nmatch + 2 || h->first_start < h->nmatch + 2 || h->first_start > h->nspecial || h->first_accel > h->first_start) return RX_E_BAD_TABLE;
    if ((h->accel_id == NIL) != (h->first_accel == h->nspecial) || (h->start_id == NIL) != (h->first_start == h->nspecial)) return RX_E_BAD_TABLE;
    rx_table *t = calloc(1, sizeof *t);
    uint8_t *valid = check ? calloc(1, h->ntrans / 8 + 1) : NULL;
    if (!t || (check && !valid)) { free(t); free(valid); return RX_E_NOMEM; }
    attach(t, bytes);
    bool ok = !check || valid_table(t, valid);
    free(valid);
    if (!ok) { free(t); return RX_E_BAD_TABLE; }
    *out = t;
    return RX_OK;
}
rx_status rx_table_from_bytes(const void *bytes, size_t len, rx_table **out) { return load(bytes, len, true, out); }
rx_status rx_table_from_bytes_unchecked(const void *bytes, size_t len, rx_table **out) { return load(bytes, len, false, out); }
#endif
