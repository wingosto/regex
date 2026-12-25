/* HIR -> Thompson NFA over bytes, forwards or reversed.
 *
 * States are built as fragments whose dangling ends are patched, with explicit empty states where
 * that is convenient; finish() then drops the empties and packs what is left. The order of a union's
 * alternatives is the match priority, and every construction here has to preserve it. The same states
 * can be had from outside, at the end of this file. */
#include "rx_int.h"

enum { B_EMPTY = RX_N_FAIL + 1, B_UNION_REV };     /* builder-only kinds */
#define NIL UINT32_MAX

typedef struct { uint8_t kind, lo, hi, look; uint32_t next, arg, head, tail; } bstate;
typedef struct { uint32_t to, next; uint8_t lo, hi; } bedge;     /* of a union or a sparse state */
typedef struct { uint32_t start, end; } frag;

typedef struct { uint32_t next; uint8_t lo, hi; } utrans;
typedef struct { utrans *t; size_t n, cap; rx_byte_range last; bool has_last; } unode;

enum { UCACHE = 1024, UCACHE_SHRINK = 1 << 14 };        /* a hint, not a guarantee: collisions overwrite */

typedef struct {
    rx_ctx *x;
    const rx_nfa_opts *o;
    bstate *st;  size_t n, cap;
    bedge  *ed;  size_t ne, ecap;
    uint32_t pattern;
    unode   u[5];                               /* path of the UTF-8 sequence being added */
    size_t  nu;
    uint32_t *ucache, nucache;                  /* hash -> sparse state */
    size_t  ucache_floor;                       /* states below this belong to other classes */
    struct { const rx_hir *h; size_t at, n, eat, ne; frag f; } done[4];     /* classes, and the states and edges they became */
    uint32_t ndone;
} B;

static uint32_t add(B *b, uint32_t kind)
{
    if (b->n >= b->cap) b->st = rx_grow(b->x, b->st, b->n, &b->cap, sizeof *b->st);
    if (b->n * sizeof(rx_nstate) + b->ne * sizeof(rx_trans) > b->o->size_limit || b->n >= NIL / 2)
        rx_fail(b->x, RX_E_TOO_BIG, 0, 0);
    b->st[b->n] = (bstate){.kind = (uint8_t)kind, .next = NIL, .head = NIL, .tail = NIL};
    return (uint32_t)b->n++;
}

static void add_edge(B *b, uint32_t s, uint32_t to, uint8_t lo, uint8_t hi)
{
    if (b->ne >= b->ecap) b->ed = rx_grow(b->x, b->ed, b->ne, &b->ecap, sizeof *b->ed);
    uint32_t e = (uint32_t)b->ne++;
    b->ed[e] = (bedge){to, NIL, lo, hi};
    if (b->st[s].tail == NIL) b->st[s].head = e; else b->ed[b->st[s].tail].next = e;
    b->st[s].tail = e;
    b->st[s].arg++;
}

static void patch(B *b, uint32_t from, uint32_t to)
{
    switch (b->st[from].kind) {
    case RX_N_UNION: case B_UNION_REV: add_edge(b, from, to, 0, 0); break;
    case RX_N_MATCH: case RX_N_FAIL: break;
    default: b->st[from].next = to; break;
    }
}

static uint32_t add_union(B *b, bool greedy) { return add(b, greedy ? RX_N_UNION : B_UNION_REV); }

static frag c_range(B *b, uint8_t lo, uint8_t hi)
{
    uint32_t s = add(b, RX_N_RANGE);
    b->st[s].lo = lo;
    b->st[s].hi = hi;
    return (frag){s, s};
}
static frag c_empty(B *b) { uint32_t s = add(b, B_EMPTY); return (frag){s, s}; }

/* ---- UTF-8 ---------------------------------------------------------------------------------- */

/* Forward classes become a minimal automaton: the sequences arrive in order, so once the path moves
 * on from a node the node is final and can be shared with any equal one (Daciuk et al.). */
static void unode_freeze_last(B *b, unode *u, uint32_t next)
{
    if (!u->has_last) return;
    if (u->n >= u->cap) u->t = rx_grow(b->x, u->t, u->n, &u->cap, sizeof *u->t);
    u->t[u->n++] = (utrans){next, u->last.lo, u->last.hi};
    u->has_last = false;
}

static uint32_t unode_compile(B *b, const unode *u)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < u->n; i++)
        h = (((h ^ u->t[i].lo) * 16777619u ^ u->t[i].hi) * 16777619u ^ u->t[i].next) * 16777619u;
    uint32_t *slot = &b->ucache[(h ^ h >> 16) & (b->nucache - 1)];
    if (*slot >= b->ucache_floor && *slot < b->n && b->st[*slot].kind == RX_N_SPARSE && b->st[*slot].arg == u->n) {
        uint32_t e = b->st[*slot].head;
        size_t i = 0;
        while (i < u->n && b->ed[e].to == u->t[i].next && b->ed[e].lo == u->t[i].lo && b->ed[e].hi == u->t[i].hi) {
            e = b->ed[e].next;
            i++;
        }
        if (i == u->n) return *slot;
    }
    uint32_t s = add(b, RX_N_SPARSE);
    for (size_t i = 0; i < u->n; i++) add_edge(b, s, u->t[i].next, u->t[i].lo, u->t[i].hi);
    return *slot = s;
}

static void upath_compile(B *b, size_t from, uint32_t target)
{
    uint32_t next = target;
    while (from + 1 < b->nu) {
        unode *u = &b->u[--b->nu];
        unode_freeze_last(b, u, next);
        next = unode_compile(b, u);
    }
    unode_freeze_last(b, &b->u[b->nu - 1], next);
}

/* RX_SHRINK: reversed classes made deterministic, from nodes that are shared when equal, like the forward ones.
 * Upstream sorts the sequences for that with what it calls a range trie. Here each node goes through the bytes
 * once and keeps the list of the sequences that have the byte; wherever it changes, the ones in it make the next
 * node. No sequence is the beginning of another, so all of those end here or none does. */
typedef struct { rx_byte_range r[4]; uint32_t n; } useq;
typedef struct { const useq *v; uint32_t *ids[5], *next[4], end; } shrinker;   /* ids[d]: those that a node at depth d is for */

