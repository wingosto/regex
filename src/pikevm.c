/* The Pike VM: every NFA thread advances in lockstep, in priority order, each with its own capture
 * slots. Slow but complete: it handles everything, and is what the other engines are tested against.
 *
 * A thread is in one pattern only, so a row has the slots of one: the two of the match, then those of its groups. With slots
 * for all patterns in each row, a set of 3000 took gigabytes. */
#include "rx_int.h"

typedef struct { uint32_t sid, slot; size_t old; } frame;       /* slot != RX_INF: restore, else explore */

typedef struct { rx_sparse set; size_t *slots; } threads;

struct rx_pike {
    threads a, b;
    frame  *stack;
    size_t *scratch;            /* slots of a thread that is just starting */
    size_t  width;              /* of a row, at most */
    uint32_t *local;            /* slot -> place in the row; NULL for one pattern, where they are the same */
    uint32_t nstates;
    size_t  ids_room, slots_room, stack_room, local_room;           /* bytes */
};

rx_pike *rx_pike_new(rx_pike *old, const rx_nfa *nfa, size_t max_slots)
{
    const bool several = nfa->npat > 1 && max_slots;
    if (several) {
        size_t most = 2;
        for (uint32_t i = 0; i < nfa->npat; i++) if (nfa->ngroups[i] && 2 * (size_t)nfa->ngroups[i] > most) most = 2 * (size_t)nfa->ngroups[i];
        max_slots = most;
    }
    const size_t n = nfa->n, row = max_slots * sizeof(size_t);
    if (row && n > SIZE_MAX / 4 / row) { rx_pike_free(old); return NULL; }
    rx_pike *p = old ? old : calloc(1, sizeof *p);
    if (!p) return NULL;
    p->nstates = nfa->n;
    p->width = max_slots;
    uint32_t *ids = rx_fit(p->a.set.dense, &p->ids_room, 4 * n * sizeof *ids);
    size_t *slots = rx_fit(p->a.slots, &p->slots_room, (2 * n + 1) * row + 1);
    /* every state is explored once per step: one push per alternative, one per capture */
    p->stack = rx_fit(p->stack, &p->stack_room, ((size_t)nfa->nalts + nfa->n + nfa->ncaps + 1) * sizeof *p->stack);
    p->a.set.dense = ids;
    p->a.slots = slots;
    if (several) p->local = rx_fit(p->local, &p->local_room, nfa->nslots * sizeof *p->local);
    else { free(p->local); p->local = NULL; p->local_room = 0; }
    if (!ids || !slots || !p->stack || (several && !p->local)) { rx_pike_free(p); return NULL; }
    memset(ids, 0, 4 * n * sizeof *ids);                /* the sparse half is read before it is written */
    for (uint32_t i = 0; several && i < nfa->npat; i++) {
        p->local[2 * (size_t)i] = 0;
        p->local[2 * (size_t)i + 1] = 1;
        for (uint32_t k = 2; k < 2 * nfa->ngroups[i]; k++) p->local[nfa->slot_base[i] + k - 2] = k;
    }
    p->a.set.n = p->b.set.n = 0;
    p->a.set.sparse = ids + n;
    p->b.set.dense = ids + 2 * n;
    p->b.set.sparse = ids + 3 * n;
    p->b.slots = slots + n * max_slots;
    p->scratch = slots + 2 * n * max_slots;
    return p;
}

void rx_pike_free(rx_pike *p)
{
    if (!p) return;
    free(p->a.set.dense);
    free(p->a.slots);
    free(p->stack);
    free(p->local);
    free(p);
}

size_t rx_pike_memory(const rx_pike *p) { return sizeof *p + p->ids_room + p->slots_room + p->stack_room + p->local_room; }

static uint32_t seen_as(const uint8_t *p, size_t n)
{
    uint32_t cp;
    return !rx_utf8_decode(p, n, &cp) ? CTX_BAD : rx_uni_is_word(cp) ? CTX_WORD_U : 0;
}
uint32_t rx_look_before(const uint8_t *hay, size_t at)
{
    size_t s = at - 1;
    const size_t limit = at > 4 ? at - 4 : 0;
    while (s > limit && (hay[s] & 0xC0) == 0x80) s--;
    return seen_as(hay + s, at - s);
}
uint32_t rx_look_after(const uint8_t *hay, size_t len, size_t at) { return seen_as(hay + at, len - at); }

/* The slow half of rx_look_at: a Unicode word assertion next to a non-ASCII byte. */
static RX_COLD bool look_unicode(uint32_t look, const uint8_t *hay, size_t len, size_t at)
{
    return rx_look_uni(look, at > 0 ? rx_look_before(hay, at) : CTX_EDGE, at < len ? rx_look_after(hay, len, at) : CTX_EDGE);
}

