/* Two engines that find capture groups faster than the Pike VM, when they apply. */
#include "rx_int.h"

/* ---- one-pass DFA --------------------------------------------------------------------------- */
#if RX_WITH_ONEPASS

/* For patterns where, anchored, the next byte always decides which way to go: then one thread is
 * enough, and a DFA whose transitions say which slots to set does the job. Each of its states is one
 * NFA state. A transition packs all there is to know:
 *     bits 0..20 the next state   21 a match here beats going on   22..31 assertions   32..63 slots
 * There are too many kinds of assertions for 10 bits, so that is an index into a list of sets. */
#define OP_NEXT  0x1FFFFFu
#define OP_WINS  ((uint64_t)1 << 21)
enum { OP_LOOKS = 22, OP_SLOTS = 32, OP_MAXSLOTS = 32, OP_SETS = 1024 };

typedef struct {
    const rx_nfa *nfa;
    rx_onepass o;
    uint64_t *tab, *mat;
    size_t    cap, limit;               /* states */
    uint32_t *ids, *todo, ntodo;        /* ids: NFA state -> ours */
    uint32_t *sets, nsets;              /* of assertions; [0]: none */
    bool      all;
} B;

/* Slots and assertions as they go into a transition. While following epsilons, the assertions are a set
 * in the low bits instead. */
static bool op_pack(B *b, uint64_t eps, uint64_t *out)
{
    uint32_t set = (uint32_t)eps, i = 0;
    while (i < b->nsets && b->sets[i] != set) i++;
    if (i == OP_SETS) return false;
    if (i == b->nsets) b->sets[b->nsets++] = set;
    *out = (eps >> OP_SLOTS << OP_SLOTS) | (uint64_t)i << OP_LOOKS;
    return true;
}

/* Ours for an NFA state, making it if need be. 0: too many. */
static uint32_t op_state(B *b, uint32_t nfa_state)
{
    if (b->ids[nfa_state]) return b->ids[nfa_state];
    if (b->o.n >= b->limit || b->o.n >= OP_NEXT) return 0;
    if (b->o.n >= b->cap) {
        size_t cap = b->cap * 2;
        uint64_t *t = realloc(b->tab, (cap << b->o.shift) * sizeof *t);
        if (!t) return 0;
        b->tab = t;
        uint64_t *m = realloc(b->mat, cap * sizeof *m);
        if (!m) return 0;
        b->mat = m;
        b->cap = cap;
    }
    uint32_t s = b->o.n++;
    memset(b->tab + ((size_t)s << b->o.shift), 0, sizeof *b->tab << b->o.shift);
    b->mat[s] = 0;
    b->todo[b->ntodo++] = nfa_state;
    return b->ids[nfa_state] = s;
}

static bool op_trans(B *b, uint32_t from, uint32_t lo, uint32_t hi, uint32_t next, uint64_t eps, bool matched)
{
    uint32_t to = op_state(b, next);
    if (!to) return false;
    uint64_t t;
    if (!op_pack(b, eps, &t)) return false;
    t |= to | (matched && !b->all ? OP_WINS : 0);
    for (uint32_t c = b->nfa->cls[lo]; c <= b->nfa->cls[hi]; c++) {
        uint64_t *p = &b->tab[((size_t)from << b->o.shift) + c];
        if (*p && *p != t) return false;                /* two ways to go: not one-pass */
        *p = t;
    }
    return true;
}

/* Works out all transitions of one state: the paths through epsilons must not meet. */
static bool op_expand(B *b, uint32_t nfa_state, rx_sparse *seen, uint32_t *stack, uint64_t *eps)
{
    const rx_nfa *nfa = b->nfa;
    const uint32_t from = b->ids[nfa_state], implicit = 2 * nfa->npat;
    size_t sp = 0;
    bool matched = false;
    seen->n = 0;
#define PUSH(s, e) do { if (!rx_sparse_add(seen, (s))) return false; stack[sp] = (s); eps[sp++] = (e); } while (0)
    PUSH(nfa_state, 0);
    while (sp) {
        const rx_nstate *s = &nfa->st[stack[--sp]];
        uint64_t e = eps[sp];
        switch (s->kind) {
        case RX_N_RANGE: if (!op_trans(b, from, s->lo, s->hi, s->next, e, matched)) return false; break;
        case RX_N_SPARSE:
            for (const rx_trans *t = nfa->trans + s->next, *z = t + s->arg; t < z; t++)
                if (!op_trans(b, from, t->lo, t->hi, t->next, e, matched)) return false;
            break;
        case RX_N_LOOK: PUSH(s->next, e | (uint64_t)1 << s->look); break;
        case RX_N_BIN: PUSH(s->arg, e); PUSH(s->next, e); break;
        case RX_N_UNION: for (uint32_t k = s->arg; k-- > 0;) PUSH(nfa->alts[s->next + k], e); break;
        case RX_N_CAP: PUSH(s->next, s->arg < implicit ? e : e | (uint64_t)1 << (OP_SLOTS + s->arg - implicit)); break;
        case RX_N_MATCH:
            if (matched) return false;
            matched = true;
            if (!op_pack(b, e, &b->mat[from])) return false;
            b->mat[from] |= s->arg + 1;
            break;
        default: break;
        }
    }
#undef PUSH
    return true;
}