static uint32_t c_shrunk(B *b, const shrinker *s, uint32_t n, uint32_t depth)
{
    const uint32_t *const ids = s->ids[depth];
    uint32_t *const now = s->ids[depth + 1], *const next = s->next[depth], begin[256], m = 0;
    unode *const u = &b->u[depth];
    bool cut[257] = {false};
    uint32_t lo = 255, last = 0;
    memset(begin, 0xFF, sizeof begin);          /* lists of the sequences that start with a byte */
    for (uint32_t i = 0; i < n; i++) {
        const rx_byte_range r = s->v[ids[i]].r[depth];
        next[ids[i]] = begin[r.lo];
        begin[r.lo] = ids[i];
        cut[r.lo] = cut[r.hi + 1] = true;
        if (r.lo < lo) lo = r.lo;
        if (r.hi > last) last = r.hi;
    }
    u->n = 0;
    for (uint32_t hi; lo <= last; lo = hi + 1) {
        uint32_t left = 0;
        for (hi = lo; hi < last && !cut[hi + 1];) hi++;
        for (uint32_t i = 0; i < m; i++) if (s->v[now[i]].r[depth].hi >= lo) now[left++] = now[i];
        m = left;
        for (uint32_t i = begin[lo]; i != NIL; i = next[i]) now[m++] = i;
        if (!m) continue;
        const uint32_t to = s->v[now[0]].n == depth + 1 ? s->end : c_shrunk(b, s, m, depth + 1);
        if (u->n && u->t[u->n - 1].next == to && u->t[u->n - 1].hi + 1u == lo) { u->t[u->n - 1].hi = (uint8_t)hi; continue; }
        if (u->n >= u->cap) u->t = rx_grow(b->x, u->t, u->n, &u->cap, sizeof *u->t);
        u->t[u->n++] = (utrans){to, (uint8_t)lo, (uint8_t)hi};
    }
    return unode_compile(b, u);
}

static frag c_class_shrunk(B *b, const rx_hir *h)
{
    useq *v = NULL;
    size_t n = 0, cap = 0;
    rx_byte_range seq[4];
    for (uint32_t i = 0; i < h->n; i++) {
        rx_utf8_ranges q = rx_utf8_ranges_of(h->u.ranges[i].lo, h->u.ranges[i].hi);
        for (size_t k; (k = rx_utf8_next(&q, seq));) {
            if (n >= cap) v = rx_grow(b->x, v, n, &cap, sizeof *v);
            v[n].n = (uint32_t)k;
            for (size_t j = 0; j < k; j++) v[n].r[j] = seq[k - 1 - j];
            n++;
        }
    }
    shrinker s = {.v = v, .end = add(b, B_EMPTY)};
    uint32_t *mem = rx_alloc(b->x, 9 * n * sizeof *mem);
    for (size_t d = 0; d < 5; d++) s.ids[d] = mem + d * n;
    for (size_t d = 0; d < 4; d++) s.next[d] = mem + (5 + d) * n;
    for (size_t i = 0; i < n; i++) mem[i] = (uint32_t)i;
    const uint32_t start = c_shrunk(b, &s, (uint32_t)n, 0);
    b->ucache_floor = b->n;
    return (frag){start, s.end};
}

static void *reserve(rx_ctx *x, void *old, size_t n, size_t more, size_t *cap, size_t elem)
{
    if (*cap - n >= more) return old;
    if (n + more > SIZE_MAX / 4 / elem) rx_fail(x, RX_E_NOMEM, 0, 0);
    *cap = 2 * n > n + more ? 2 * n : n + more;
    void *p = rx_alloc(x, *cap * elem);
    if (n) memcpy(p, old, n * elem);
    return p;
}

static void make_room(B *b, size_t n, size_t ne)
{
    if ((b->n + n) * sizeof(rx_nstate) + (b->ne + ne) * sizeof(rx_trans) > b->o->size_limit || b->n + n >= NIL / 2) rx_fail(b->x, RX_E_TOO_BIG, 0, 0);
    b->st = reserve(b->x, b->st, b->n, n, &b->cap, sizeof *b->st);
    b->ed = reserve(b->x, b->ed, b->ne, ne, &b->ecap, sizeof *b->ed);
}

#if RX_WITH_UNICODE_PERL && !defined RX_NO_WORD_TABLES
/* \w, or anything else that differs from it in ASCII only, as [\w.-]: how many ranges are ASCII. NIL if it is something else. */
static uint32_t like_word(const rx_hir *h)
{
    uint32_t a = 0, w = 0;
    while (rx_uni_perl_word[w].lo < 0x80) w++;
    const size_t rest = rx_uni_nperl_word - w;
    if (h->n < rest) return NIL;
    a = (uint32_t)(h->n - rest);
    if (a && h->u.ranges[a - 1].hi > 0x7F) return NIL;
    return memcmp(h->u.ranges + a, rx_uni_perl_word + w, rest * sizeof *h->u.ranges) ? NIL : a;
}

/* The same states as below, from tables. */
static frag c_word(B *b, const rx_hir *h, uint32_t ascii)
{
    const uint32_t d = (uint32_t)b->n;
    if (b->o->reverse) {
        make_room(b, 2 + rx_word_nrev + ascii, rx_word_nrev_alts + ascii);
        add(b, B_EMPTY);
        add(b, RX_N_UNION);
        bstate *restrict st = b->st + b->n;
        for (uint32_t i = 0; i < rx_word_nrev; i++) {
            const rx_word_trans t = rx_word_rev[i];
            st[i] = (bstate){.kind = RX_N_RANGE, .lo = t.lo, .hi = t.hi, .next = d + t.to, .head = NIL, .tail = NIL};
        }
        b->n += rx_word_nrev;
        for (uint32_t i = 0; i < ascii; i++) {
            const uint32_t s = c_range(b, (uint8_t)h->u.ranges[i].lo, (uint8_t)h->u.ranges[i].hi).start;
            b->st[s].next = d;
            add_edge(b, d + 1, s, 0, 0);
        }
        for (uint32_t i = 0; i < rx_word_nrev_alts; i++) add_edge(b, d + 1, d + rx_word_rev_alts[i], 0, 0);
        b->ucache_floor = b->n;
        return (frag){d + 1, d};
    }
    make_room(b, 1 + rx_word_nfwd, rx_word_nfwd_trans + ascii);
    add(b, B_EMPTY);
    const rx_word_trans *t = rx_word_fwd;
    for (uint32_t i = 0; i < rx_word_nfwd; i++) {
        const uint32_t s = add(b, RX_N_SPARSE);
        if (i == rx_word_nfwd - 1)
            for (uint32_t k = 0; k < ascii; k++) add_edge(b, s, d, (uint8_t)h->u.ranges[k].lo, (uint8_t)h->u.ranges[k].hi);
        for (uint32_t k = rx_word_fwd_count[i]; k--; t++) add_edge(b, s, d + t->to, t->lo, t->hi);
    }
    b->ucache_floor = b->n;
    return (frag){(uint32_t)b->n - 1, d};
}
#endif