bool rx_look_at(const rx_nfa *nfa, uint32_t look, const uint8_t *hay, size_t len, size_t at)
{
    uint32_t before = CTX_EDGE, after = CTX_EDGE;
    if (at > 0) {
        if (look >= RX_L_WORD_U && hay[at - 1] >= 0x80) return look_unicode(look, hay, len, at);
        before = nfa->ctx[hay[at - 1]];
    }
    if (at < len) {
        if (look >= RX_L_WORD_U && hay[at] >= 0x80) return look_unicode(look, hay, len, at);
        after = nfa->ctx[hay[at]];
    }
    return rx_look_ok(look, before, after);
}

bool rx_look_matches(rx_look look, uint8_t term, const void *hay, size_t len, size_t at)
{
    const uint8_t *h = hay;
    if ((unsigned)look >= RX_L_COUNT || at > len) return false;
    bool ascii = (!at || h[at - 1] < 0x80) && (at == len || h[at] < 0x80);
    if (look >= RX_L_WORD_U && !ascii) return look_unicode(look, h, len, at);
    return rx_look_ok(look, at ? rx_byte_ctx(h[at - 1], term) : CTX_EDGE, at < len ? rx_byte_ctx(h[at], term) : CTX_EDGE);
}

bool rx_looks_match(uint32_t looks, uint8_t term, const void *hay, size_t len, size_t at)
{
    for (; looks; looks &= looks - 1) if (!rx_look_matches((rx_look)__builtin_ctz(looks), term, hay, len, at)) return false;
    return true;
}