/* The runs: of states where nothing happens on the way, that is no match that could be the last one but with assertions, nor one that ends the search. */
static void op_runs(rx_ctx *x, const rx_nfa *nfa, rx_onepass *o)
{
    uint8_t (*const run)[16] = rx_alloc(x, o->n * sizeof *run), *const any = rx_alloc(x, o->n);
    memset(run, 0, o->n * sizeof *run);
    for (uint32_t s = 0; s < o->n; s++) {
        uint32_t n = 0;
        for (uint32_t b = 0; s && b < 0x80; b++)
            if (o->tab[((size_t)s << o->shift) + nfa->cls[b]] == s) { run[s][b & 15] |= (uint8_t)(1u << (b >> 4)); n++; }
        any[s] = n > 1 && !(o->mat[s] >> OP_LOOKS & (OP_SETS - 1));
    }
    o->runs = (const uint8_t (*)[16])run;
    o->any_run = any;
}
/* False: not one-pass, too large, or out of memory; in any case the caller does without. */
bool rx_onepass_build(rx_ctx *x, const rx_nfa *nfa, bool only_patterns, bool all, size_t limit, rx_onepass *out)
{
    if (nfa->nslots - 2 * (size_t)nfa->npat > OP_MAXSLOTS || nfa->npat >= OP_NEXT || !nfa->npat) return false;
    B b = {.nfa = nfa, .cap = 8, .nsets = 1, .all = all};
    while ((1u << b.o.shift) < nfa->nclasses) b.o.shift++;
    b.limit = limit / (sizeof *b.tab << b.o.shift);
    size_t need = 2;                                    /* at most: a state for each that something leads to */
    for (uint32_t i = 0; i < nfa->n; i++) need += nfa->st[i].kind <= RX_N_SPARSE;
    need += nfa->npat;
    if (b.cap < need) b.cap = need < b.limit + 1 ? need : b.limit + 1;
    b.o.n = 1;                                          /* 0 is dead */
    b.tab = malloc((b.cap << b.o.shift) * sizeof *b.tab);
    b.mat = malloc(b.cap * sizeof *b.mat);
    const size_t n = nfa->n, nstack = n + nfa->nalts + 1;
    uint32_t *mem = calloc(4 * n + nstack + OP_SETS, sizeof *mem);
    uint64_t *eps = malloc(nstack * sizeof *eps);
    bool ok = b.tab && b.mat && mem && eps;
    if (ok) {
        memset(b.tab, 0, sizeof *b.tab << b.o.shift);
        b.mat[0] = 0;
        b.ids = mem;
        b.todo = mem + n;
        b.sets = mem + 4 * n + nstack;
        rx_sparse seen = {mem + 2 * n, mem + 3 * n, 0};
        if (!only_patterns) ok = (b.o.start = op_state(&b, nfa->start)) != 0;
        for (uint32_t p = 0; ok && p < nfa->npat; p++) ok = op_state(&b, nfa->pat_start[p]) != 0;
        while (ok && b.ntodo) ok = op_expand(&b, b.todo[--b.ntodo], &seen, mem + 4 * n, eps);
    }
    rx_jmp outer;
    memcpy(&outer, &x->fail, sizeof outer);
    if (rx_setjmp(x->fail)) {                           /* what is below ran out of memory */
        free(b.tab); free(b.mat); free(mem); free(eps);
        memcpy(&x->fail, &outer, sizeof outer);
        x->err = (rx_error){0};
        return false;
    }
    if (ok) {
        uint64_t *tab = rx_alloc(x, ((size_t)b.o.n << b.o.shift) * sizeof *tab), *mat = rx_alloc(x, b.o.n * sizeof *mat);
        uint32_t *starts = rx_alloc(x, nfa->npat * sizeof *starts), *sets = rx_alloc(x, b.nsets * sizeof *sets);
        memcpy(sets, b.sets, b.nsets * sizeof *sets);
        b.o.looks = sets;
        memcpy(tab, b.tab, ((size_t)b.o.n << b.o.shift) * sizeof *tab);
        memcpy(mat, b.mat, b.o.n * sizeof *mat);
        for (uint32_t p = 0; p < nfa->npat; p++) starts[p] = b.ids[nfa->pat_start[p]];
        b.o.tab = tab;
        b.o.mat = mat;
        b.o.pat_start = starts;
        op_runs(x, nfa, &b.o);
        *out = b.o;
    }
    memcpy(&x->fail, &outer, sizeof outer);
    free(b.tab); free(b.mat); free(mem); free(eps);
    return ok;
}