static frag c_class_utf8(B *b, const rx_hir *h)
{
    if (b->o->reverse && b->o->shrink) return c_class_shrunk(b, h);
#if RX_WITH_UNICODE_PERL && !defined RX_NO_WORD_TABLES
    const uint32_t ascii = like_word(h);
    if (ascii != NIL) return c_word(b, h, ascii);
#endif
    uint32_t end = add(b, B_EMPTY);
    rx_byte_range seq[4];
    size_t n;
    if (b->o->reverse) {
        /* Reversed sequences are neither sorted nor prefix-free, so this is a plain union of chains;
         * chains share their tails (the leading bytes) through the same lossy cache. */
        uint32_t u = add(b, RX_N_UNION);
        for (uint32_t i = 0; i < h->n; i++) {
            rx_utf8_ranges q = rx_utf8_ranges_of(h->u.ranges[i].lo, h->u.ranges[i].hi);
            while ((n = rx_utf8_next(&q, seq))) {
                uint32_t to = end;
                for (size_t k = 0; k < n; k++) {
                    uint32_t key = (to * 31 + seq[k].lo) * 31 + seq[k].hi;
                    uint32_t *slot = &b->ucache[(key ^ key >> 16) * 2654435761u >> 22], s = *slot;
                    if (!(s >= b->ucache_floor && s < b->n && b->st[s].kind == RX_N_RANGE && b->st[s].next == to
                          && b->st[s].lo == seq[k].lo && b->st[s].hi == seq[k].hi)) {
                        s = *slot = c_range(b, seq[k].lo, seq[k].hi).start;
                        b->st[s].next = to;
                    }
                    to = s;
                }
                patch(b, u, to);
            }
        }
        b->ucache_floor = b->n;
        return (frag){u, end};
    }
    b->u[0].n = 0;
    b->u[0].has_last = false;
    b->nu = 1;
    for (uint32_t i = 0; i < h->n; i++) {
        rx_utf8_ranges q = rx_utf8_ranges_of(h->u.ranges[i].lo, h->u.ranges[i].hi);
        while ((n = rx_utf8_next(&q, seq))) {
            size_t k = 0;
            while (k < n && k < b->nu && b->u[k].has_last && b->u[k].last.lo == seq[k].lo && b->u[k].last.hi == seq[k].hi) k++;
            upath_compile(b, k, end);
            b->u[k].last = seq[k];
            b->u[k].has_last = true;
            for (size_t j = k + 1; j < n; j++) {
                b->u[j].n = 0;
                b->u[j].last = seq[j];
                b->u[j].has_last = true;
            }
            b->nu = n;
        }
    }
    upath_compile(b, 0, end);
    uint32_t s = unode_compile(b, &b->u[0]);
    b->ucache_floor = b->n;             /* the target differs per class, so nothing carries over */
    return (frag){s, end};
}

/* A class that was there before, as in \d{4}-\d{2}: its states only refer to each other, so they can be copied. */
static frag c_again(B *b, size_t at, size_t n, size_t eat, size_t ne, frag f)
{
    make_room(b, n, ne);
    const uint32_t d = (uint32_t)(b->n - at), de = (uint32_t)(b->ne - eat);
    for (size_t i = 0; i < n; i++) {
        bstate s = b->st[at + i];
        if (s.next != NIL) s.next += d;
        if (s.head != NIL) { s.head += de; s.tail += de; }
        b->st[b->n + i] = s;
    }
    for (size_t i = 0; i < ne; i++) {
        bedge e = b->ed[eat + i];
        e.to += d;
        if (e.next != NIL) e.next += de;
        b->ed[b->ne + i] = e;
    }
    b->n += n;
    b->ne += ne;
    b->ucache_floor = b->n;
    f.start += d;
    f.end += d;
    b->st[f.end].next = NIL;            /* the original has been patched since */
    return f;
}

static frag c_class_known(B *b, const rx_hir *h)
{
    for (uint32_t i = 0; i < 4 && i < b->ndone; i++) {
        const rx_hir *o = b->done[i].h;
        if (o == h || (o->n == h->n && !memcmp(o->u.ranges, h->u.ranges, h->n * sizeof *h->u.ranges)))
            return c_again(b, b->done[i].at, b->done[i].n, b->done[i].eat, b->done[i].ne, b->done[i].f);
    }
    const size_t at = b->n, eat = b->ne;
    const frag f = c_class_utf8(b, h);
    const uint32_t i = b->ndone++ % 4;
    b->done[i].h = h;
    b->done[i].at = at;
    b->done[i].n = b->n - at;
    b->done[i].eat = eat;
    b->done[i].ne = b->ne - eat;
    b->done[i].f = f;
    return f;
}

static frag c_class(B *b, const rx_hir *h)
{
    if (h->n && h->unicode && h->u.ranges[h->n - 1].hi > 0x7F) return c_class_known(b, h);
    uint32_t end = add(b, B_EMPTY);
    uint32_t s = add(b, h->n ? RX_N_SPARSE : RX_N_FAIL);
    for (uint32_t i = 0; i < h->n; i++) add_edge(b, s, end, (uint8_t)h->u.ranges[i].lo, (uint8_t)h->u.ranges[i].hi);
    return (frag){s, end};
}

/* ---- everything else ------------------------------------------------------------------------ */

static frag c(B *b, const rx_hir *h);

static frag c_exactly(B *b, const rx_hir *h, uint32_t n)
{
    if (!n) return c_empty(b);
    frag f = c(b, h);
    while (--n) {
        frag g = c(b, h);
        patch(b, f.end, g.start);
        f.end = g.end;
    }
    return f;
}

static frag c_rep(B *b, const rx_hir *h)
{
    const rx_hir *sub = h->u.sub;
    uint32_t min = h->min, max = h->max;
    if (max != RX_INF) {
        frag pre = c_exactly(b, sub, min);
        if (min == max) return pre;
        uint32_t end = add(b, B_EMPTY), prev = pre.end;
        for (uint32_t i = min; i < max; i++) {
            uint32_t u = add_union(b, h->greedy);
            frag f = c(b, sub);
            patch(b, prev, u);
            patch(b, u, f.start);
            patch(b, u, end);
            prev = f.end;
        }
        patch(b, prev, end);
        return (frag){pre.start, end};
    }
    if (min == 0) {
        if (sub->minlen > 0) {
            uint32_t u = add_union(b, h->greedy);
            frag f = c(b, sub);
            patch(b, u, f.start);
            patch(b, f.end, u);
            return (frag){u, u};
        }
        /* x* as (x+)?: when x can match the empty string, the simple loop gets the priorities wrong
         * (rust-lang/regex#779) */
        frag f = c(b, sub);
        uint32_t plus = add_union(b, h->greedy), q = add_union(b, h->greedy), end = add(b, B_EMPTY);
        patch(b, f.end, plus);
        patch(b, plus, f.start);
        patch(b, q, f.start);
        patch(b, q, end);
        patch(b, plus, end);
        return (frag){q, end};
    }
    frag pre = {0, 0};
    if (min > 1) pre = c_exactly(b, sub, min - 1);
    frag last = c(b, sub);
    uint32_t u = add_union(b, h->greedy);
    patch(b, last.end, u);
    patch(b, u, last.start);
    if (min == 1) return (frag){last.start, u};
    patch(b, pre.end, last.start);
    return (frag){pre.start, u};
}