static inline void copy_slots(size_t *restrict d, const size_t *restrict s, size_t n)
{
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

/* Adds sid and all it reaches without consuming a byte to t, highest priority first. `slots` is
 * modified along each path and is back to its original contents on return. width: of a row, as the caller wants
 * it; nslots: the slots below that count. */
static inline __attribute__((always_inline)) void closure_in(frame *restrict stack, const rx_nfa *nfa, threads *t, const rx_input *in, size_t at,
                                                             uint32_t sid, size_t *slots, size_t nslots, size_t width, const uint32_t *local)
{
    const rx_nstate *const st = nfa->st;
    const uint32_t *const alts = nfa->alts;
    size_t sp = 0;
    stack[sp++] = (frame){sid, RX_INF, 0};
    while (sp) {
        frame f = stack[--sp];
        if (f.slot != RX_INF) { slots[f.slot] = f.old; continue; }
        sid = f.sid;
        while (rx_sparse_add(&t->set, sid)) {
            const rx_nstate *s = &st[sid];
            switch (s->kind) {
            case RX_N_LOOK:
                if (!rx_look_at(nfa, s->look, in->hay, in->len, at)) goto next;
                sid = s->next;
                break;
            case RX_N_BIN:
                stack[sp++] = (frame){s->arg, RX_INF, 0};
                sid = s->next;
                break;
            case RX_N_UNION:
                for (uint32_t k = s->arg; k-- > 1;) stack[sp++] = (frame){alts[s->next + k], RX_INF, 0};
                sid = alts[s->next];
                break;
            case RX_N_CAP:
                if (s->arg < nslots) {
                    const uint32_t k = local ? local[s->arg] : s->arg;
                    stack[sp++] = (frame){0, k, slots[k]};
                    slots[k] = at;
                }
                sid = s->next;
                break;
            default:
                copy_slots(t->slots + (size_t)sid * width, slots, width);
                goto next;
            }
        }
    next:;
    }
}
static void closure(frame *restrict stack, const rx_nfa *nfa, threads *t, const rx_input *in, size_t at, uint32_t sid, size_t *slots, size_t nslots)
{
    closure_in(stack, nfa, t, in, at, sid, slots, nslots, nslots, NULL);
}
static void closure_of(frame *restrict stack, const rx_nfa *nfa, threads *t, const rx_input *in, size_t at, uint32_t sid, size_t *slots, size_t nslots,
                       size_t width, const uint32_t *local)
{
    closure_in(stack, nfa, t, in, at, sid, slots, nslots, width, local);
}

/* The row of a match, to where the slots of its pattern are. Those of the others are left as they were: nobody reads them. */
static void spread(const rx_nfa *nfa, size_t *restrict slots, size_t nslots, const size_t *restrict row, uint32_t pattern)
{
    slots[2 * (size_t)pattern] = row[0];
    slots[2 * (size_t)pattern + 1] = row[1];
    if (nslots > 2 * (size_t)nfa->npat) for (uint32_t k = 2; k < 2 * nfa->ngroups[pattern]; k++) slots[nfa->slot_base[pattern] + k - 2] = row[k];
}

static inline uint32_t step(const rx_nfa *nfa, const rx_nstate *s, uint8_t b)
{
    if (s->kind == RX_N_RANGE) return b >= s->lo && b <= s->hi ? s->next : RX_INF;
    const rx_trans *t = nfa->trans + s->next;
    for (uint32_t k = 0; k < s->arg && t[k].lo <= b; k++) if (b <= t[k].hi) return t[k].next;
    return RX_INF;
}

bool rx_pike_search(rx_pike *p, const rx_nfa *nfa, const rx_input *in, uint32_t start_state, bool all,
                    const rx_prefilter *pf, size_t *slots, size_t nslots, size_t *end, uint32_t *pattern)
{
    if (in->start > in->end) return false;
    bool anchored = in->anchored || nfa->start == nfa->start_unanchored, found = false;
    if (start_state == RX_INF) start_state = nfa->start;
    if (anchored || (pf && pf->kind == PF_NONE)) pf = NULL;
    threads *cur = &p->a, *nxt = &p->b;
    cur->set.n = nxt->set.n = 0;
    /* nslots: none, those of the matches, or all */
    const bool several = nfa->npat > 1 && nslots;
    const size_t width = !several ? nslots : nslots > 2 * (size_t)nfa->npat ? p->width : 2;
    for (size_t i = 0; i < width; i++) p->scratch[i] = RX_NONE;
    for (size_t at = in->start; at <= in->end; at++) {
        if (!cur->set.n) {
            if ((found && !all) || (anchored && at > in->start)) break;
            if (pf && (at = rx_pf_start(pf, in->hay, at, in->end)) == RX_NONE) break;
        }
        /* a new thread starts at every position, below all others in priority, until one matches */
        if ((!found || all) && (!anchored || at == in->start)) {
            if (several) closure_of(p->stack, nfa, cur, in, at, start_state, p->scratch, nslots, width, p->local);
            else closure(p->stack, nfa, cur, in, at, start_state, p->scratch, nslots);
        }
        for (uint32_t i = 0; i < cur->set.n; i++) {
            uint32_t sid = cur->set.dense[i];
            const rx_nstate *s = &nfa->st[sid];
            size_t *row = cur->slots + (size_t)sid * width;
            if (s->kind == RX_N_MATCH) {
                if (several) spread(nfa, slots, nslots, row, s->arg);
                else copy_slots(slots, row, nslots);
                found = true;
                *end = at;
                *pattern = s->arg;
                if (!all) break;                /* cuts off every thread of lower priority */
            } else if (s->kind <= RX_N_SPARSE && at < in->end) {
                uint32_t to = step(nfa, s, in->hay[at]);
                if (to == RX_INF) continue;
                if (several) closure_of(p->stack, nfa, nxt, in, at + 1, to, row, nslots, width, p->local);
                else closure(p->stack, nfa, nxt, in, at + 1, to, row, nslots);
            }
        }
        if (found && in->earliest) break;
        threads *t = cur; cur = nxt; nxt = t;
        nxt->set.n = 0;
    }
    return found;
}

size_t rx_pike_which(rx_pike *p, const rx_nfa *nfa, const rx_input *in, bool all, bool utf8_empty,
                     uint8_t *matched, size_t npatterns)
{
    size_t count = 0;
    memset(matched, 0, npatterns);
    if (in->start > in->end) return 0;
    bool anchored = in->anchored || nfa->start == nfa->start_unanchored;
    threads *cur = &p->a, *nxt = &p->b;
    cur->set.n = nxt->set.n = 0;
    for (size_t at = in->start; at <= in->end; at++) {
        if (!cur->set.n && ((count && !all) || (anchored && at > in->start))) break;
        if ((!count || all) && (!anchored || at == in->start))
            closure(p->stack, nfa, cur, in, at, in->anchored ? rx_nfa_start_for(nfa, in) : nfa->start, p->scratch, 0);
        for (uint32_t i = 0; i < cur->set.n; i++) {
            const rx_nstate *s = &nfa->st[cur->set.dense[i]];
            if (s->kind == RX_N_MATCH) {
                if (utf8_empty && at < in->len && (in->hay[at] & 0xC0) == 0x80) continue;
                count += !matched[s->arg];
                matched[s->arg] = 1;
                if (!all) break;
            } else if (s->kind <= RX_N_SPARSE && at < in->end) {
                uint32_t to = step(nfa, s, in->hay[at]);
                if (to != RX_INF) closure(p->stack, nfa, nxt, in, at + 1, to, p->scratch, 0);
            }
        }
        if (count == npatterns || (in->earliest && count)) break;
        threads *t = cur; cur = nxt; nxt = t;
        nxt->set.n = 0;
    }
    return count;
}