/* The end of a run, if it is within 16 bytes, else some place in it. */
static inline size_t op_stay(const rx_onepass *o, uint32_t s, const uint8_t *hay, size_t at, size_t stop)
{
    while (stop - at >= 16) {
        const uint32_t out = rx_run_exits(o->runs[s], hay + at);
        if (RX_LIKELY(out)) return at + (size_t)__builtin_ctz(out);
        at += 16;
    }
    return at;
}

static inline bool looks_ok(const rx_onepass *o, const rx_nfa *nfa, uint64_t t, const rx_input *in, size_t at)
{
    const uint32_t set = (uint32_t)t >> OP_LOOKS;
    if (RX_LIKELY(!set)) return true;           /* [0]: none */
    uint32_t looks = o->looks[set];
    for (; looks; looks &= looks - 1) if (!rx_look_at(nfa, (uint32_t)__builtin_ctz(looks), in->hay, in->len, at)) return false;
    return true;
}
/* There are few of them, mostly two or four: the compiler would call memset and memcpy, which takes longer than all the rest of a short match.
 * n is even, being the slots of whole groups. */
static inline void no_slots(size_t *restrict d, size_t n)
{
    static const rx_v16 none = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    for (size_t i = 0; i < n; i += 2) { memcpy(d + i, &none, sizeof none); __asm__("" : : : "memory"); }
}
static inline void copy_slots(size_t *restrict d, const size_t *restrict s, size_t n)
{
    for (size_t i = 0; i < n; i += 2) { rx_v16 x; memcpy(&x, s + i, sizeof x); memcpy(d + i, &x, sizeof x); __asm__("" : : : "memory"); }
}
static inline void set_slots(size_t *restrict slots, uint64_t t, size_t at)
{
    for (uint32_t s = (uint32_t)(t >> OP_SLOTS); s; s &= s - 1) slots[__builtin_ctz(s)] = at;
}

/* The search is anchored whatever `in` says. slots: all nfa->nslots of them. */
bool rx_onepass_search(const rx_onepass *o, const rx_nfa *nfa, const rx_input *in, uint32_t start,
                       size_t *restrict slots, size_t *end, uint32_t *pattern)
{
    const uint8_t *const hay = in->hay;
    const uint64_t *const tab = o->tab;
    const size_t implicit = 2 * (size_t)nfa->npat, nex = nfa->nslots - implicit;
    size_t ex[OP_MAXSLOTS];
    bool found = false;
    uint32_t s = start;
    for (size_t i = 0; i < nfa->nslots; i++) slots[i] = RX_NONE;
    no_slots(ex, nex);
    for (size_t at = in->start;; at++) {
        if (o->any_run[s] && !in->earliest) at = op_stay(o, s, hay, at, in->end);
        uint64_t t = at < in->end ? tab[((size_t)s << o->shift) + nfa->cls[hay[at]]] : 0;
        uint64_t m = o->mat[s];
        if (m && looks_ok(o, nfa, m, in, at)) {
            found = true;
            *end = at;
            *pattern = (uint32_t)(m & OP_NEXT) - 1;
            copy_slots(slots + implicit, ex, nex);
            set_slots(slots + implicit, m, at);
            if (in->earliest || (t & OP_WINS)) break;
        }
        if (!t || !looks_ok(o, nfa, t, in, at)) break;
        set_slots(ex, t, at);
        s = (uint32_t)(t & OP_NEXT);
    }
    if (found) { slots[2 * (size_t)*pattern] = in->start; slots[2 * (size_t)*pattern + 1] = *end; }
    return found;
}

/* The same from `from`, but no further than lim, unless there is a match by then. *reach: how far it came. Leaves the slots
 * alone if there is none. By itself, as the limit costs the other one several percent. */