static frag c_cap(B *b, uint32_t group, const rx_hir *sub)
{
    if (b->o->reverse) return c(b, sub);        /* only finds where a match starts */
    if (b->o->captures == RX_CAPS_NONE || (group && b->o->captures)) return c(b, sub);
    uint32_t slot = group ? b->o->slot_base[b->pattern] + 2 * (group - 1) : 2 * b->pattern;
    uint32_t s = add(b, RX_N_CAP);
    frag f = c(b, sub);
    uint32_t e = add(b, RX_N_CAP);
    b->st[s].arg = slot;
    b->st[e].arg = slot + 1;
    patch(b, s, f.start);
    patch(b, f.end, e);
    return (frag){s, e};
}

/* An alternation of literals becomes a trie, which leaves far fewer states to be in at once. The order of
 * preference is kept: where a literal ends, the transitions added before that come ahead of the match,
 * and those added later behind it, so that a node can have several transitions for one byte. */
typedef struct { uint32_t next; uint8_t byte; } ttrans;
typedef struct { ttrans *t; size_t n, cap; size_t *cut; size_t ncut, cutcap; } tnode;
typedef struct { uint32_t node, u; size_t at, chunk; uint32_t s; } tframe;

static frag c_trie(B *b, const rx_hir *h)
{
    tnode *v = NULL;
    size_t n = 1, cap = 0;
    v = rx_grow(b->x, v, 0, &cap, sizeof *v);
    v[0] = (tnode){0};
    for (uint32_t i = 0; i < h->n; i++) {
        const rx_hir *lit = h->u.subs[i];
        uint32_t at = 0;
        for (uint32_t k = 0; k < lit->n; k++) {
            const uint8_t byte = lit->u.bytes[b->o->reverse ? lit->n - 1 - k : k];
            tnode *t = &v[at];
            size_t lo = t->ncut ? t->cut[t->ncut - 1] : 0, hi = t->n;       /* only what was added since the last match */
            while (lo < hi) { size_t mid = (lo + hi) / 2; if (t->t[mid].byte < byte) lo = mid + 1; else hi = mid; }
            if (lo < t->n && t->t[lo].byte == byte) { at = t->t[lo].next; continue; }
            if (n >= b->o->size_limit / sizeof(rx_nstate) || n >= NIL / 2) rx_fail(b->x, RX_E_TOO_BIG, 0, 0);
            if (t->n >= t->cap) t->t = rx_grow(b->x, t->t, t->n, &t->cap, sizeof *t->t);
            memmove(t->t + lo + 1, t->t + lo, (t->n - lo) * sizeof *t->t);
            t->t[lo] = (ttrans){(uint32_t)n, byte};
            t->n++;
            at = (uint32_t)n;
            if (n >= cap) v = rx_grow(b->x, v, n, &cap, sizeof *v);
            v[n++] = (tnode){0};
        }
        tnode *t = &v[at];
        if (t->ncut && t->cut[t->ncut - 1] == t->n) continue;               /* the same literal again */
        if (t->ncut >= t->cutcap) t->cut = rx_grow(b->x, t->cut, t->ncut, &t->cutcap, sizeof *t->cut);
        t->cut[t->ncut++] = t->n;
    }
    /* depth first, without recursion, as literals can be long */
    tframe *stack = NULL;
    size_t depth = 1, scap = 0;
    const uint32_t root = add(b, RX_N_UNION), end = add(b, B_EMPTY);
    stack = rx_grow(b->x, stack, 0, &scap, sizeof *stack);
    stack[0] = (tframe){.u = root, .s = NIL};
    while (depth) {
        tframe *f = &stack[depth - 1];
        const tnode *t = &v[f->node];
        const size_t stop = f->chunk < t->ncut ? t->cut[f->chunk] : t->n;
        if (f->at == stop) {
            if (f->chunk == t->ncut) { depth--; continue; }
            patch(b, f->u, end);
            f->chunk++;
            f->s = NIL;
            continue;
        }
        const ttrans e = t->t[f->at];
        if (f->s == NIL) {
            f->s = stop - f->at == 1 ? c_range(b, e.byte, e.byte).start : add(b, RX_N_SPARSE);
            patch(b, f->u, f->s);
        }
        f->at++;
        const uint32_t to = v[e.next].n ? add(b, RX_N_UNION) : end;
        if (b->st[f->s].kind == RX_N_RANGE) b->st[f->s].next = to; else add_edge(b, f->s, to, e.byte, e.byte);
        if (to == end) continue;
        if (depth >= scap) stack = rx_grow(b->x, stack, depth, &scap, sizeof *stack);
        stack[depth++] = (tframe){.node = e.next, .u = to, .s = NIL};
    }
    return (frag){root, end};
}

static frag c(B *b, const rx_hir *h)
{
    frag f, g;
    switch (h->kind) {
    case RX_H_LIT:
        f = c_range(b, h->u.bytes[b->o->reverse ? h->n - 1 : 0], h->u.bytes[b->o->reverse ? h->n - 1 : 0]);
        for (uint32_t i = 1; i < h->n; i++) {
            uint8_t v = h->u.bytes[b->o->reverse ? h->n - 1 - i : i];
            g = c_range(b, v, v);
            patch(b, f.end, g.start);
            f.end = g.end;
        }
        return f;
    case RX_H_CLASS: return c_class(b, h);
    case RX_H_LOOK: {
        if (!RX_WITH_UNICODE_WORD_BOUNDARY && h->look >= RX_L_WORD_U) rx_fail(b->x, RX_E_WORD_UNAVAILABLE, 0, 0);
        uint32_t s = add(b, RX_N_LOOK);
        b->st[s].look = h->look;
        return (frag){s, s};
    }
    case RX_H_REP: return c_rep(b, h);
    case RX_H_CAP: return c_cap(b, h->min, h->u.sub);
    case RX_H_CAT:
        f = c(b, h->u.subs[b->o->reverse ? h->n - 1 : 0]);
        for (uint32_t i = 1; i < h->n; i++) {
            g = c(b, h->u.subs[b->o->reverse ? h->n - 1 - i : i]);
            patch(b, f.end, g.start);
            f.end = g.end;
        }
        return f;
    case RX_H_ALT: {
        uint32_t lits = 0;
        while (lits < h->n && h->u.subs[lits]->kind == RX_H_LIT) lits++;
        if (lits == h->n) return c_trie(b, h);
        uint32_t u = add(b, RX_N_UNION), end = add(b, B_EMPTY);
        for (uint32_t i = 0; i < h->n; i++) {
            f = c(b, h->u.subs[i]);
            patch(b, u, f.start);
            patch(b, f.end, end);
        }
        return (frag){u, end};
    }
    default: return c_empty(b);
    }
}