static inline __attribute__((always_inline)) bool op_run(const rx_onepass *o, const rx_nfa *nfa, const rx_input *in, uint32_t start, size_t from, size_t lim,
                                                         size_t *restrict slots, size_t *restrict reach, size_t *restrict end, uint32_t *restrict pattern)
{
    const uint8_t *const hay = in->hay, *const cls = nfa->cls;
    const uint64_t *const tab = o->tab, *const mat = o->mat;
    const uint32_t shift = o->shift;
    const size_t implicit = 2 * (size_t)nfa->npat, nex = nfa->nslots - implicit;
    size_t ex[OP_MAXSLOTS], at = from;
    const size_t stop = in->end;
    bool found = false;
    uint32_t s = start;
    no_slots(ex, nex);
    for (;; at++) {
        if (o->any_run[s] && !in->earliest && at < lim) at = op_stay(o, s, hay, at, lim);
        const uint64_t m = mat[s];
        const bool hit = m && looks_ok(o, nfa, m, in, at);
        if (hit) lim = stop;
        const uint64_t t = at < lim ? tab[((size_t)s << shift) + cls[hay[at]]] : 0;
        if (hit) {
            found = true;
            *end = at;
            *pattern = (uint32_t)(m & OP_NEXT) - 1;
            copy_slots(slots + implicit, ex, nex);
            set_slots(slots + implicit, m, at);
            if (in->earliest || (t & OP_WINS)) break;
        }
        if (!t || !looks_ok(o, nfa, t, in, at)) break;
        set_slots(ex, t, at);
        s = (uint32_t)(t & OP_NEXT);
    }
    *reach = at;
    if (found) { slots[2 * (size_t)*pattern] = from; slots[2 * (size_t)*pattern + 1] = *end; }
    return found;
}

/* This measured slower than the DFA and then the groups when there is a lot to pass over and nothing fast to do that with.
 * Probably as the processor can then look for the next match while it is still placing the groups; here it has to wait for the end. */
enum { OP_NEAR = 16 };

int rx_onepass_hop(const rx_onepass *o, const rx_nfa *nfa, const rx_input *in, uint32_t start, const rx_prefilter *pf, rx_luck *luck,
                   size_t *restrict slots, size_t *from, size_t *end, uint32_t *pattern)
{
    const uint8_t *const hay = in->hay;
    const uint64_t *const row = o->tab + ((size_t)start << o->shift);
    const bool empty = o->mat[start] != 0;            /* an empty match is possible */
    const size_t stop = in->end;
    size_t p = in->start, left = HOP_WASTE;
    *from = p;
    if (pf->kind == PF_NONE) pf = NULL;
    for (;; p++) {
        if (pf) { if (p >= stop || (p = rx_pf_start(pf, hay, p, stop)) == RX_NONE) return DFA_NOMATCH; }
        else if (!empty) while (p < stop && !row[nfa->cls[hay[p]]]) p++;
        if (p > stop || (p == stop && !empty)) return DFA_NOMATCH;
        *from = p;
        const size_t lim = stop - p > left ? p + left : stop;
        size_t reach;
        if (op_run(o, nfa, in, start, p, lim, slots, &reach, end, pattern)) {
            if (pf || p - in->start <= OP_NEAR) rx_lucky(luck); else rx_unlucky(luck);
            return DFA_MATCH;
        }
        const size_t waste = reach - p + 1;
        if (reach == lim && lim < stop) break;
        if (waste > 2) { if (waste >= left) break; left -= waste; }
        else if (!--left) break;
    }
    rx_unlucky(luck);
    return DFA_UNSURE;
}

#endif
/* ---- bounded backtracker -------------------------------------------------------------------- */
#if RX_WITH_BACKTRACK

/* Depth-first search that never tries the same NFA state at the same place twice, which keeps it
 * linear. It needs a bit for each such pair, so it is only for short texts. */
typedef struct { uint32_t sid, slot; size_t at; } frame;        /* slot != RX_INF: at is its old value */

struct rx_back { uint64_t *visited; size_t bits; frame *stack; size_t visited_room, stack_room; };    /* the rooms are what there is so far */
enum { FIRST_STACK = 64, STACK = 8192 };

rx_back *rx_back_new(rx_back *old, size_t limit)
{
    rx_back *b = old ? old : calloc(1, sizeof *b);
    if (!b) return NULL;
    if (!limit) limit = RX_BACK_LIMIT;
    if (limit < 8) limit = 8;
    b->bits = limit > SIZE_MAX / 16 ? SIZE_MAX / 2 : limit / 8 * 64;
    b->stack = rx_fit(b->stack, &b->stack_room, FIRST_STACK * sizeof *b->stack);
    if (!b->stack) { rx_back_free(b); return NULL; }
    return b;
}
static RX_COLD bool deeper(rx_back *b)
{
    if (b->stack_room >= STACK * sizeof *b->stack) return false;
    frame *const p = realloc(b->stack, 2 * b->stack_room);
    if (!p) return false;
    b->stack = p;
    b->stack_room *= 2;
    return true;
}
/* Room for n more, with sp in use; else the search has to give up. */
#define ROOM(n) do { while (RX_UNLIKELY(cap - sp < (n))) { if (!deeper(b)) return RX_GAVE_UP; stack = b->stack; cap = b->stack_room / sizeof *stack; } } while (0)
void rx_back_free(rx_back *b) { if (b) { free(b->visited); free(b->stack); free(b); } }

size_t rx_back_max_len(const rx_back *b, const rx_nfa *nfa) { size_t n = b->bits / nfa->n; return n ? n - 1 : 0; }
size_t rx_backtrack_limit(const rx_nfa *nfa, size_t len) { return len >= SIZE_MAX / 2 / nfa->n - 64 ? SIZE_MAX : ((len + 1) * nfa->n + 63) / 64 * 8; }
size_t rx_back_memory(const rx_back *b) { return sizeof *b + b->visited_room + b->stack_room; }

/* start as for the Pike VM. RX_GAVE_UP: the text is too long, or it would take too much stack. */
int rx_back_search(rx_back *b, const rx_nfa *nfa, const rx_input *in, uint32_t start, const rx_prefilter *pf,
                   size_t *restrict slots, size_t nslots, size_t *end, uint32_t *pattern)
{
    const uint8_t *const hay = in->hay;
    const size_t len = in->end - in->start;
    frame *stack = b->stack;
    size_t cap = b->stack_room / sizeof *stack;
    if (len >= b->bits / nfa->n) return RX_GAVE_UP;
    const size_t bytes = ((len + 1) * nfa->n + 63) / 64 * 8;
    if (!(b->visited = rx_fit(b->visited, &b->visited_room, bytes))) return RX_GAVE_UP;
    uint64_t *const visited = b->visited;
    memset(visited, 0, bytes);
    for (size_t i = 0; i < nslots; i++) slots[i] = RX_NONE;
    const bool anchored = in->anchored || nfa->start == nfa->start_unanchored;
    if (start == RX_INF) start = nfa->start;
    if (anchored || (pf && pf->kind == PF_NONE)) pf = NULL;
    for (size_t from = in->start; from <= in->end; from++) {
        if (pf && (from = rx_pf_start(pf, hay, from, in->end)) == RX_NONE) return RX_NOMATCH;
        size_t sp = 0;
        stack[sp++] = (frame){start, RX_INF, from};
        while (sp) {
            frame f = stack[--sp];
            if (f.slot != RX_INF) { slots[f.slot] = f.at; continue; }
            uint32_t sid = f.sid;
            size_t at = f.at;
            for (;;) {
                size_t bit = (at - in->start) * nfa->n + sid;
                if (visited[bit / 64] >> (bit % 64) & 1) break;
                visited[bit / 64] |= (uint64_t)1 << (bit % 64);
                const rx_nstate *s = &nfa->st[sid];
                switch (s->kind) {
                case RX_N_RANGE:
                    if (at == in->end || hay[at] < s->lo || hay[at] > s->hi) goto dead;
                    at++;
                    sid = s->next;
                    continue;
                case RX_N_SPARSE: {
                    if (at == in->end) goto dead;
                    const uint8_t c = hay[at];
                    const rx_trans *t = nfa->trans + s->next, *z = t + s->arg;
                    while (t < z && t->hi < c) t++;
                    if (t == z || t->lo > c) goto dead;
                    at++;
                    sid = t->next;
                    continue;
                }
                case RX_N_LOOK:
                    if (!rx_look_at(nfa, s->look, hay, in->len, at)) goto dead;
                    sid = s->next;
                    continue;
                case RX_N_BIN:
                    ROOM(1);
                    stack[sp++] = (frame){s->arg, RX_INF, at};
                    sid = s->next;
                    continue;
                case RX_N_UNION:
                    ROOM(s->arg);
                    for (uint32_t k = s->arg; k-- > 1;) stack[sp++] = (frame){nfa->alts[s->next + k], RX_INF, at};
                    sid = nfa->alts[s->next];
                    continue;
                case RX_N_CAP:
                    if (s->arg < nslots) {
                        ROOM(1);
                        stack[sp++] = (frame){0, s->arg, slots[s->arg]};
                        slots[s->arg] = at;
                    }
                    sid = s->next;
                    continue;
                case RX_N_MATCH: *end = at; *pattern = s->arg; return RX_MATCH;
                default: goto dead;
                }
            }
        dead:;
        }
        if (anchored) break;
    }
    return RX_NOMATCH;
}
#endif