/* Whether every match must begin with \A, which makes an unanchored search pointless. */
static bool starts_anchored(const rx_hir *h)
{
    switch (h->kind) {
    case RX_H_LOOK: return h->look == RX_L_START;
    case RX_H_CAP: return starts_anchored(h->u.sub);
    case RX_H_REP: return h->min > 0 && starts_anchored(h->u.sub);
    case RX_H_CAT:
        for (uint32_t i = 0; i < h->n; i++) {
            if (starts_anchored(h->u.subs[i])) return true;
            if (h->u.subs[i]->maxlen != 0) return false;
        }
        return false;
    case RX_H_ALT:
        for (uint32_t i = 0; i < h->n; i++) if (!starts_anchored(h->u.subs[i])) return false;
        return true;
    default: return false;
    }
}

/* Follows states that only forward: empties, and unions of one. */
static uint32_t resolve(const B *b, uint32_t s)
{
    for (;;) {
        const bstate *t = &b->st[s];
        if (t->kind == B_EMPTY) s = t->next;
        else if ((t->kind == RX_N_UNION || t->kind == B_UNION_REV) && t->arg == 1) s = b->ed[t->head].to;
        else return s;
    }
}

static void byte_classes(rx_nfa *nfa, uint8_t term, bool all)
{
    bool split[257];                    /* split[i]: i - 1 and i behave differently */
    memset(split, all, sizeof split);
#define CUT(lo, hi) (split[lo] = split[(hi) + 1] = true)
    for (uint32_t i = 0; i < nfa->n; i++) {
        const rx_nstate *s = &nfa->st[i];
        if (s->kind == RX_N_RANGE) CUT(s->lo, s->hi);
        else if (s->kind == RX_N_SPARSE)
            for (uint32_t k = 0; k < s->arg; k++) CUT(nfa->trans[s->next + k].lo, nfa->trans[s->next + k].hi);
    }
    nfa->ctx_mask = CTX_EDGE;
    if (nfa->looks & (1u << RX_L_START_LF | 1u << RX_L_END_LF)) { nfa->ctx_mask |= CTX_TERM; CUT(term, term); }
    if (nfa->looks & (1u << RX_L_START_CRLF | 1u << RX_L_END_CRLF)) {
        nfa->ctx_mask |= CTX_CR | CTX_LF;
        CUT('\r', '\r');
        CUT('\n', '\n');
    }
    if (nfa->looks & LOOKS_WORD) {
        nfa->ctx_mask |= CTX_WORD;
        CUT('0', '9'); CUT('A', 'Z'); CUT('_', '_'); CUT('a', 'z');
        split[0x80] = true;
    }
    if (!nfa->looks) nfa->ctx_mask = 0;
#undef CUT
    uint32_t k = 0;
    for (uint32_t i = 0; i < 256; i++) {
        if (i && split[i]) k++;
        if (!i || split[i]) nfa->rep[k] = (uint8_t)i;
        nfa->cls[i] = (uint8_t)k;
        nfa->ctx[i] = rx_byte_ctx(i, term);
    }
    nfa->nclasses = k + 1;
}

/* What it makes goes to keep. */
static void finish(B *b, rx_ctx *keep, rx_nfa *out, uint32_t start, uint32_t start_un, uint32_t *pat_start, size_t npat)
{
    uint32_t *map = rx_alloc(b->x, b->n * sizeof *map), n = 0;
    size_t nt = 0, na = 0;
    for (size_t i = 0; i < b->n; i++) {
        const bstate *s = &b->st[i];
        bool un = s->kind == RX_N_UNION || s->kind == B_UNION_REV;
        map[i] = NIL;
        if (s->kind == B_EMPTY || (un && s->arg == 1)) continue;
        map[i] = n++;
        if (s->kind == RX_N_SPARSE) nt += s->arg;
        else if (un && s->arg > 2) na += s->arg;
    }
    rx_nstate *st = rx_alloc(keep, n * sizeof *st);
    rx_trans *tr = rx_alloc(keep, nt * sizeof *tr);
    uint32_t *al = rx_alloc(keep, na * sizeof *al);
    nt = na = 0;
#define TO(s) map[resolve(b, (s))]
    for (size_t i = 0; i < b->n; i++) {
        if (map[i] == NIL) continue;
        const bstate *s = &b->st[i];
        rx_nstate *d = &st[map[i]];
        *d = (rx_nstate){.kind = s->kind, .lo = s->lo, .hi = s->hi, .look = s->look, .arg = s->arg};
        switch (s->kind) {
        case RX_N_CAP: out->ncaps++; d->next = TO(s->next); break;
        case RX_N_LOOK: out->looks |= 1u << s->look; d->next = TO(s->next); break;
        case RX_N_RANGE: d->next = TO(s->next); break;
        case RX_N_SPARSE:
            d->next = (uint32_t)nt;
            for (uint32_t e = s->head; e != NIL; e = b->ed[e].next)
                tr[nt++] = (rx_trans){TO(b->ed[e].to), b->ed[e].lo, b->ed[e].hi};
            if (s->arg == 1) { rx_trans t = tr[--nt]; d->kind = RX_N_RANGE; d->lo = t.lo; d->hi = t.hi; d->next = t.next; }
            break;
        case RX_N_UNION: case B_UNION_REV: {
            bool rev = s->kind == B_UNION_REV;
            if (!s->arg) { d->kind = RX_N_FAIL; break; }
            if (s->arg == 2) {
                uint32_t p = TO(b->ed[s->head].to), q = TO(b->ed[s->tail].to);
                d->kind = RX_N_BIN;
                d->next = rev ? q : p;
                d->arg = rev ? p : q;
                break;
            }
            d->kind = RX_N_UNION;
            d->next = (uint32_t)na;
            uint32_t k = 0;
            for (uint32_t e = s->head; e != NIL; e = b->ed[e].next, k++) al[na + (rev ? s->arg - 1 - k : k)] = TO(b->ed[e].to);
            na += s->arg;
            break;
        }
        default: break;
        }
    }
    out->st = st; out->trans = tr; out->alts = al;
    out->n = n; out->nalts = (uint32_t)na;
    out->start = TO(start);
    out->start_unanchored = TO(start_un);
    for (size_t i = 0; i < npat; i++) pat_start[i] = TO(pat_start[i]);
#undef TO
    out->pat_start = pat_start;
    out->reverse = b->o->reverse;
}

/* What can be reached without consuming anything, from any state that a search can start in. */
static void look_at_prefix(rx_ctx *x, rx_nfa *nfa)
{
    uint32_t *stack = rx_alloc(x, (3 * (size_t)nfa->n + nfa->nalts + nfa->npat + 2) * sizeof *stack), *mem = stack + nfa->n + nfa->nalts + nfa->npat + 2;
    memset(mem, 0, 2 * (size_t)nfa->n * sizeof *mem);
    rx_sparse seen = {mem, mem + nfa->n, 0};
    size_t sp = 0;
    stack[sp++] = nfa->start;
    stack[sp++] = nfa->start_unanchored;
    for (uint32_t p = 0; p < nfa->npat; p++) stack[sp++] = nfa->pat_start[p];
    while (sp) {
        uint32_t id = stack[--sp];
        if (!rx_sparse_add(&seen, id)) continue;
        const rx_nstate *s = &nfa->st[id];
        switch (s->kind) {
        case RX_N_LOOK: nfa->looks_prefix |= 1u << s->look; stack[sp++] = s->next; break;
        case RX_N_CAP: stack[sp++] = s->next; break;
        case RX_N_BIN: stack[sp++] = s->next; stack[sp++] = s->arg; break;
        case RX_N_UNION: for (uint32_t k = 0; k < s->arg; k++) stack[sp++] = nfa->alts[s->next + k]; break;
        case RX_N_MATCH: nfa->has_empty = true; break;
        default: break;
        }
    }
}

void rx_nfa_compile(rx_ctx *x, rx_hir *const *hirs, size_t npat, const rx_nfa_opts *o, rx_nfa *out)
{
    /* the builder's own memory is several times that of the program, and goes at the end */
    rx_ctx tmp;
    rx_jmp outer;
    tmp.err = (rx_error){0};
    tmp.blocks = NULL;
    memcpy(&outer, &x->fail, sizeof outer);
    if (rx_setjmp(x->fail)) {
        if (tmp.err.code) { x->err.code = tmp.err.code; x->err.start = tmp.err.start; x->err.end = tmp.err.end; }
        rx_ctx_free(&tmp);
        memcpy(&x->fail, &outer, sizeof outer);
        rx_rethrow(x);
    }
    memcpy(&tmp.fail, &x->fail, sizeof tmp.fail);
    B b = {.x = &tmp, .o = o};
    b.nucache = o->shrink && o->reverse ? UCACHE_SHRINK : UCACHE;
    b.ucache = rx_alloc(&tmp, b.nucache * sizeof *b.ucache);
    memset(b.ucache, 0xFF, b.nucache * sizeof *b.ucache);
    memset(out, 0, sizeof *out);
    uint32_t *pat_start = rx_alloc(x, npat * sizeof *pat_start);
    bool anchored = o->reverse, all = true;
    for (size_t i = 0; i < npat; i++) all = all && starts_anchored(hirs[i]);
    anchored = anchored || all;

    uint32_t prefix = NIL, prefix_loop = NIL;
    if (!anchored) {                    /* (?s-u:.)*? */
        prefix = add(&b, B_UNION_REV);
        prefix_loop = c_range(&b, 0, 0xFF).start;
        patch(&b, prefix, prefix_loop);
        patch(&b, prefix_loop, prefix);
    }
    uint32_t top = add(&b, RX_N_UNION);
    for (size_t i = 0; i < npat; i++) {
        b.pattern = (uint32_t)i;
        frag f = c_cap(&b, 0, hirs[i]);
        uint32_t m = add(&b, RX_N_MATCH);
        b.st[m].arg = (uint32_t)i;
        patch(&b, f.end, m);
        patch(&b, top, f.start);
        pat_start[i] = f.start;
    }
    if (!anchored) patch(&b, prefix, top);
    finish(&b, x, out, top, anchored ? top : prefix, pat_start, npat);
    byte_classes(out, o->term, o->no_classes);
    out->npat = (uint32_t)npat;
    look_at_prefix(&tmp, out);
    rx_ctx_free(&tmp);
    memcpy(&x->fail, &outer, sizeof outer);
    out->nslots = o->nslots;
    out->slot_base = o->slot_base;
    out->ngroups = o->ngroups;
    out->utf8 = o->utf8;
    out->utf8_empty = o->utf8_empty;
    RX_DEBUG("%s NFA compiled: %u states, %u byte classes, matches empty: %s", o->reverse ? "reverse" : "forward", out->n, out->nclasses, out->has_empty ? "yes" : "no");
}

rx_nfa_opts rx_nfa_options(const rx_options *opt, const rx_front *f, bool reverse)
{
    return (rx_nfa_opts){.size_limit = opt->size_limit ? opt->size_limit : (size_t)10 << 20,
                         .term = opt->has_line_terminator ? opt->line_terminator : '\n',
                         .reverse = reverse, .utf8_empty = f->utf8_empty,
                         .utf8 = !(opt->flags & (RX_BYTES | RX_EMPTY_ANYWHERE)),
                         .no_classes = (opt->flags & RX_NO_CLASSES) != 0, .shrink = (opt->flags & RX_SHRINK) != 0, .captures = opt->captures,
                         .nslots = f->nslots, .slot_base = f->slot_base, .ngroups = f->ngroups};
}

/* ---- by hand -------------------------------------------------------------------------------- */

typedef struct { uint32_t pattern, group; const char *name; size_t len; } bgroup;
struct rx_builder {
    rx_ctx      x;
    rx_nfa_opts o;
    B           b;
    rx_status   err;
    bool        open;                   /* between start_pattern and finish_pattern */
    uint32_t   *starts;  size_t npat, scap;
    bgroup     *groups;  size_t ngroups, gcap;
};

rx_builder *rx_builder_new(const rx_builder_options *opt)
{
    static const rx_builder_options defaults = {0};
    if (!opt) opt = &defaults;
    rx_builder *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->o = (rx_nfa_opts){.size_limit = opt->size_limit ? opt->size_limit : SIZE_MAX, .term = opt->has_line_terminator ? opt->line_terminator : '\n',
                         .reverse = opt->reverse, .utf8 = opt->utf8, .no_classes = opt->no_classes};
    rx_builder_clear(w);
    return w;
}
void rx_builder_clear(rx_builder *w)
{
    rx_ctx_free(&w->x);
    w->b = (B){.x = &w->x, .o = &w->o};
    w->err = RX_OK;
    w->open = false;
    w->starts = NULL;
    w->groups = NULL;
    w->npat = w->scap = w->ngroups = w->gcap = 0;
}
void rx_builder_free(rx_builder *w) { if (w) { rx_ctx_free(&w->x); free(w); } }
size_t rx_builder_memory(const rx_builder *w) { return w->b.n * sizeof(rx_nstate) + w->b.ne * sizeof(rx_trans); }

/* Every way to change a builder comes through here, so that there is one place for errors to end up. */
enum { OP_STATE, OP_UNION, OP_SPARSE, OP_CAPTURE, OP_START, OP_FINISH, OP_PATCH };
typedef struct { int op; bstate s; const uint32_t *alts; const rx_trans *trans; size_t n; const char *name; uint32_t from; } request;

static void note_group(rx_builder *w, uint32_t pattern, uint32_t group, const char *name)
{
    const size_t len = name ? strlen(name) : 0;
    if (!group && name) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
    bool known = false;
    for (size_t i = w->ngroups; i-- && w->groups[i].pattern == pattern;) {
        const bgroup *g = &w->groups[i];
        const bool same_name = name ? g->name && g->len == len && !memcmp(g->name, name, len) : !g->name;
        if (g->group == group) { if (!same_name) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0); known = true; }
        else if (name && same_name) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
    }
    if (known) return;
    if (w->ngroups >= w->gcap) w->groups = rx_grow(&w->x, w->groups, w->ngroups, &w->gcap, sizeof *w->groups);
    char *copy = NULL;
    if (name) { copy = rx_alloc(&w->x, len + 1); memcpy(copy, name, len + 1); }
    w->groups[w->ngroups++] = (bgroup){pattern, group, copy, len};
}

static uint32_t apply(rx_builder *w, const request *r)
{
    B *b = &w->b;
    const uint32_t pattern = (uint32_t)w->npat - 1;             /* the current one, if open */
    if ((r->op == OP_CAPTURE || r->op == OP_FINISH || r->s.kind == RX_N_MATCH) && !w->open) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
    switch (r->op) {
    case OP_START:
        if (w->open || w->npat >= UINT32_MAX / 4) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
        if (w->npat >= w->scap) w->starts = rx_grow(&w->x, w->starts, w->npat, &w->scap, sizeof *w->starts);
        w->starts[w->npat] = NIL;
        w->open = true;
        return (uint32_t)w->npat++;
    case OP_FINISH:
        w->starts[pattern] = r->s.next;
        w->open = false;
        return 0;
    case OP_PATCH:
        if (r->from >= b->n || b->st[r->from].kind == RX_N_SPARSE) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
        patch(b, r->from, r->s.next);
        return 0;
    default: break;
    }
    if (r->op == OP_CAPTURE) note_group(w, pattern, r->s.arg, r->name);
    if (r->s.kind == RX_N_RANGE && r->s.lo > r->s.hi) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
    if (r->s.kind == RX_N_LOOK && r->s.look >= RX_L_COUNT) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
    if (!RX_WITH_UNICODE_WORD_BOUNDARY && r->s.kind == RX_N_LOOK && r->s.look >= RX_L_WORD_U) rx_fail(&w->x, RX_E_WORD_UNAVAILABLE, 0, 0);
    if (r->op == OP_SPARSE)
        for (size_t i = 0; i < r->n; i++)
            if (r->trans[i].lo > r->trans[i].hi || (i && r->trans[i].lo <= r->trans[i - 1].hi)) rx_fail(&w->x, RX_E_BAD_NFA, 0, 0);
    const uint32_t s = add(b, r->s.kind);
    bstate *st = &b->st[s];
    st->lo = r->s.lo; st->hi = r->s.hi; st->look = r->s.look; st->next = r->s.next;
    if (r->op == OP_CAPTURE) { st->arg = r->s.arg; st->head = pattern; }
    if (r->s.kind == RX_N_MATCH) st->arg = pattern;
    for (size_t i = 0; r->op == OP_UNION && i < r->n; i++) add_edge(b, s, r->alts[i], 0, 0);
    for (size_t i = 0; r->op == OP_SPARSE && i < r->n; i++) add_edge(b, s, r->trans[i].next, r->trans[i].lo, r->trans[i].hi);
    if (rx_builder_memory(w) > w->o.size_limit) rx_fail(&w->x, RX_E_TOO_BIG, 0, 0);
    return s;
}

static uint32_t change(rx_builder *w, const request *r)
{
    if (w->err) return NIL;
    if (rx_setjmp(w->x.fail)) { w->err = w->x.err.code; return NIL; }
    return apply(w, r);
}
#define STATE(...) (&(request){.op = OP_STATE, .s = {__VA_ARGS__}})

uint32_t rx_builder_start_pattern(rx_builder *w) { return change(w, &(request){.op = OP_START}); }
void rx_builder_finish_pattern(rx_builder *w, uint32_t start) { change(w, &(request){.op = OP_FINISH, .s = {.next = start}}); }
void rx_builder_patch(rx_builder *w, uint32_t from, uint32_t to) { change(w, &(request){.op = OP_PATCH, .s = {.next = to}, .from = from}); }
uint32_t rx_builder_empty(rx_builder *w, uint32_t next) { return change(w, STATE(.kind = B_EMPTY, .next = next)); }
uint32_t rx_builder_range(rx_builder *w, uint8_t lo, uint8_t hi, uint32_t next) { return change(w, STATE(.kind = RX_N_RANGE, .lo = lo, .hi = hi, .next = next)); }
uint32_t rx_builder_look(rx_builder *w, rx_look look, uint32_t next) { return change(w, STATE(.kind = RX_N_LOOK, .look = (unsigned)look < RX_L_COUNT ? (uint8_t)look : UINT8_MAX, .next = next)); }
uint32_t rx_builder_match(rx_builder *w) { return change(w, STATE(.kind = RX_N_MATCH)); }
uint32_t rx_builder_fail(rx_builder *w) { return change(w, STATE(.kind = RX_N_FAIL)); }
uint32_t rx_builder_union(rx_builder *w, const uint32_t *alts, size_t n) { return change(w, &(request){.op = OP_UNION, .s = {.kind = RX_N_UNION}, .alts = alts, .n = n}); }
uint32_t rx_builder_union_reverse(rx_builder *w, const uint32_t *alts, size_t n) { return change(w, &(request){.op = OP_UNION, .s = {.kind = B_UNION_REV}, .alts = alts, .n = n}); }
uint32_t rx_builder_sparse(rx_builder *w, const rx_trans *trans, size_t n) { return change(w, &(request){.op = OP_SPARSE, .s = {.kind = n ? RX_N_SPARSE : RX_N_FAIL}, .trans = trans, .n = n}); }
uint32_t rx_builder_capture(rx_builder *w, uint32_t group, bool end, const char *name, uint32_t next)
{
    return change(w, &(request){.op = OP_CAPTURE, .s = {.kind = RX_N_CAP, .arg = group, .lo = end, .next = next}, .name = name});
}

/* Where a state that only forwards leads; NIL if it does more than that. */
static uint32_t forwards_to(const B *b, uint32_t s)
{
    const bstate *t = &b->st[s];
    if (t->kind == B_EMPTY) return t->next;
    return (t->kind == RX_N_UNION || t->kind == B_UNION_REV) && t->arg == 1 ? b->ed[t->head].to : NIL;
}

/* n is the state that fails, which is only made part of b if something leads to it. */
static uint32_t checked(B *b, uint32_t to, uint32_t n)
{
    if (to == NIL) { b->n = n + (size_t)1; return n; }
    if (to >= n) rx_fail(b->x, RX_E_BAD_NFA, 0, 0);
    return to;
}

/* Groups get their slots only now that all are known. */
static void number_groups(rx_ctx *x, const rx_builder *w, B *b, rx_nfa_opts *o, rx_nfa *nfa)
{
    const size_t np = w->npat;
    uint32_t *base = rx_alloc(x, np * sizeof *base), *count = rx_alloc(x, np * sizeof *count);
    bool *whole = rx_alloc(x, np);
    rx_pattern_info *pat = rx_alloc(x, np * sizeof *pat);
    if (np) { memset(count, 0, np * sizeof *count); memset(whole, 0, np); memset(pat, 0, np * sizeof *pat); }
    size_t slots = 2 * np;
    for (size_t i = 0; i < w->ngroups; i++) {
        const bgroup *g = &w->groups[i];
        if (g->group > 1u << 24) rx_fail(x, RX_E_TOO_BIG, 0, 0);
        if (g->group >= count[g->pattern]) count[g->pattern] = g->group + 1;
        whole[g->pattern] = whole[g->pattern] || !g->group;
        pat[g->pattern].nnames += g->name != NULL;
        pat[g->pattern].len += g->len;
    }
    for (size_t p = 0; p < np; p++) {
        if (count[p] && !whole[p]) rx_fail(x, RX_E_BAD_NFA, 0, 0);
        base[p] = (uint32_t)slots;
        if (count[p]) slots += 2 * ((size_t)count[p] - 1);
        if (slots > 1u << 25) rx_fail(x, RX_E_TOO_BIG, 0, 0);
        pat[p].ngroups = count[p];
        pat[p].names = rx_alloc(x, pat[p].nnames * sizeof *pat[p].names);
        pat[p].name_text = pat[p].text = rx_alloc(x, pat[p].len + 1);
        pat[p].nnames = pat[p].len = 0;
    }
    for (size_t i = 0; i < w->ngroups; i++) {
        const bgroup *g = &w->groups[i];
        rx_pattern_info *p = &pat[g->pattern];
        if (!g->name) continue;
        p->names[p->nnames++] = (rx_name){g->group, p->len, g->len};
        memcpy(p->text + p->len, g->name, g->len);
        p->len += g->len;
    }
    for (size_t i = 0; i < b->n; i++) {
        bstate *s = &b->st[i];
        if (s->kind != RX_N_CAP) continue;
        s->arg = (s->arg ? base[s->head] + 2 * (s->arg - 1) : 2 * s->head) + s->lo;
        s->lo = 0;
    }
    o->nslots = slots;
    o->slot_base = base;
    o->ngroups = count;
    nfa->pat = pat;
}

rx_status rx_builder_build(const rx_builder *w, uint32_t anchored, uint32_t unanchored, rx_nfa **out)
{
    *out = NULL;
    if (w->err) return w->err;
    if (w->open || anchored >= w->b.n || unanchored >= w->b.n) return RX_E_BAD_NFA;
    rx_ctx x;
    memset(&x, 0, sizeof x);
    if (rx_setjmp(x.fail)) { rx_ctx_free(&x); return x.err.code; }
    rx_nfa *nfa = rx_alloc(&x, sizeof *nfa);
    memset(nfa, 0, sizeof *nfa);
    /* a copy, with a state that fails at the end for whatever was left open */
    const uint32_t n = (uint32_t)w->b.n;
    rx_nfa_opts o = w->o;
    B b = {.x = &x, .o = &o, .n = n, .ne = w->b.ne};
    b.st = rx_alloc(&x, ((size_t)n + 1) * sizeof *b.st);
    b.ed = rx_alloc(&x, b.ne * sizeof *b.ed);
    memcpy(b.st, w->b.st, n * sizeof *b.st);
    if (b.ne) memcpy(b.ed, w->b.ed, b.ne * sizeof *b.ed);
    b.st[n] = (bstate){.kind = RX_N_FAIL, .next = NIL, .head = NIL, .tail = NIL};
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t k = b.st[i].kind;
        if (k == B_EMPTY || k == RX_N_RANGE || k == RX_N_LOOK || k == RX_N_CAP) b.st[i].next = checked(&b, b.st[i].next, n);
    }
    for (size_t e = 0; e < b.ne; e++) b.ed[e].to = checked(&b, b.ed[e].to, n);
    uint32_t *starts = rx_alloc(&x, w->npat * sizeof *starts);
    for (size_t p = 0; p < w->npat; p++) starts[p] = checked(&b, w->starts[p], n);
    /* a ring of states that only forward leads nowhere; resolve must not run in circles */
    uint32_t *mark = rx_alloc(&x, b.n * sizeof *mark);
    memset(mark, 0, b.n * sizeof *mark);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = i, to;
        while ((to = forwards_to(&b, s)) != NIL && !mark[s]) { mark[s] = i + 1; s = to; }
        if (to != NIL && mark[s] == i + 1) b.st[s].kind = RX_N_FAIL;
    }
    number_groups(&x, w, &b, &o, nfa);
    finish(&b, b.x, nfa, anchored, unanchored, starts, w->npat);
    byte_classes(nfa, o.term, o.no_classes);
    nfa->npat = (uint32_t)w->npat;
    nfa->nslots = o.nslots;
    nfa->slot_base = o.slot_base;
    nfa->ngroups = o.ngroups;
    look_at_prefix(&x, nfa);
    nfa->utf8 = o.utf8;
    nfa->utf8_empty = o.utf8 && nfa->has_empty;
    nfa->owner = x.blocks;
    *out = nfa;
    return RX_OK;
}
