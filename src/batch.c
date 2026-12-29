/* rx_next_batch for patterns of a few simple shapes: many matches at once, without an engine.
 *
 * 64 bytes of the text become masks with a bit for each byte: whether it belongs to a set. Where matches start and end then
 * follows from a few operations on masks, however many there are. What takes time is only to write them down.
 *
 * The matches are those that rx_next would give. Where masks cannot tell, as next to a \d that is not ASCII, the engines have to
 * look at that part of the text; `unsure` says where. */
#include "rx_int.h"

#if RX_BATCH

#define ALWAYS inline __attribute__((always_inline))

/* ---- which patterns ------------------------------------------------------------------------- */

/* The pattern as a row of single characters, repeated or not. */
enum { ONCE, STAR, PLUS, MANY };         /* MANY: from min to max times, but not like the others */
enum { ITEMS = 32 };
typedef struct { uint8_t set[16], high, rep; bool greedy; uint32_t min, max; const rx_hir *h; } item;
typedef struct { item v[ITEMS]; uint32_t n, ngroups; uint8_t (*at)[2]; } row;     /* at: before which items groups begin and end; NOWHERE */
enum { NOWHERE = 0xFF };

static inline void set_add(uint8_t *set, uint32_t b) { set[b & 15] |= (uint8_t)(1u << (b >> 4)); }
static inline bool set_has(const uint8_t *set, uint32_t b) { return set[b & 15] >> (b >> 4) & 1; }

/* What a class has beyond ASCII; false: something this cannot do. */
static bool high_part(const rx_hir *h, uint8_t *high)
{
    uint32_t i = 0;
    while (i < h->n && h->u.ranges[i].hi < 0x80) i++;
    const rx_range *const r = h->u.ranges + i;
    const uint32_t n = h->n - i;
    *high = HIGH_NONE;
    if (!n) return true;
    if (!h->unicode) { *high = HIGH_BYTES; return n == 1 && r->lo <= 0x80 && r->hi == 0xFF; }
    if (r[0].lo <= 0x80 && (n == 1 ? r[0].hi == 0x10FFFF : n == 2 && r[0].hi == 0xD7FF && r[1].lo == 0xE000 && r[1].hi == 0x10FFFF)) { *high = HIGH_CHARS; return true; }
    *high = HIGH_RANGES;
#if RX_WITH_UNICODE_PERL
    size_t w = 0;
    while (rx_uni_perl_word[w].hi < 0x80) w++;
    if (n == rx_uni_nperl_word - w && !memcmp(r, rx_uni_perl_word + w, n * sizeof *r)) *high = HIGH_WORD;
#endif
    return true;
}
static bool add(row *t, const rx_hir *h, uint8_t rep, bool greedy)
{
    if (t->n == ITEMS) return false;
    item *const v = &t->v[t->n++];
    *v = (item){.rep = rep, .greedy = greedy, .h = h};
    if (h->kind == RX_H_LIT) {
        if (h->n != 1 || h->u.bytes[0] >= 0x80) return false;
        set_add(v->set, h->u.bytes[0]);
        return true;
    }
    if (h->kind != RX_H_CLASS || !h->n) return false;
    for (uint32_t i = 0; i < h->n; i++) for (uint32_t b = h->u.ranges[i].lo; b <= h->u.ranges[i].hi && b < 0x80; b++) set_add(v->set, b);
    return high_part(h, &v->high);
}
static bool lay_out(row *t, const rx_hir *h)
{
    switch (h->kind) {
    case RX_H_EMPTY: return true;
    case RX_H_CLASS: return add(t, h, ONCE, true);
    case RX_H_LIT:
        if (h->n == 1) return add(t, h, ONCE, true);
        for (uint32_t i = 0; i < h->n; i++) {
            if (t->n == ITEMS || h->u.bytes[i] >= 0x80) return false;
            t->v[t->n] = (item){.rep = ONCE};
            set_add(t->v[t->n++].set, h->u.bytes[i]);
        }
        return true;
    case RX_H_REP:
        if (h->max == RX_INF && h->min <= 1) return add(t, h->u.sub, h->min ? PLUS : STAR, h->greedy);
        if (h->min != h->max || h->min > ITEMS) {
            if (!h->min || !add(t, h->u.sub, MANY, h->greedy)) return false;
            t->v[t->n - 1].min = h->min;
            t->v[t->n - 1].max = h->max == RX_INF ? 0 : h->max;
            return true;
        }
        for (uint32_t i = 0; i < h->min; i++) if (!add(t, h->u.sub, ONCE, true)) return false;
        return true;
    case RX_H_CAP: {
        const uint32_t g = h->min, from = t->n;
        if (!lay_out(t, h->u.sub)) return false;
        if (g < t->ngroups) { t->at[g][0] = (uint8_t)from; t->at[g][1] = (uint8_t)t->n; }
        return true;
    }
    case RX_H_CAT:
        for (uint32_t i = 0; i < h->n; i++) if (!lay_out(t, h->u.subs[i])) return false;
        return true;
    default: return false;
    }
}

/* The byte that is all there is to an item, or 0xFF. */
static uint8_t only_byte(const item *v)
{
    uint8_t b = 0xFF;
    if (v->high) return b;
    for (uint32_t i = 0; i < 0x80; i++) if (set_has(v->set, i)) { if (b != 0xFF) return 0xFF; b = (uint8_t)i; }
    return b;
}
static bool same_items(const item *a, const item *b)
{
    return a->high == b->high && !memcmp(a->set, b->set, sizeof a->set)
        && (a->high != HIGH_RANGES || (a->h->n == b->h->n && !memcmp(a->h->u.ranges, b->h->u.ranges, a->h->n * sizeof *a->h->u.ranges)));
}

/* Adds the ranges of h, also of characters, to those of v. */
static bool both(rx_ctx *x, item *v, const rx_hir *h)
{
    const rx_range *const a = v->h->u.ranges, *const b = h->u.ranges;
    const uint32_t na = v->h->n, nb = h->n;
    rx_range *const r = rx_alloc(x, ((size_t)na + nb) * sizeof *r);
    uint32_t n = 0;
    for (uint32_t i = 0, j = 0; i < na || j < nb;) {
        const rx_range next = j == nb || (i < na && a[i].lo <= b[j].lo) ? a[i++] : b[j++];
        if (n && next.lo <= r[n - 1].hi + 1) { if (next.hi > r[n - 1].hi) r[n - 1].hi = next.hi; } else r[n++] = next;
    }
    rx_hir *const sum = rx_alloc(x, sizeof *sum);
    *sum = *h;
    sum->u.ranges = r;
    sum->n = n;
    v->h = sum;
    return high_part(sum, &v->high);
}

/* q->kind, if the row has one of the shapes; places: what an offset within the row is relative to, and by how much. */
static uint8_t shape_of(rx_ctx *x, const row *t, rx_batch *q, rx_batch_place *place, bool rare)
{
    const item *const v = t->v;
    const uint32_t n = t->n;
    const item *member = &v[0];
    item wide;                                  /* BATCH_FIXED: what all have together that is not ASCII */
    uint8_t kind = BATCH_NONE;
    enum { MOST = 64 };                         /* as many as the masks of two blocks can tell */
    q->sure = q->sure_set = 0xFF;
    if (n == 1 && v[0].rep != ONCE && v[0].rep != STAR && v[0].greedy) {                        /* \w+ \w{2,5} */
        if (v[0].min > MOST) return BATCH_NONE;
        kind = BATCH_RUN;
        q->mode = v[0].rep == PLUS ? MODE_ALL : MODE_LONG;
        q->min = v[0].min;
        q->max = v[0].max;
        q->sure = only_byte(&v[0]);
        place[1] = (rx_batch_place){FROM_END, 0};
        memcpy(q->set[0], v[0].set, 16);
    } else if (n == 2 && v[0].rep == ONCE && v[1].rep != ONCE && v[1].greedy && !v[0].high) {   /* [a-z_]\w* [A-Z][a-z]+ */
        bool within = true, apart = true;
        for (uint32_t i = 0; i < 16; i++) { within = within && !(v[0].set[i] & ~v[1].set[i]); apart = apart && !(v[0].set[i] & v[1].set[i]); }
        /* where a run is too short, what is in it could be the next to begin: not if none of it is a first one */
        if (v[1].rep == MANY && (v[1].max || v[1].min > MOST || !apart)) return BATCH_NONE;
        kind = BATCH_WORD;
        member = &v[1];
        q->mode = v[1].rep != STAR ? MODE_AFTER : within ? MODE_FIRST : MODE_ANY;
        q->min = v[1].rep == PLUS ? 1 : v[1].min;
        q->sure = only_byte(&v[0]);
        place[1] = (rx_batch_place){FROM_START, 1};
        place[2] = (rx_batch_place){FROM_END, 0};
        memcpy(q->set[0], v[1].set, 16);
        memcpy(q->set[1], v[0].set, 16);
    } else if (n == 3 && v[0].rep == ONCE && (v[1].rep == STAR || v[1].rep == PLUS) && v[2].rep == ONCE) {       /* "[^"]*" */
        q->open = only_byte(&v[0]);
        q->close = only_byte(&v[2]);
        if (q->open == 0xFF || q->close == 0xFF || set_has(v[1].set, q->close)) return BATCH_NONE;
        uint32_t stops = 0;
        for (uint32_t b = 0; b < 0x80; b++) if (!set_has(v[1].set, b)) { set_add(q->set[0], b); stops++; }
        q->min = v[1].rep == PLUS;
        q->twin = q->open == q->close && stops == 1 && !q->min && v[1].high < HIGH_WORD;
        kind = BATCH_BETWEEN;
        member = &v[1];
        place[1] = (rx_batch_place){FROM_START, 1};
        place[2] = (rx_batch_place){FROM_END, -1};
        place[3] = (rx_batch_place){FROM_END, 0};
    } else if (n == 3 && v[0].rep == PLUS && v[1].rep == ONCE && v[2].rep == PLUS && v[2].greedy && !rare && same_items(&v[0], &v[2])) {    /* \w+=\w+ */
        q->close = only_byte(&v[1]);
        if (q->close == 0xFF || set_has(v[0].set, q->close)) return BATCH_NONE;
        kind = BATCH_PAIR;
        place[1] = (rx_batch_place){FROM_MID, 0};
        place[2] = (rx_batch_place){FROM_MID, 1};
        place[3] = (rx_batch_place){FROM_END, 0};
        memcpy(q->set[0], v[0].set, 16);
    } else if (n && !rare) {                                                                    /* \d{4}-\d{2} */
        const item *seen[BATCH_SETS];
        uint8_t set_of[ITEMS];
        member = NULL;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t k = 0;
            if (v[i].rep != ONCE) return BATCH_NONE;
            while (k < q->nsets && !same_items(seen[k], &v[i])) k++;
            if (k == q->nsets) {
                if (k == BATCH_SETS || v[i].high == HIGH_BYTES) return BATCH_NONE;
                if (v[i].high) {
                    if (!member) wide = v[i];
                    else if (!both(x, &wide, v[i].h)) return BATCH_NONE;
                    member = &wide;
                }
                seen[k] = &v[i];
                q->only[k] = only_byte(&v[i]);
                memcpy(q->set[k], v[i].set, 16);
                q->nsets++;
            }
            set_of[i] = (uint8_t)k;
            q->uses[k]++;
            place[i + 1] = (rx_batch_place){FROM_START, (int8_t)(i + 1)};
        }
        q->len = (uint8_t)n;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t b = q->only[set_of[i]];
            if (b < 0x80 && (q->sure == 0xFF || rx_byte_rank(b) < rx_byte_rank(q->sure))) { q->sure = b; q->sure_at = (uint8_t)i; q->sure_set = set_of[i]; }
        }
        rx_batch_shifts *const by = rx_alloc(x, sizeof *by);
        uint8_t most = 0;
        for (uint32_t k = 0; k < q->nsets; k++) if (q->uses[k] > most) most = q->uses[k];
        q->fours = (uint8_t)(q->nsets <= 2 && most <= 8 ? (most + 3) / 4 : 0);
        const uint32_t fill = q->fours ? q->fours * 4 : 4;
        for (uint32_t k = 0, to = 0; k < q->nsets; k++) {
            q->first[k] = (uint8_t)to;
            for (uint32_t i = 0; i < n; i++) if (set_of[i] == k) { by->left[to] = n - 1 - i; by->right[to] = 64 - by->left[to]; to++; }
            for (; to % fill; to++) { by->left[to] = by->left[to - 1]; by->right[to] = by->right[to - 1]; }    /* once more, which changes nothing */
        }
        q->shifts = by;
        kind = BATCH_FIXED;
    }
    if (kind && member) {
        q->high = member->high;
        if (q->high == HIGH_RANGES) { q->ranges = member->h->u.ranges; q->nranges = member->h->n; }
        if (q->high) for (uint32_t i = 0; i < member->h->n; i++) {
            uint8_t a[4], b[4];
            const rx_range r = member->h->u.ranges[i];
            if (r.hi < 0x80 || q->high == HIGH_BYTES) continue;
            rx_utf8_encode(r.lo < 0x80 ? 0x80 : r.lo, a);
            rx_utf8_encode(r.hi, b);
            for (uint32_t l = a[0]; l <= b[0]; l++) q->lead[l & 15] |= (uint8_t)(1u << ((l >> 4) - 12));
        }
    }
    return kind;
}

/* ---- words ---------------------------------------------------------------------------------- */

/* All that a pattern can match, if that is at most BATCH_LIST words, in order of preference. */
typedef struct { uint8_t n, len[BATCH_LIST], text[BATCH_LIST][BATCH_WORD_LEN], low[BATCH_LIST][BATCH_WORD_LEN], odd; } list;
enum { ODD = 1, NOT_ODD = 2 };           /* list.odd: there is an s or k in both cases that can be a third letter too; and one that cannot */

static bool add_word(list *l, const uint8_t *text, const uint8_t *low, uint32_t n)
{
    if (l->n == BATCH_LIST || n > BATCH_WORD_LEN) return false;
    if (n) { memcpy(l->text[l->n], text, n); memcpy(l->low[l->n], low, n); }
    l->len[l->n++] = (uint8_t)n;
    return true;
}
/* Each word of l followed by each of b. */
static bool cross(list *l, const list *b)
{
    list a;
    a.n = l->n;
    a.odd = l->odd;
    memcpy(a.len, l->len, a.n);
    memcpy(a.text, l->text, a.n * sizeof *a.text);
    memcpy(a.low, l->low, a.n * sizeof *a.low);
    if ((size_t)a.n * b->n > BATCH_LIST) return false;
    l->n = 0;
    l->odd = a.odd | b->odd;
    for (uint32_t i = 0; i < a.n; i++) for (uint32_t j = 0; j < b->n; j++) {
        uint8_t text[2 * BATCH_WORD_LEN], low[2 * BATCH_WORD_LEN];
        memcpy(text, a.text[i], a.len[i]);
        memcpy(low, a.low[i], a.len[i]);
        memcpy(text + a.len[i], b->text[j], b->len[j]);
        memcpy(low + a.len[i], b->low[j], b->len[j]);
        if (!add_word(l, text, low, (uint32_t)a.len[i] + b->len[j])) return false;
    }
    return true;
}
static bool words_of_class(const rx_hir *h, list *l)
{
    uint32_t n = h->n, odd = 0;
    if (h->unicode && n && h->u.ranges[n - 1].lo >= 0x80) {     /* (?i:s) has a third one, and so does (?i:k) */
        odd = h->u.ranges[n - 1].lo;
        if (h->u.ranges[n - 1].hi != odd || (odd != 0x17F && odd != 0x212A)) return false;
        n--;
    }
    uint8_t b[BATCH_FEW];
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        const rx_range r = h->u.ranges[i];
        if (r.hi >= 0x80 || r.hi - r.lo >= BATCH_FEW - k) return false;
        for (uint32_t c = r.lo; c <= r.hi; c++) b[k++] = (uint8_t)c;
    }
    const uint8_t none = 0, both_cases = 0x20;
    if (k == 2 && (b[0] ^ b[1]) == 0x20) {
        if (odd && b[1] != (odd == 0x17F ? 's' : 'k')) return false;
        l->odd = odd ? ODD : b[1] == 's' || b[1] == 'k' ? NOT_ODD : 0;
        return add_word(l, &b[1], &both_cases, 1);
    }
    if (odd) return false;
    for (uint32_t i = 0; i < k; i++) if (!add_word(l, &b[i], &none, 1)) return false;
    return k != 0;
}
enum { LIST_DEPTH = 12 };                /* a list is several KB, on the stack */
static bool list_deep(const rx_hir *h, list *l, uint32_t depth)
{
    if (!depth) return false;
    static const uint8_t zero[BATCH_WORD_LEN];
    l->n = l->odd = 0;
    switch (h->kind) {
    case RX_H_EMPTY: return add_word(l, zero, zero, 0);
    case RX_H_LIT:   return h->n <= BATCH_WORD_LEN && add_word(l, h->u.bytes, zero, h->n);
    case RX_H_CLASS: return words_of_class(h, l);
    case RX_H_REP: {
        list one;
        if (h->max > BATCH_WORD_LEN || (h->min != h->max && (h->min || h->max != 1)) || !list_deep(h->u.sub, &one, depth - 1)) return false;
        if (h->min != h->max) {                 /* x? */
            l->odd = one.odd;
            if (!h->greedy && !add_word(l, zero, zero, 0)) return false;
            for (uint32_t i = 0; i < one.n; i++) if (!add_word(l, one.text[i], one.low[i], one.len[i])) return false;
            return !h->greedy || add_word(l, zero, zero, 0);
        }
        add_word(l, zero, zero, 0);
        for (uint32_t i = 0; i < h->min; i++) if (!cross(l, &one)) return false;
        return true;
    }
    case RX_H_CAT:
        add_word(l, zero, zero, 0);
        for (uint32_t i = 0; i < h->n; i++) { list next; if (!list_deep(h->u.subs[i], &next, depth - 1) || !cross(l, &next)) return false; }
        return true;
    case RX_H_ALT:
        for (uint32_t i = 0; i < h->n; i++) {
            list next;
            if (!list_deep(h->u.subs[i], &next, depth - 1)) return false;
            l->odd |= next.odd;
            for (uint32_t j = 0; j < next.n; j++) if (!add_word(l, next.text[j], next.low[j], next.len[j])) return false;
        }
        return l->n != 0;
    default: return false;
    }
}
static bool list_words(const rx_hir *h, list *l) { return list_deep(h, l, LIST_DEPTH); }
/* Deals words into 8 groups, each to where it lets the least more through. */
static void deal(const list *l, uint32_t min, uint8_t *group)
{
    uint16_t lo[8][3] = {{0}}, hi[8][3] = {{0}};
    uint32_t cost[8] = {0};
    const uint32_t len = min < 3 ? min : 3;
    for (uint32_t i = 0; i < l->n; i++) {
        uint32_t best = 0, least = UINT32_MAX, total = 0;
        for (uint32_t g = 0; g < 8; g++) {
            uint32_t c = 1;
            for (uint32_t k = 0; k < len; k++) {
                const uint8_t b = l->text[i][k], o = b ^ l->low[i][k];
                c *= (uint32_t)__builtin_popcount(lo[g][k] | 1u << (b & 15) | 1u << (o & 15)) * (uint32_t)__builtin_popcount(hi[g][k] | 1u << (b >> 4) | 1u << (o >> 4));
            }
            if (c - cost[g] < least) { least = c - cost[g]; best = g; total = c; }
        }
        for (uint32_t k = 0; k < len; k++) {
            const uint8_t b = l->text[i][k], o = b ^ l->low[i][k];
            lo[best][k] |= (uint16_t)(1u << (b & 15) | 1u << (o & 15));
            hi[best][k] |= (uint16_t)(1u << (b >> 4) | 1u << (o >> 4));
        }
        cost[best] = total;
        group[i] = (uint8_t)best;
    }
}
static bool ascii_word(uint8_t b) { return b == '_' || (uint8_t)(b - '0') < 10 || (uint8_t)((b | 0x20) - 'a') < 26; }

/* Words, which may have a \b before and after them, and groups around all of it but that. */
static const rx_batch_words *plan_words(rx_ctx *x, const rx_hir *h, uint32_t ngroups, uint8_t (*at)[2], bool nests)
{
    rx_batch_words p = {0};
    list l;
    rx_hir part;                                /* what is between the two */
    uint32_t caps = 1;
    for (;; caps++) {
        if (h->kind == RX_H_CAT && h->n > 1) {
            uint32_t from = 0, to = h->n;
            const rx_hir *const a = h->u.subs[0], *const b = h->u.subs[to - 1];
            if (a->kind == RX_H_LOOK) { if (p.before || (a->look != RX_L_WORD_A && a->look != RX_L_WORD_U)) return NULL; p.before = a->look == RX_L_WORD_A ? 1 : 2; from++; }
            if (b->kind == RX_H_LOOK) { if (p.after || (b->look != RX_L_WORD_A && b->look != RX_L_WORD_U)) return NULL; p.after = b->look == RX_L_WORD_A ? 1 : 2; to--; }
            if (from >= to) return NULL;
            if (from || to < h->n) {
                if ((p.before || p.after) && caps > 1) return NULL;     /* ((?:\ba)) would be fine, but why */
                if (to - from == 1) h = h->u.subs[from];
                else { part = *h; part.u.subs = h->u.subs + from; part.n = to - from; h = &part; }
            }
        }
        if (h->kind != RX_H_CAP) break;
        if (h->min < ngroups) { at[h->min][0] = 0; at[h->min][1] = 1; }
        h = h->u.sub;
    }
    if (!list_words(h, &l)) return NULL;
    p.n = l.n;
    p.odd = l.odd & ODD;
    p.mixed = l.odd == (ODD | NOT_ODD);
    p.min = BATCH_WORD_LEN;
    for (uint32_t i = 0; i < l.n; i++) if (!l.len[i] || (p.before && !ascii_word(l.text[i][0])) || (p.after && !ascii_word(l.text[i][l.len[i] - 1]))) return NULL;
    rx_batch_words *const own = rx_alloc(x, sizeof *own + l.n * sizeof *own->v);
    rx_batch_word *const v = own->v;
    memset(v, 0, l.n * sizeof *v);
    for (uint32_t i = 0; i < l.n; i++) {
        const uint32_t n = l.len[i];
        if (n < p.min) p.min = (uint8_t)n;
        if (n > p.max) p.max = (uint8_t)n;
        p.len[i] = (uint8_t)n;
        memcpy(v[i].text, l.text[i], n);
        memcpy(v[i].low, l.low[i], n);
        memset(v[i].mask, 0xFF, n);
    }
    if (p.n == 1) {
        uint32_t used = 0;
        for (uint32_t k = 0; k < 3; k++) {
            uint32_t best = BATCH_WORD_LEN;
            for (uint32_t i = 0; i < p.min; i++) if (!(used >> i & 1) && (best == BATCH_WORD_LEN || rx_byte_rank(v[0].text[i]) < rx_byte_rank(v[0].text[best]))) best = i;
            if (best == BATCH_WORD_LEN) best = p.rare[0];       /* it only has two, or one */
            used |= 1u << best;
            p.rare[k] = (uint8_t)best;
            p.byte[k] = v[0].text[best];
            p.fold[k] = v[0].low[best];
        }
    }
    uint8_t group[BATCH_LIST];
    uint64_t (*by)[256] = NULL;
    if (p.n > BATCH_FEW) {
        deal(&l, p.min, group);
        by = rx_alloc(x, 3 * sizeof *by);
        memset(by, 0, 3 * sizeof *by);
        for (uint32_t k = p.min; k < 3; k++) memset(by[k], 0xFF, sizeof *by);
        p.by = (const uint64_t (*)[256])by;
        p.first = v[0].text[0] < 0x80 ? v[0].text[0] : 0xFF;
        for (uint32_t i = 0; i < p.n; i++) if (v[i].text[0] != p.first || v[i].low[0]) p.first = 0xFF;
    } else for (uint32_t i = 0; i < p.n; i++) group[i] = (uint8_t)i;
    for (uint32_t k = 0; k < 3; k++) {
        if (k >= p.min) { memset(p.lo[k], 0xFF, 16); memset(p.hi[k], 0xFF, 16); continue; }
        for (uint32_t i = 0; i < p.n; i++) for (uint32_t up = 0; up < 2; up++) {
            const uint8_t b = up ? v[i].text[k] ^ v[i].low[k] : v[i].text[k];
            p.lo[k][b & 15] |= (uint8_t)(1u << group[i]);
            if (by) by[k][b] |= (uint64_t)1 << i;
            p.hi[k][b >> 4] |= (uint8_t)(1u << group[i]);
        }
    }
    if (nests) for (uint32_t i = 0; i < p.n; i++) for (uint32_t j = 0; j < p.n; j++) for (uint32_t o = 0; i != j && o + p.len[j] <= p.len[i]; o++) {
        uint32_t k = 0;
        while (k < p.len[j] && !((v[i].text[o + k] ^ v[j].text[k]) & ~(v[i].low[o + k] | v[j].low[k]))) k++;
        if (k == p.len[j]) p.nested = true;
    }
    *own = p;
    return own;
}

/* Words, then a run, then perhaps one more byte: error: \w+   "name": "[^"]*" */
enum { PARTS = 64, AT_RUN = BATCH_WORD_LEN + 1, AT_CLOSE, AT_END, PLACES };     /* places: up to BATCH_WORD_LEN: so far into the only word */
typedef struct { rx_ctx *x; const rx_hir *v[PARTS]; uint32_t n, ngroups; uint8_t (*at)[2]; } parts;
static bool take_apart(parts *t, const rx_hir *h)
{
    if (h->kind == RX_H_CAP) {
        const uint32_t from = t->n;
        if (!take_apart(t, h->u.sub)) return false;
        if (h->min < t->ngroups) { t->at[h->min][0] = (uint8_t)from; t->at[h->min][1] = (uint8_t)t->n; }
        return true;
    }
    if (h->kind == RX_H_CAT) {
        for (uint32_t i = 0; i < h->n; i++) if (!take_apart(t, h->u.subs[i])) return false;
        return true;
    }
    if (h->kind == RX_H_REP && h->min == h->max && h->min && h->min <= 8 && (h->u.sub->kind == RX_H_CAT || h->u.sub->kind == RX_H_CAP)) {        /* (?:\d+\.){3} */
        for (uint32_t i = 0; i < h->min; i++) if (!take_apart(t, h->u.sub)) return false;
        return true;
    }
    if (t->n + 2 > PARTS) return false;
    if (h->kind == RX_H_REP && h->u.sub->kind == RX_H_LIT && h->u.sub->n == 1 && h->min && h->min < h->max && h->min <= BATCH_WORD_LEN) {
        rx_hir *const two = rx_alloc(t->x, 2 * sizeof *two);        /* " +" is " " and " *": the first can be part of a word */
        two[0] = two[1] = *h;
        two[0].max = h->min;
        two[1].min = 0;
        if (h->max != RX_INF) two[1].max = h->max - h->min;
        t->v[t->n++] = &two[0];
        h = &two[1];
    }
    t->v[t->n++] = h;
    return true;
}
static uint8_t plan_phrase(rx_ctx *x, const rx_hir *h, uint32_t ngroups, uint8_t (*at)[2], rx_batch *q, rx_batch_place *place)
{
    parts t = {.x = x, .ngroups = ngroups, .at = at};
    row run = {0};
    list all = {.n = 1}, one;
    if (!take_apart(&t, h) || !t.n) return BATCH_NONE;
    const uint32_t first = t.v[0]->kind == RX_H_LOOK;
    uint8_t where[PARTS + 1] = {0};             /* the place before each part */
    uint32_t k = first;
    for (; k < t.n && list_words(t.v[k], &one) && cross(&all, &one); k++) where[k + 1] = all.len[0];
    if (k > first && k + 1 < t.n && t.v[k]->kind == RX_H_LOOK) {        /* \b(?:error|warn)\b.* */
        for (uint32_t g = 1; g < ngroups; g++) for (uint32_t e = 0; e < 2; e++) if (at[g][e] == k) at[g][e] = (uint8_t)(k + 1);
        k++;
    }
    if (k == first || k == t.n || t.n - k > 2) return BATCH_NONE;
    const rx_hir *const r = t.v[k], *const c = t.n - k == 2 ? t.v[k + 1] : NULL;
    if (r->kind != RX_H_REP || r->min > 1 || r->max != RX_INF || !r->greedy || !add(&run, r->u.sub, r->min ? PLUS : STAR, true)) return BATCH_NONE;
    const item *const v = &run.v[0];
    if (c && (c->kind != RX_H_LIT || c->n != 1 || c->u.bytes[0] >= 0x80 || set_has(v->set, c->u.bytes[0]))) return BATCH_NONE;
    rx_hir words = {.kind = RX_H_CAT, .n = k};
    words.u.subs = rx_alloc(x, k * sizeof *words.u.subs);
    for (uint32_t i = 0; i < k; i++) memcpy(&words.u.subs[i], &t.v[i], sizeof t.v[i]);          /* they are not changed */
    uint8_t none[1][2];
    if (!(q->words = plan_words(x, k == 1 ? t.v[0] : &words, 0, none, c != NULL))) return BATCH_NONE;
    where[k] = AT_RUN;
    where[k + 1] = c ? AT_CLOSE : AT_END;
    if (c) where[k + 2] = AT_END;
    for (uint32_t g = 1; g < ngroups; g++) for (uint32_t e = 0; e < 2; e++) {
        if (at[g][e] == NOWHERE) continue;
        if (at[g][e] > first && at[g][e] < k && q->words->n > 1) return BATCH_NONE;     /* that depends on the word */
        at[g][e] = where[at[g][e]];
    }
    for (uint32_t i = 0; i <= BATCH_WORD_LEN; i++) place[i] = (rx_batch_place){FROM_START, (int8_t)i};
    place[AT_RUN] = (rx_batch_place){FROM_MID, 0};
    place[AT_CLOSE] = (rx_batch_place){FROM_END, -1};
    place[AT_END] = (rx_batch_place){FROM_END, 0};
    q->close = c ? c->u.bytes[0] : 0xFF;
    q->min = r->min;
    q->high = v->high;
    if (q->high == HIGH_RANGES) { q->ranges = v->h->u.ranges; q->nranges = v->h->n; }
    memcpy(q->set[0], v->set, 16);
    return BATCH_PHRASE;
}

static const rx_range *own_ranges(rx_ctx *x, const rx_range *from, uint32_t n)
{
    rx_range *const r = rx_alloc(x, n * sizeof *r);
    memcpy(r, from, n * sizeof *r);
    return r;
}

/* Words and runs in a row, see rx_batch_chain: (\w+)@(\w+)\.com   error (\w+) (\w+) */
static bool words_overlap(const rx_batch_words *w, const rx_batch_step *run)       /* can one of the words begin with a member of the run? */
{
    for (uint32_t i = 0; i < w->n; i++) {
        const uint8_t b = w->v[i].text[0];
        if (w->odd && w->v[i].low[0] && (b == 's' || b == 'k') && run->high) return true;
        if (b >= 0x80 ? run->high != HIGH_NONE : set_has(run->set, b) || set_has(run->set, b ^ w->v[i].low[0])) return true;
    }
    return false;
}
static bool high_overlap(const rx_batch_step *a, const rx_batch_step *b)          /* beyond ASCII; true: perhaps */
{
    if (!a->high || !b->high) return false;
    if (a->high != HIGH_RANGES) { const rx_batch_step *const t = a; a = b; b = t; }
    if (a->high != HIGH_RANGES) return true;
    if (b->high == HIGH_RANGES) {
        for (uint32_t i = 0, j = 0; i < a->nranges && j < b->nranges;) {
            const rx_range x = a->ranges[i], y = b->ranges[j];
            if (x.hi >= 0x80 && y.hi >= 0x80 && x.lo <= y.hi && y.lo <= x.hi) return true;
            if (x.hi < y.hi) i++; else j++;
        }
        return false;
    }
#if RX_WITH_UNICODE_PERL
    uint32_t n = 0;                             /* \s and the like: few enough to look at each */
    if (b->high != HIGH_WORD) return true;
    for (uint32_t i = 0; i < a->nranges; i++) for (uint32_t c = a->ranges[i].lo < 0x80 ? 0x80 : a->ranges[i].lo; c <= a->ranges[i].hi; c++) if (++n > 64 || rx_uni_is_word(c)) return true;
    return false;
#else
    return true;
#endif
}
static bool runs_overlap(const rx_batch_step *a, const rx_batch_step *b)
{
    if (high_overlap(a, b)) return true;
    for (uint32_t i = 0; i < 16; i++) if (a->set[i] & b->set[i]) return true;
    return false;
}
static bool prefix_of_other(const rx_batch_words *w)
{
    for (uint32_t i = 0; i < w->n; i++) for (uint32_t j = 0; j < w->n; j++) {
        uint32_t k = 0;
        if (i == j || w->len[i] > w->len[j]) continue;
        while (k < w->len[i] && !((w->v[i].text[k] ^ w->v[j].text[k]) & ~(w->v[i].low[k] | w->v[j].low[k]))) k++;
        if (k == w->len[i]) return true;
    }
    return false;
}
static bool only_one_way(rx_batch_step *v, uint32_t n, const bool *lazy)
{
    for (uint32_t i = 0; i < n; i++) {
        rx_batch_step *const a = &v[i];
        uint32_t j = i + 1;
        if (a->words) {
            if (!i) continue;                       /* there each is tried in turn */
            if (a->words->mixed) return false;
            if (a->words->odd) for (uint32_t w = 0; w < a->words->n; w++) for (uint32_t k = 0; k < a->words->len[w]; k++) if (a->words->v[w].text[k] >= 0x80) return false;
            if (j < n && prefix_of_other(a->words)) return false;
            continue;
        }
        bool clash = false;
        for (; j < n && !v[j].words && !v[j].min; j++) clash = clash || runs_overlap(a, &v[j]);
        if (j == n) {                               /* nothing has to follow */
            if (!lazy[i]) continue;
            if (!a->min) return false;
            a->max = a->min;
            continue;
        }
        /* \s*[^;]+; the first takes all it can. If then nothing is left for the second, it gives back one character, see `give_back` */
        if (i && j == i + 1 && !v[j].words && v[j].min == 1 && !v[j].max && !a->max && !lazy[i] && !lazy[j] && runs_overlap(a, &v[j])) {
            const rx_batch_step *const f = j + 1 < n ? &v[j + 1] : NULL;
            if (f && (f->words ? words_overlap(f->words, a) || words_overlap(f->words, &v[j]) : !f->min || runs_overlap(f, a) || runs_overlap(f, &v[j]))) return false;
            a->over = true;
            continue;
        }
        clash = clash || (v[j].words ? words_overlap(v[j].words, a) : runs_overlap(a, &v[j]));
        if (clash && i && j == i + 1 && v[j].words && !v[j].words->odd && !a->max && a->min <= 12) { a->gap = lazy[i] ? 2 : 1; continue; }
        if (clash && (!i || !a->max || a->min != a->max)) return false;
    }
    return true;
}
/* The runs before the first word: from that it goes back over them, so there has to be one way for that too, and what is found at a later word may not begin earlier. */
static bool one_way_back(const rx_batch_step *v, uint32_t lead)
{
    bool fixed = v[0].min != 0, apart = true;
    if (lead < 2) return true;
    for (uint32_t j = 0; j < lead; j++) {
        if (v[j].gap || v[j].over) return false;
        for (uint32_t i = j; i-- > 0;) { if (runs_overlap(&v[i], &v[j])) return false; if (v[i].min) break; }
        fixed = fixed && (!j || (v[j].min && !v[j].max));
        apart = apart && !words_overlap(v[lead].words, &v[j]);
    }
    return fixed || apart;
}
static void add_words(uint8_t *set, uint8_t *high, const rx_batch_words *w)
{
    if (w->odd) *high = HIGH_BYTES;
    for (uint32_t i = 0; i < w->n; i++) for (uint32_t k = 0; k < w->len[i]; k++) {
        const uint8_t b = w->v[i].text[k];
        if (b >= 0x80) { *high = HIGH_BYTES; continue; }
        set_add(set, b);
        set_add(set, b ^ w->v[i].low[k]);
    }
}
static void add_step(uint8_t *set, uint8_t *high, const rx_batch_step *v)
{
    if (v->words) { add_words(set, high, v->words); return; }
    for (uint32_t i = 0; i < 16; i++) set[i] |= v->set[i];
    if (v->high) *high = HIGH_BYTES;
}
/* What the members that are not ASCII can begin with, for rx_batch.lead. */
static void high_leads(const rx_batch_step *v, uint8_t *lead)
{
    const bool ranges = v->high == HIGH_RANGES;
    for (uint32_t i = 0; v->high && i < (ranges ? v->nranges : 1); i++) {
        uint8_t a[4] = {0xC2}, b[4] = {0xF4};
        if (ranges && v->ranges[i].hi < 0x80) continue;
        if (ranges) { rx_utf8_encode(v->ranges[i].lo < 0x80 ? 0x80 : v->ranges[i].lo, a); rx_utf8_encode(v->ranges[i].hi, b); }
        for (uint32_t l = a[0]; l <= b[0]; l++) lead[l & 15] |= (uint8_t)(1u << ((l >> 4) - 12));
    }
}
uint32_t rx_masks_after = 16;
/* What of a chain can be done by masks: its first steps, as long as they are one word each, or runs of a fixed length or without a limit. NULL: less
 * than two. `sharp`, as it goes back from where they end. */
static const rx_batch_masks *plan_masks(rx_ctx *x, const rx_batch_step *v, uint32_t n, uint32_t lead)
{
    rx_batch_masks k = {0};
    if (v[0].words && (v[0].words->before || v[0].words->after)) return NULL;
    for (uint32_t i = 0; i < n; i++) {
        const rx_batch_masks was = k;
        const rx_batch_words *const w = v[i].words;
        const bool star = !w && !v[i].max;
        if (w ? w->n != 1 || w->odd : v[i].gap || v[i].over || (star ? i && !v[i].sharp : v[i].min != v[i].max)) break;
        const uint32_t len = w ? w->len[0] : v[i].min;
        bool full = len + star + k.nops > MASK_OPS;
        for (uint32_t j = 0; j < (w ? len : 1) && !full; j++) {
            uint32_t s = 0;
            for (; s < k.nsets; s++) {
                if (k.set[s].one != !!w) continue;
                if (w ? k.set[s].text == w->v[0].text[j] && k.set[s].low == w->v[0].low[j]
                      : !memcmp(k.set[s].set, v[i].set, sizeof v[i].set) && k.set[s].high == v[i].high && k.set[s].ranges == v[i].ranges && k.set[s].nranges == v[i].nranges) break;
            }
            if (s == MASK_SETS) { full = true; break; }
            if (s == k.nsets) {
                k.nsets++;
                k.set[s].one = w;
                if (w) { k.set[s].text = w->v[0].text[j]; k.set[s].low = w->v[0].low[j]; }
                else { memcpy(k.set[s].set, v[i].set, sizeof v[i].set); k.set[s].high = v[i].high; k.set[s].ranges = v[i].ranges; k.set[s].nranges = v[i].nranges; }
            }
            if (w) k.op[k.nops++] = (uint8_t)s;
            else {
                for (uint32_t c = 0; c < len; c++) k.op[k.nops++] = (uint8_t)s;
                if (star) k.op[k.nops++] = (uint8_t)(s | MASK_STAR);
                k.of[i] = (uint8_t)s;
                k.set[s].run = k.set[s].run || star;
                k.set[s].counted = k.set[s].counted || len > 1 || !star;
            }
        }
        if (full) { k = was; break; }
        k.steps = (uint8_t)(i + 1);
        k.shortest += len;
        if (w && !k.probe) k.probe = (uint8_t)(k.nops - 1);
    }
    if (k.steps < 2 || k.steps <= lead) return NULL;
    for (uint32_t s = 0; s < k.nsets; s++) {
        if (k.set[s].one || k.set[s].high == HIGH_NONE || k.set[s].high == HIGH_BYTES) continue;
        rx_batch *const more = rx_alloc(x, sizeof *more);
        *more = (rx_batch){.high = k.set[s].high, .ranges = k.set[s].ranges, .nranges = k.set[s].nranges};
        high_leads(&(rx_batch_step){.high = more->high, .ranges = more->ranges, .nranges = more->nranges}, more->lead);
        k.set[s].more = more;
    }
    k.worth = 1200 / (3u * k.nsets + 2u * k.nops);      /* measured: that is about what 64 bytes take, by masks */
    rx_batch_masks *const r = rx_alloc(x, sizeof *r);
    *r = k;
    return r;
}
static uint8_t plan_chain(rx_ctx *x, const rx_hir *h, uint32_t ngroups, uint8_t (*at)[2], bool fast, rx_batch *q)
{
    parts t = {.x = x, .ngroups = ngroups, .at = at};
    rx_batch_step v[BATCH_STEPS] = {{0}};
    bool lazy[BATCH_STEPS] = {0}, sure[PARTS + 1] = {true};     /* sure: how far in that is does not depend on the word */
    rx_batch_edge where[PARTS + 1] = {{0, 0}};                  /* the place before each part */
    uint32_t n = 0, lead = 0;                   /* lead: runs before the first word */
    list all, one;
    if (!take_apart(&t, h) || t.n < 2) return BATCH_NONE;
    for (uint32_t i = 0; i < t.n; i++) {            /* before anything is allocated */
        const rx_hir *const one_of = t.v[i]->kind == RX_H_REP ? t.v[i]->u.sub : t.v[i];
        if (one_of->kind != RX_H_CLASS && !(one_of->kind == RX_H_LIT && one_of->n == 1) && !(t.v[i]->kind == RX_H_LOOK && !i) && !list_words(t.v[i], &one)) return BATCH_NONE;
    }
    for (uint32_t i = 0; i < t.n; n++) {
        const uint32_t from = i + (t.v[i]->kind == RX_H_LOOK);
        uint8_t len[PARTS + 1];
        uint32_t k = from;
        if (n == BATCH_STEPS) return BATCH_NONE;
        all = (list){.n = 1};
        for (; k < t.n && list_words(t.v[k], &one); k++) {
            bool edge = false, empty = false;
            for (uint32_t g = 1; g < ngroups; g++) edge = edge || at[g][0] == k || at[g][1] == k;
            for (uint32_t w = 0; w < all.n; w++) empty = empty || !all.len[w];
            if (edge && !empty && all.n * one.n > 1) break;     /* the words end where a group does, or it would depend on the word where that is */
            if (n && lead == n && !empty && one.odd) break;      /* the word to search for after a run is better without that */
            if (!cross(&all, &one)) break;
            len[k + 1] = all.len[0];
        }
        if (k > from) {
            rx_hir words = {.kind = RX_H_CAT, .n = k - i};
            uint8_t none[1][2];
            words.u.subs = rx_alloc(x, words.n * sizeof *words.u.subs);
            memcpy(words.u.subs, &t.v[i], words.n * sizeof t.v[i]);         /* they are not changed */
            const rx_batch_words *const w = plan_words(x, words.n == 1 ? t.v[i] : &words, 0, none, false);
            if (!w || w->after) return BATCH_NONE;
            v[n].words = w;
            if (from > i) { where[from] = where[i]; sure[from] = true; }
            for (uint32_t j = from + 1; j < k; j++) { where[j] = (rx_batch_edge){(int8_t)n, len[j]}; sure[j] = w->n == 1 && !(n && w->odd); }
        } else {
            const rx_hir *r = t.v[i];
            row run = {0};
            if (from > i) return BATCH_NONE;
            v[n].min = v[n].max = 1;
            if (r->kind == RX_H_REP) {
                if (!r->max) return BATCH_NONE;
                v[n].min = r->min;
                v[n].max = r->max == RX_INF ? 0 : r->max;
                lazy[n] = !r->greedy;
                r = r->u.sub;
            }
            if (!add(&run, r, STAR, true)) return BATCH_NONE;
            memcpy(v[n].set, run.v[0].set, 16);
            lead += lead == n;
            v[n].high = run.v[0].high;
            if (v[n].high == HIGH_RANGES) { v[n].ranges = r->u.ranges; v[n].nranges = r->n; }
            k = i + 1;
        }
        i = k;
        where[k] = (rx_batch_edge){(int8_t)(n + 1), 0};
        sure[k] = true;
    }
    if (n < 2 || lead == n || (lead && v[lead].words->odd) || !only_one_way(v, n, lazy) || !one_way_back(v, lead)) return BATCH_NONE;
    for (uint32_t g = 1; g < ngroups; g++) for (uint32_t e = 0; e < 2; e++) if (at[g][e] != NOWHERE && !sure[at[g][e]]) return BATCH_NONE;

    rx_batch_chain *const c = rx_alloc(x, sizeof *c + n * sizeof *v);
    rx_batch_edge (*const edges)[2] = rx_alloc(x, (ngroups + (size_t)1) * sizeof *edges);
    *c = (rx_batch_chain){.at = (const rx_batch_edge (*)[2])edges, .n = (uint8_t)n, .rare = 0xFF, .lead = (uint8_t)lead, .dense = fast ? 512 : 12};
    memcpy(c->v, v, n * sizeof *v);
    for (uint32_t g = 1; g < ngroups; g++) for (uint32_t e = 0; e < 2; e++) edges[g][e] = at[g][e] == NOWHERE ? (rx_batch_edge){-1, 0} : where[at[g][e]];
    q->words = v[lead].words;
    /* the rarest byte of a word that is always there; of the first one only if that is a single byte, as else it is found fast anyway */
    const bool longer = q->words->n == 1 && q->words->min > 1;
    uint32_t best = 256, last = 0;
    uint8_t high = 0;
    for (uint32_t i = lead + longer; i < n; i++) {
        const rx_batch_words *const w = v[i].words;
        for (uint32_t k = 0; w && w->n == 1 && k < w->len[0]; k++)
            if (!w->v[0].low[k] && w->v[0].text[k] < 0x80 && rx_byte_rank(w->v[0].text[k]) < best) { best = rx_byte_rank(w->v[0].text[k]); c->rare = w->v[0].text[k]; last = i; }
    }
    c->worth = !longer || best < rx_byte_rank(q->words->byte[0]) ? 256 : 2048;
    for (uint32_t i = lead, most = 1; i + 1 < n; i++) if (v[i].gap && v[i + 1].words->min > most) { most = v[i + 1].words->min; c->seek = (uint8_t)(i + 1); }
    bool gaps = false;
    for (uint32_t i = 0; i < n; i++) gaps = gaps || v[i].gap;
    for (uint32_t i = 0; i < n; i++) { if (gaps && v[i].over) return BATCH_NONE; c->over = c->over || v[i].over; }      /* going back in a gap, what failed could be a match from further to the left */
    for (uint32_t i = lead; i-- > 0 && !c->near_min;) { add_step(c->near, &c->near_high, &v[i]); c->near_min = (uint8_t)(v[i].min < 4 ? v[i].min : 4); }
    if (!gaps) {                                /* the longest word after the first */
        uint32_t most = 2;
        for (uint32_t i = lead + 1u; i < n; i++) if (v[i].words && !v[i].words->odd && v[i].words->min > most) { most = v[i].words->min; c->seek = (uint8_t)i; }
        if (longer && most < 4) c->seek = 0;
    }
    for (uint32_t i = 1; i < n; i++) {
        rx_batch_step *const a = &c->v[i];
        const rx_batch_step *const b = &c->v[i - 1];
        if (a->words) continue;
        a->sharp = !b->words ? b->min && !runs_overlap(a, b) : !b->words->odd;
        for (uint32_t k = 0; b->words && k < b->words->n; k++) {
            const uint32_t e = b->words->len[k] - 1u;
            const uint8_t y = b->words->v[k].text[e];
            if (y >= 0x80 ? a->high != HIGH_NONE : set_has(a->set, y) || set_has(a->set, y ^ b->words->v[k].low[e])) a->sharp = false;
        }
    }
    c->check = !gaps && c->seek;
    c->gaps = gaps || c->seek || c->over;                  /* that function is for both */
    c->other = 0xFF;
    if (!c->seek && c->rare != 0xFF) {
        uint32_t next = 256;
        for (uint32_t i = lead; i < n; i++) {
            const rx_batch_words *const w = v[i].words;
            for (uint32_t k = 0; w && w->n == 1 && k < w->len[0]; k++) {
                const uint8_t b = w->v[0].text[k];
                if (!w->v[0].low[k] && b < 0x80 && b != c->rare && rx_byte_rank(b) < next) { next = rx_byte_rank(b); c->other = b; c->other_step = (uint8_t)i; c->other_off = (uint8_t)k; }
            }
        }
    }
    if (gaps) c->dense = 4;                     /* those that fail take little time */
    c->must = 0xFF;
    c->word_worth = gaps ? 128 : 32;            /* without gaps it is nearly always a match */
    for (uint32_t i = lead; c->seek && i <= c->seek; i++) add_step(c->word_upto, &c->word_high, &v[i]);
    if (c->seek && gaps) { last = c->seek; c->worth = 128; c->must = c->rare; if (c->rare == 0xFF) c->rare = 0; }
    for (uint32_t i = lead; c->rare != 0xFF && i <= last; i++) add_step(c->upto, &c->upto_high, &v[i]);
    for (uint32_t i = 0; i < n; i++) { add_step(c->all, &high, &v[i]); c->open = c->open || (!v[i].words && !v[i].max); }
    c->lines = !set_has(c->all, '\n');
    if (!gaps) c->masks = plan_masks(x, c->v, n, lead);
    q->chain = c;
    return BATCH_CHAIN;
}

/* Runs of which some can be missing or repeated, see rx_batch_parts: \d+(?:\.\d+)?   \d{1,2}:\d{2}(?::\d{2})?   \d{1,3}(?:,\d{3})+ */
typedef struct { rx_batch_part v[PART_STEPS]; uint32_t n, ngroups; uint8_t (*at)[2]; } pieces;
static bool one_char(const rx_hir *h) { return h->kind == RX_H_CLASS || (h->kind == RX_H_LIT && h->n == 1); }
static bool add_run(pieces *t, const rx_hir *h, uint32_t min, uint32_t max, uint32_t in)
{
    row one = {0};
    if (t->n == PART_STEPS || !add(&one, h, ONCE, true)) return false;
    rx_batch_step *const v = &t->v[t->n].run;
    memcpy(v->set, one.v[0].set, sizeof v->set);
    v->high = one.v[0].high;
    if (v->high == HIGH_RANGES) { v->ranges = h->u.ranges; v->nranges = h->n; }
    v->min = min;
    v->max = max;
    t->v[t->n++].of = (uint8_t)in;
    return true;
}
static bool gather(pieces *t, const rx_hir *h, uint32_t in)      /* in: 1 + the group it is part of */
{
    switch (h->kind) {
    case RX_H_EMPTY: return true;
    case RX_H_CLASS: return add_run(t, h, 1, 1, in);
    case RX_H_LIT:
        for (uint32_t i = 0; i < h->n; i++) {
            rx_hir b = *h;
            b.n = 1;
            b.u.bytes = h->u.bytes + i;
            if (!add_run(t, &b, 1, 1, in)) return false;
        }
        return true;
    case RX_H_CAT:
        for (uint32_t i = 0; i < h->n; i++) if (!gather(t, h->u.subs[i], in)) return false;
        return true;
    case RX_H_CAP: {
        const uint32_t from = t->n;
        if ((in && t->v[in - 1].kind != PART_OPT) || !gather(t, h->u.sub, in) || t->n == from) return false;       /* which time is it? */
        if (h->min < t->ngroups) { t->at[h->min][0] = (uint8_t)from; t->at[h->min][1] = (uint8_t)t->n; }
        return true;
    }
    case RX_H_REP: {
        if (!h->max || (!h->greedy && h->min != h->max)) return false;
        if (one_char(h->u.sub)) return add_run(t, h->u.sub, h->min, h->max == RX_INF ? 0 : h->max, in);
        if (h->min) {                           /* some of them one after the other, and then * */
            if (h->min > 8) return false;
            for (uint32_t i = 0; i < h->min; i++) if (!gather(t, h->u.sub, in)) return false;
            if (h->min == h->max) return true;
        }
        const uint32_t g = t->n;
        if (in || g == PART_STEPS || (h->max != RX_INF && h->max != 1)) return false;
        t->v[g].kind = h->max == 1 ? PART_OPT : PART_STAR;
        t->n++;
        if (!gather(t, h->u.sub, g + 1)) return false;
        t->v[g].inside = (uint8_t)(t->n - g - 1);
        for (uint32_t i = g + 1; i < t->n; i++) if (t->v[i].run.min) return true;
        return false;                           /* it can be empty */
    }
    default: return false;
    }
}
/* Whether a member of `a` can be the next character after step i, or the one before it; of a group: after or before all of it. */
static bool meets_in(const rx_batch_part *v, uint32_t lo, uint32_t hi, const rx_batch_step *a, bool after, bool *sure)
{
    for (uint32_t k = lo; k < hi && !*sure; k++) {
        const rx_batch_step *const b = &v[after ? k : hi - 1 - (k - lo)].run;
        if (runs_overlap(a, b)) return true;
        *sure = b->min != 0;                    /* what is further on does not come next */
    }
    return false;
}
static bool meets(const pieces *t, uint32_t i, const rx_batch_step *a, bool after)
{
    const rx_batch_part *const v = t->v;
    bool sure = false;
    uint32_t j = i;
    if (v[i].of) {
        const uint32_t g = v[i].of - 1u, lo = g + 1, hi = lo + v[g].inside;
        if (after ? meets_in(v, i + 1, hi, a, true, &sure) : meets_in(v, lo, i, a, false, &sure)) return true;
        if (sure) return false;
        if (v[g].kind != PART_OPT && meets_in(v, lo, hi, a, after, &sure)) return true;
        j = g;
    }
    for (;;) {
        if (after) { j += 1u + v[j].inside; if (j >= t->n) return false; }
        else { if (!j) return false; j--; if (v[j].of) j = v[j].of - 1u; }
        sure = false;
        if (v[j].kind == PART_RUN ? meets_in(v, j, j + 1, a, after, &sure) : meets_in(v, j + 1, j + 1 + v[j].inside, a, after, &sure)) return true;
        if (v[j].kind == PART_RUN && sure) return false;
    }
}
/* Whether the character next to step i (`after` it or before) tells how often it comes. Else there may be more than one way to match. */
static bool plain_choice(const pieces *t, uint32_t i, bool after)
{
    const rx_batch_part *const v = t->v;
    if (v[i].kind == PART_RUN) return (v[i].run.max && v[i].run.min == v[i].run.max) || !meets(t, i, &v[i].run, after);
    for (uint32_t k = 0; k < v[i].inside; k++) {
        const rx_batch_step *const f = &v[after ? i + 1 + k : i + v[i].inside - k].run;
        if (meets(t, i, f, after)) return false;
        if (f->min) break;
    }
    return true;
}
/* Whether nothing has to come after step i, or after that group. */
static bool may_end(const pieces *t, uint32_t i)
{
    if (t->v[i].of) {
        const uint32_t g = t->v[i].of - 1u;
        for (uint32_t k = i + 1; k <= g + t->v[g].inside; k++) if (t->v[k].run.min) return false;
        i = g;
    }
    for (uint32_t j = i + 1u + t->v[i].inside; j < t->n; j += 1u + t->v[j].inside) if (t->v[j].kind == PART_RUN && t->v[j].run.min) return false;
    return true;
}
/* Whether step k can be the key; *look: see there. Work must not grow faster than the text: what an attempt goes over again and again, as there are more
 * keys in it, has to end in a match. */
static bool can_be_key(const pieces *t, uint32_t k, bool starts, uint32_t *look)
{
    enum { LONG_RUN = 64 };
    const rx_batch_part *const v = t->v;
    const rx_batch_step *const key = &v[k].run;
    uint32_t most = 0;
    bool again = false;
    for (uint32_t i = 0; i < k; i++) {
        if (v[i].kind > PART_OPT || !plain_choice(t, i, false)) return false;
        if (v[i].kind) continue;
        again = again || runs_overlap(&v[i].run, key);
        if (starts && !v[i].of && v[i].run.min) return false;
        most = !v[i].run.max || v[i].run.max > LONG_RUN || most > 1024 ? UINT32_MAX / 2 : most + v[i].run.max * (v[i].run.high > HIGH_BYTES ? 4 : 1);
    }
    if (again && (starts || most > 256)) return false;
    *look = again ? most : 0;
    for (uint32_t i = k + 1; i < t->n; i++) {
        if (v[i].kind == PART_RUN) { if ((!v[i].run.max || v[i].run.max > LONG_RUN) && runs_overlap(&v[i].run, key) && !may_end(t, i)) return false; }
        else if (v[i].kind != PART_OPT) for (uint32_t j = i + 1; j <= i + v[i].inside; j++) if (runs_overlap(&v[j].run, key) && !may_end(t, i)) return false;
    }
    return true;
}
/* The byte that is all there is to a step, which *low can be in too; 0xFF: there is more. */
static uint8_t byte_of(const rx_batch_step *v, uint8_t *low)
{
    uint8_t b[2] = {0xFF, 0xFF};
    uint32_t n = 0;
    *low = 0;
    if (v->high) return 0xFF;
    for (uint32_t i = 0; i < 0x80; i++) if (set_has(v->set, i)) { if (n == 2) return 0xFF; b[n++] = (uint8_t)i; }
    if (n == 2) { *low = 0x20; return (b[0] | 0x20) == b[1] && ascii_word(b[1]) && b[1] >= 'a' ? b[1] : 0xFF; }
    return b[0];
}
static uint32_t common(const rx_batch_step *v)          /* how common its most common member is */
{
    uint32_t r = v->high > HIGH_BYTES || v->high == HIGH_NONE ? 0 : 255;
    for (uint32_t i = 0; i < 0x80; i++) if (set_has(v->set, i) && rx_byte_rank((uint8_t)i) > r) r = rx_byte_rank((uint8_t)i);
    return r;
}
static uint8_t plan_parts(rx_ctx *x, const rx_hir *h, uint32_t ngroups, uint8_t (*at)[2], bool rare, rx_batch *q)
{
    pieces *const t = rx_alloc(x, sizeof *t);
    uint32_t key = PART_STEPS, look = 0, best = 256;
    bool starts = false;
    memset(t, 0, sizeof *t);
    t->ngroups = ngroups;
    t->at = at;
    if (rare || !gather(t, h, 0)) return BATCH_NONE;
    const rx_batch_part *const v = t->v;
    for (uint32_t i = 0; i < t->n; i++) if (!plain_choice(t, i, true)) return BATCH_NONE;
    for (uint32_t i = 0; i < t->n; i++) {
        uint8_t low;
        uint32_t far;
        const rx_batch_step *const s = &v[i].run;
        if (v[i].kind || v[i].of || s->min != 1 || s->max != 1 || byte_of(s, &low) == 0xFF) continue;
        const uint32_t r = common(s);
        if (r < best && can_be_key(t, i, false, &far)) { best = r; key = i; look = far; }
    }
    for (uint32_t i = 0; i < t->n && key == PART_STEPS; i++) {
        if (v[i].kind || v[i].of || !v[i].run.min) continue;
        if (v[i].run.max || v[i].run.high == HIGH_BYTES || v[i].run.high == HIGH_CHARS || !can_be_key(t, i, true, &look)) return BATCH_NONE;
        key = i;
        starts = true;
    }
    if (key == PART_STEPS) return BATCH_NONE;
    rx_batch_parts *const p = rx_alloc(x, sizeof *p + t->n * sizeof *v);
    uint8_t (*const places)[2] = rx_alloc(x, (ngroups + (size_t)1) * sizeof *places);
    *p = (rx_batch_parts){.at = (const uint8_t (*)[2])places, .n = (uint8_t)t->n, .key = (uint8_t)key, .starts = starts, .look = look};
    memcpy(places, at, (ngroups + (size_t)1) * sizeof *places);
    memcpy(p->v, v, t->n * sizeof *v);
    if (starts) high_leads(&v[key].run, p->lead);
    else p->byte = byte_of(&v[key].run, &p->low);
    /* the most telling place at a fixed distance from the key */
    best = 230;
    for (int dir = 1; dir >= -1 && !starts; dir -= 2) {
        int off = 0;
        bool via = false;
        for (uint32_t j = key; dir > 0 ? j + 1 < t->n : j > 0;) {
            j += (uint32_t)dir;
            const rx_batch_step *const s = &v[j].run;
            if (v[j].kind || v[j].of || !s->min) break;
            for (uint32_t k = 0; k < s->min && off < PART_NEAR && off > -PART_NEAR; k++) {
                off += dir;
                if (common(s) < best) { best = common(s); p->off = (int8_t)off; p->high = s->high; p->via = via; memcpy(p->second, s->set, sizeof p->second); }
                via = via || s->high;
            }
            if (s->min != s->max || off == PART_NEAR || off == -PART_NEAR) break;
        }
    }
    q->parts = p;
    return BATCH_PARTS;
}

/* ---- ^ and $ of lines ----------------------------------------------------------------------- */

static void first_of_run(rx_batch_lines *p, const rx_batch_step *v)
{
    for (uint32_t i = 0; i < 16; i++) p->first[i] |= v->set[i];
    p->high = p->high || v->high != HIGH_NONE;
}
/* The steps of t from `from` on, without a group's own step; NULL: there is more than one way to match, or a match can be empty. eol: a line end has to come
 * after them, which is a step as any other as far as that is concerned. */
static const rx_batch_parts *plan_way(rx_ctx *x, const pieces *t, uint32_t from, bool eol, rx_batch_lines *q)
{
    pieces *const w = rx_alloc(x, sizeof *w);
    *w = *t;
    w->n = t->n - from;
    if (!w->n || w->n + eol > PART_STEPS) return NULL;
    memmove(w->v, t->v + from, w->n * sizeof *w->v);
    for (uint32_t i = 0; i < w->n; i++) w->v[i].of = w->v[i].of > from ? (uint8_t)(w->v[i].of - from) : 0;
    bool some = false;
    for (uint32_t i = 0; i < w->n; i++) {
        const rx_batch_step *const s = &w->v[i].run;
        some = some || (!w->v[i].kind && !w->v[i].of && s->min);
        const uint32_t most = s->max > s->min ? s->max : s->min;
        if (most > 1000) return NULL;
        if (4 * most + 16 > q->slack) q->slack = 4 * most + 16;
    }
    if (!some) return NULL;
    if (eol) {
        w->v[w->n] = (rx_batch_part){.run = {.min = 1, .max = 1}};
        set_add(w->v[w->n++].run.set, '\n');
    }
    for (uint32_t i = 0; i < w->n; i++) if (!plain_choice(w, i, true)) return NULL;
    w->n -= eol;
    for (uint32_t i = 0; i < w->n; i++) {       /* what it can begin with */
        if (w->v[i].kind) continue;
        first_of_run(q, &w->v[i].run);
        if (!w->v[i].run.min) continue;
        if (!w->v[i].of) break;
        i = w->v[i].of - 1u + w->v[w->v[i].of - 1u].inside;     /* or with what is after the group */
    }
    uint8_t (*const places)[2] = rx_alloc(x, (t->ngroups + (size_t)1) * sizeof *places);
    for (uint32_t g = 0; g <= t->ngroups; g++) {
        const uint32_t a = t->at[g][0], b = t->at[g][1], in = t->v[0].inside;
        places[g][0] = places[g][1] = NOWHERE;
        if (a == NOWHERE || (from > 1 && a && b <= in + 1u)) continue;          /* it is in the part that is left out */
        places[g][0] = (uint8_t)(a > from ? a - from : 0);
        places[g][1] = (uint8_t)(b > from ? b - from : 0);
    }
    rx_batch_parts *const p = rx_alloc(x, sizeof *p + w->n * sizeof *w->v);
    *p = (rx_batch_parts){.at = (const uint8_t (*)[2])places, .n = (uint8_t)w->n};
    memcpy(p->v, w->v, w->n * sizeof *w->v);
    return p;
}
/* The rarest step that every match has, if it has few members: where there is none of those, there is no need to look at lines.
 * over: before v there can be line ends. */
static void find_must(rx_batch_lines *p, const rx_batch_part *v, uint32_t n, bool over)
{
    uint32_t best = 256;
    for (uint32_t i = 0; i < n; i++) {
        const rx_batch_step *const s = &v[i].run;
        uint8_t b[3] = {0};
        uint32_t k = 0;
        if (v[i].kind) continue;
        for (uint32_t c = 0; c < 0x80; c++) if (set_has(s->set, c)) { if (k < 3) b[k] = (uint8_t)c; k++; }
        if (over && p->musts && !p->over) break;        /* one that tells the line is worth more */
        if (!v[i].of && s->min && !s->high && k <= 3 && !set_has(s->set, '\n') && common(s) < best) {
            best = common(s);
            p->musts = (uint8_t)k;
            p->over = over;
            for (uint32_t j = 0; j < 3; j++) p->must[j] = b[j < k ? j : 0];
        }
        over = over || set_has(s->set, '\n');
    }
}
static bool any_run(const rx_hir *h) { return h->kind == RX_H_REP && !h->min && h->max == RX_INF && h->greedy && h->u.sub->kind == RX_H_CLASS; }
static uint8_t plan_lines(rx_ctx *x, const rx_hir *h, uint32_t ngroups, uint8_t (*at)[2], bool rare, rx_batch *q)
{
    if (h->kind != RX_H_CAT || !h->n) return BATCH_NONE;
    const bool from = h->u.subs[0]->kind == RX_H_LOOK, to = h->n > 1 && h->u.subs[h->n - 1]->kind == RX_H_LOOK;
    if ((from && h->u.subs[0]->look != RX_L_START_LF) || (to && h->u.subs[h->n - 1]->look != RX_L_END_LF)) return BATCH_NONE;
    const uint32_t n = h->n - from - to;
    const rx_hir *const *const v = (const rx_hir *const *)h->u.subs + from;
    rx_batch_lines *const p = rx_alloc(x, sizeof *p);
    *p = (rx_batch_lines){.from = from, .to = to};
    if (n == 3 && ngroups <= 1 && any_run(v[0]) && any_run(v[2])) {
        row t = {0};
        uint8_t none[1][2];
        if (!add(&t, v[0]->u.sub, ONCE, true) || !add(&t, v[2]->u.sub, ONCE, true) || !same_items(&t.v[0], &t.v[1]) || set_has(t.v[0].set, '\n')) return BATCH_NONE;
        const rx_batch_words *const w = plan_words(x, v[1], 0, none, false);
        if (!w || w->odd || w->before || w->after || w->min < 2) return BATCH_NONE;
        for (uint32_t i = 0; i < w->n; i++) for (uint32_t k = 0; k < w->len[i]; k++) {       /* they have to be able to be part of the runs */
            const uint8_t b = w->v[i].text[k], other = b ^ w->v[i].low[k];
            if (b >= 0x80 ? t.v[0].high != HIGH_BYTES : !set_has(t.v[0].set, b) || !set_has(t.v[0].set, other)) return BATCH_NONE;
        }
        p->run = (rx_batch_step){.high = t.v[0].high};
        memcpy(p->run.set, t.v[0].set, sizeof p->run.set);
        if (p->run.high == HIGH_RANGES) { p->run.ranges = v[0]->u.sub->u.ranges; p->run.nranges = v[0]->u.sub->n; }
        p->mode = LINES_WORD;
        p->words = w;
        q->lines = p;
        return BATCH_LINES;
    }
    if (!from && !to) return BATCH_NONE;
    pieces *const t = rx_alloc(x, sizeof *t);
    memset(t, 0, sizeof *t);
    t->ngroups = ngroups;
    t->at = at;
    for (uint32_t i = 0; i < n; i++) if (!gather(t, v[i], 0)) return BATCH_NONE;
    const rx_batch_step *const run = &t->v[0].run;
    if (!from) {
        if (t->n != 1 || t->v[0].kind || !run->min || run->min > 1000 || run->max > 1000 || (set_has(run->set, '\n') && (run->min > 1 || run->max))) return BATCH_NONE;
        p->mode = LINES_END;
        p->run = *run;
        first_of_run(p, run);
        if (!(p->way[0] = plan_way(x, t, 0, false, p))) return BATCH_NONE;      /* for its groups */
        find_must(p, t->v, 1, false);
        q->lines = p;
        return BATCH_LINES;
    }
    const rx_batch_step *const next = &t->v[1].run;
    uint32_t members = 0;
    for (uint32_t i = 0; i < 16; i++) members += (uint32_t)__builtin_popcount(run->set[i]);
    if (t->n > 1 && !t->v[0].kind && !run->max && run->min <= 1 && set_has(run->set, '\n') && members <= 8) {     /* most keys have none of it before them */
        if (t->v[1].kind || t->v[1].of || next->min != 1 || next->max != 1 || (p->key = byte_of(next, &p->low)) == 0xFF || runs_overlap(run, next)) return BATCH_NONE;
        p->mode = LINES_KEY;
        p->run = *run;
    } else if (rare) return BATCH_NONE;
    const uint32_t in = t->v[0].kind == PART_OPT ? t->v[0].inside : 0;
    if (in && !plain_choice(t, 0, true)) {
        for (uint32_t i = 1; i <= in; i++) t->v[i].of = 0;
        p->way[0] = plan_way(x, t, 1, to, p);
        p->way[1] = plan_way(x, t, in + 1, to, p);
        if (!p->way[1]) return BATCH_NONE;
    } else p->way[0] = plan_way(x, t, 0, to, p);
    if (!p->way[0]) return BATCH_NONE;
    const rx_batch_parts *const all = p->way[p->way[1] != NULL];
    bool over = false;                      /* in the optional part that way[1] is without */
    for (uint32_t i = 1; p->way[1] && i <= in; i++) over = over || (!t->v[i].kind && set_has(t->v[i].run.set, '\n'));
    if (p->mode == LINES_FROM) find_must(p, all->v, all->n, over);
    q->lines = p;
    return BATCH_LINES;
}

/* All that planning needs, and where it writes. */
typedef struct { rx_ctx *x; uint32_t ngroups; uint8_t (*at)[2]; bool rare, fast, lf; rx_batch *q; rx_batch_place *place; } plan;
static void again(const plan *p)
{
    *p->q = (rx_batch){0};
    memset(p->at, NOWHERE, (p->ngroups + (size_t)1) * sizeof *p->at);
}
static uint8_t try_row(const plan *p, const rx_hir *h)
{
    row t = {.ngroups = p->ngroups, .at = p->at};
    again(p);
    return lay_out(&t, h) ? shape_of(p->x, &t, p->q, p->place, p->rare) : BATCH_NONE;
}
static uint8_t try_phrase(const plan *p, const rx_hir *h) { again(p); return plan_phrase(p->x, h, p->ngroups, p->at, p->q, p->place); }
static uint8_t try_parts(const plan *p, const rx_hir *h) { again(p); return plan_parts(p->x, h, p->ngroups, p->at, p->rare, p->q); }
static uint8_t try_lines(const plan *p, const rx_hir *h) { again(p); return p->lf ? plan_lines(p->x, h, p->ngroups, p->at, p->rare, p->q) : BATCH_NONE; }
static uint8_t try_chain(const plan *p, const rx_hir *h) { again(p); return plan_chain(p->x, h, p->ngroups, p->at, p->fast, p->q); }

/* ---- \b ------------------------------------------------------------------------------------- */

/* A literal or class that has only word characters, as the \b of that kind sees them. */
static bool in_words(const rx_hir *h, uint8_t kind)
{
    if (h->kind == RX_H_LIT) { for (uint32_t i = 0; i < h->n; i++) if (!ascii_word(h->u.bytes[i])) return false; return h->n != 0; }
    if (h->kind != RX_H_CLASS || !h->n) return false;
#if RX_WITH_UNICODE_PERL
    size_t w = 0;
#endif
    for (uint32_t i = 0; i < h->n; i++) {
        const rx_range r = h->u.ranges[i];
        for (uint32_t b = r.lo; b <= r.hi && b < 0x80; b++) if (!ascii_word((uint8_t)b)) return false;
        if (r.hi < 0x80) continue;
        if (kind != 2 || !h->unicode) return false;
#if RX_WITH_UNICODE_PERL
        const uint32_t lo = r.lo < 0x80 ? 0x80 : r.lo;
        while (w < rx_uni_nperl_word && rx_uni_perl_word[w].hi < lo) w++;
        if (w == rx_uni_nperl_word || rx_uni_perl_word[w].lo > lo || rx_uni_perl_word[w].hi < r.hi) return false;
#else
        return false;
#endif
    }
    return true;
}
/* \w+ and the like, without a limit, with all that \b takes for a word. */
static bool all_words(const rx_hir *h, uint8_t kind)
{
    if (h->kind != RX_H_REP || h->max != RX_INF || !h->greedy || h->u.sub->kind != RX_H_CLASS) return false;
    const rx_hir *const c = h->u.sub;
    uint8_t high;
    uint32_t n = 0;
    if (!in_words(c, kind) || !high_part(c, &high) || high != (kind == 2 ? HIGH_WORD : HIGH_NONE)) return false;
    for (uint32_t i = 0; i < c->n; i++) for (uint32_t b = c->u.ranges[i].lo; b <= c->u.ranges[i].hi && b < 0x80; b++) n++;
    return n == 63;
}
static const rx_hir *part_at(const rx_hir *h, bool last)
{
    while (h->kind == RX_H_CAP || (h->kind == RX_H_CAT && h->n) || (h->kind == RX_H_REP && h->min == h->max && h->min && (h->u.sub->kind == RX_H_CAT || h->u.sub->kind == RX_H_CAP))) h = h->kind != RX_H_CAT ? h->u.sub : h->u.subs[last ? h->n - 1 : 0];
    return h;
}
static const rx_hir *subs_from(rx_ctx *x, const rx_hir *h, uint32_t from, uint32_t to)
{
    if (to - from == 1) return h->u.subs[from];
    rx_hir *const r = rx_alloc(x, sizeof *r);
    *r = *h;
    r->u.subs = h->u.subs + from;
    r->n = to - from;
    return r;
}
/* [a-z_]\w* at the start becomes \w+, and what is to come first goes to `start`. NULL: it does not begin like that. */
static const rx_hir *merge_start(rx_ctx *x, const rx_hir *h, uint8_t kind, uint8_t *start)
{
    if (h->kind != RX_H_CAP && (h->kind != RX_H_CAT || !h->n)) return NULL;
    rx_hir *const r = rx_alloc(x, sizeof *r), *first;
    *r = *h;
    if (h->kind == RX_H_CAP) {
        const rx_hir *const sub = merge_start(x, h->u.sub, kind, start);
        if (!sub) return NULL;
        first = rx_alloc(x, sizeof *first);
        *first = *sub;
        r->u.sub = first;
        return r;
    }
    const rx_hir *const a = h->u.subs[0];
    const bool two = h->n > 1 && a->kind == RX_H_CLASS && in_words(a, kind) && all_words(h->u.subs[1], kind) && !h->u.subs[1]->min;
    first = rx_alloc(x, sizeof *first);
    if (two) {
        for (uint32_t i = 0; i < a->n; i++) { if (a->u.ranges[i].hi >= 0x80) return NULL; for (uint32_t b = a->u.ranges[i].lo; b <= a->u.ranges[i].hi; b++) set_add(start, b); }
        *first = *h->u.subs[1];
        first->min = 1;
        if (h->n == 2) return first;
    } else {
        const rx_hir *const sub = merge_start(x, a, kind, start);
        if (!sub) return NULL;
        *first = *sub;
    }
    r->n = h->n - two;
    r->u.subs = rx_alloc(x, r->n * sizeof *r->u.subs);
    memcpy(r->u.subs, h->u.subs + two, r->n * sizeof *r->u.subs);
    r->u.subs[0] = first;
    return r;
}
static uint8_t look_kind(const rx_hir *h) { return h->kind != RX_H_LOOK ? 0 : h->look == RX_L_WORD_A ? 1 : h->look == RX_L_WORD_U ? 2 : 0; }

/* Whether the last step of a chain leaves no choice where it ends: if \b does not hold there, it would not after less of it. */
static bool ends_one_way(const rx_batch *q, const rx_hir *last, uint8_t kind)
{
    const rx_batch_step *const v = &q->chain->v[q->chain->n - 1];
    for (uint32_t i = 0; i < q->chain->n; i++) if (q->chain->v[i].gap || q->chain->v[i].over) return false;        /* another place for what comes after it could do */
    if (v->words) return v->words->n == 1;
    return v->min && !v->gap && (last->kind != RX_H_REP || last->greedy) && in_words(last->kind == RX_H_REP ? last->u.sub : last, kind);
}
/* Patterns with \b at the start, the end or both that have no shape as they are. Most often it says nothing that is not so anyway, as in
 * \b\w+\b; else it is looked at for every match. That is right only if no other match is lost by that: see each. */
static uint8_t plan_bounded(const plan *p, const rx_hir *h)
{
    if (h->kind != RX_H_CAT || h->n < 2) return BATCH_NONE;
    uint8_t before = look_kind(h->u.subs[0]), after = look_kind(h->u.subs[h->n - 1]), kind = before ? before : after, k;
    const uint32_t from = before != 0, to = h->n - (after != 0);
    if (!kind || from >= to || (before && after && before != after)) return BATCH_NONE;
    const rx_hir *const part = subs_from(p->x, h, from, to), *const first = part_at(part, false), *const last = part_at(part, true);
    const bool one = first == last, open = all_words(last, kind);
    const bool ends = open && (last->min || (part->kind == RX_H_CAT && part->n > 1 && part->u.subs[part->n - 1] == last && in_words(part->u.subs[part->n - 2], kind)));

    /* \w+ takes all of a word, so it ends with it, and the first match begins with one. The next does too if this one does not end within a word */
    const uint8_t left_after = ends ? 0 : after;
    if (all_words(first, kind) && first->min && !left_after && (!before || open || (last->kind == RX_H_LIT && last->u.bytes[last->n - 1] < 0x80 && !ascii_word(last->u.bytes[last->n - 1])))) {
        if ((k = try_row(p, part)) || (k = try_phrase(p, part)) || (k = try_chain(p, part))) {
            p->q->skip = before; p->q->tail = after;
            if (k != BATCH_RUN) p->q->before = before;      /* one that has to be left out can overlap one that is right */
            return k;
        }
    }
    /* \b\w{5,8}\b: whole words, the length of which is looked at */
    if (one && before && after && first->kind == RX_H_REP && first->min && first->min != first->max && first->max != RX_INF && first->greedy && in_words(first->u.sub, kind) && part == first) {
        rx_hir *const r = rx_alloc(p->x, sizeof *r);
        *r = *first;
        r->max = RX_INF;
        if ((k = try_row(p, r)) == BATCH_RUN) {
            p->q->whole = first->max;
            if (all_words(r, kind)) p->q->skip = p->q->tail = kind; else p->q->before = p->q->after = kind;
            return k;
        }
    }
    /* runs: a match has only word characters, so one that begins where a word does overlaps none that begins earlier */
    k = try_row(p, part);
    if (k == BATCH_FIXED) { p->q->before = before; p->q->after = after; return k; }     /* here each place is looked at */
    if ((k == BATCH_RUN || k == BATCH_WORD) && !p->q->max) {
        bool in = true;
        const rx_hir *const only = one ? first : NULL;
        if (only) in = in_words(only->kind == RX_H_REP ? only->u.sub : only, kind);
        else in = in_words(first, kind) && in_words(last->kind == RX_H_REP ? last->u.sub : last, kind);
        if (in) { p->q->before = before; p->q->after = left_after; p->q->tail = after; return k; }
    }
    /* words and a run: `before` belongs to the words */
    const rx_hir *const start = before && after ? subs_from(p->x, h, 0, to) : part;
    if (after && last->kind == RX_H_REP && last->min && in_words(last->u.sub, kind) && (k = try_phrase(p, before ? start : part)) && p->q->close == 0xFF) { p->q->after = left_after; p->q->tail = after; return k; }
    /* a chain that begins with words, or with a run: then where that begins is known once the word after it is found */
    if (after && (k = try_chain(p, before ? start : part)) && p->q->chain->v[0].words && ends_one_way(p->q, last, kind)) { p->q->after = left_after; p->q->tail = after; return k; }
    if (before) {
        uint8_t set[16] = {0};
        const rx_hir *const merged = merge_start(p->x, part, kind, set);
        if (merged && (k = try_chain(p, merged)) && !p->q->chain->v[0].words && (!after || ends_one_way(p->q, last, kind))) {
            p->q->before = before; p->q->after = left_after; p->q->tail = after; p->q->starts = 1;
            memcpy(p->q->start, set, sizeof set);
            return k;
        }
        if (in_words(first->kind == RX_H_REP ? first->u.sub : first, kind) && (k = try_chain(p, part)) && !p->q->chain->v[0].words && p->q->chain->v[0].min && (!after || ends_one_way(p->q, last, kind))) {
            p->q->before = before; p->q->after = left_after; p->q->tail = after;
            return k;
        }
    }
    return BATCH_NONE;
}

/* [a-z_]\w*\s*\(: as \w+\s*\(, but from the first that can be the start on. */
static uint8_t plan_slide(const plan *p, const rx_hir *h)
{
    for (uint8_t kind = 2; kind; kind--) {
        uint8_t set[16] = {0};
        const rx_hir *const merged = merge_start(p->x, h, kind, set);
        if (!merged || !try_chain(p, merged) || p->q->chain->v[0].words) continue;
        p->q->starts = 2;
        memcpy(p->q->start, set, sizeof set);
        return BATCH_CHAIN;
    }
    return BATCH_NONE;
}

static void own_parts(rx_ctx *x, const rx_batch_parts *p)
{
    for (uint32_t i = 0; p && i < p->n; i++) {
        rx_batch_step *const v = (rx_batch_step *)(uintptr_t)&p->v[i].run;
        if (v->nranges) v->ranges = own_ranges(x, v->ranges, v->nranges);
    }
}
void rx_batch_plan(rx_ctx *x, const rx_hir *h, uint32_t ngroups, bool rare, bool fast, bool copy, bool lf, rx_batch *q)
{
    row t = {.ngroups = ngroups};
    rx_batch_place place[PLACES] = {{FROM_START, 0}};
    t.at = rx_alloc(x, (ngroups + (size_t)1) * sizeof *t.at);
    const plan p = {x, ngroups, t.at, rare, fast, lf, q, place};
    uint8_t kind = BATCH_NONE;
    again(&p);
    if ((q->words = plan_words(x, h, ngroups, t.at, false))) {
        kind = BATCH_WORDS;
        place[1] = (rx_batch_place){FROM_END, 0};
    } else if (!(kind = try_row(&p, h)) && !(kind = try_phrase(&p, h)) && !(kind = try_chain(&p, h)) && !(kind = plan_bounded(&p, h)) && !(kind = plan_slide(&p, h)) && !(kind = try_parts(&p, h))) kind = try_lines(&p, h);
    if (!kind) { *q = (rx_batch){0}; return; }
    if (copy) {                                 /* the HIR is not ours to keep */
        if (q->nranges) q->ranges = own_ranges(x, q->ranges, q->nranges);
        for (uint32_t i = 0; kind == BATCH_CHAIN && i < q->chain->n; i++) {
            rx_batch_step *const v = (rx_batch_step *)(uintptr_t)&q->chain->v[i];
            if (v->nranges) v->ranges = own_ranges(x, v->ranges, v->nranges);
        }
        if (kind == BATCH_PARTS) own_parts(x, q->parts);
        if (kind == BATCH_LINES) {
            own_parts(x, q->lines->way[0]);
            own_parts(x, q->lines->way[1]);
            rx_batch_step *const v = (rx_batch_step *)(uintptr_t)&q->lines->run;
            if (v->nranges) v->ranges = own_ranges(x, v->ranges, v->nranges);
        }
    }
    q->ngroups = ngroups;
    q->kind = kind;
    if (kind >= BATCH_CHAIN) return;        /* they have their own places */
    rx_batch_place (*const groups)[2] = rx_alloc(x, (ngroups + (size_t)1) * sizeof *groups);
    for (uint32_t g = 1; g < ngroups; g++) for (uint32_t e = 0; e < 2; e++) groups[g][e] = t.at[g][e] == NOWHERE ? (rx_batch_place){FROM_NOWHERE, 0} : place[t.at[g][e]];
    q->groups = (const rx_batch_place (*)[2])groups;
}

/* ---- searching ------------------------------------------------------------------------------ */

/* Which bytes are part of members that are not ASCII; lead: where those can begin. *over: the same for the next block. */
static ALWAYS uint64_t each_char(const uint8_t *restrict hay, size_t at, size_t end, uint64_t lead, uint64_t *restrict over, const rx_batch *restrict q, uint8_t kind)
{
    uint64_t m = *over;
    uint32_t near = 0;                          /* the range the last one was found in, as text tends to stay in one script */
    *over = 0;
    for (; lead; lead &= lead - 1) {
        const uint32_t i = (uint32_t)__builtin_ctzll(lead);
        uint32_t cp;
        const size_t n = rx_utf8_decode(hay + at + i, end - at - i, &cp);
        if (!n) continue;
        bool in = true;
        if (kind == HIGH_WORD) in = rx_uni_is_word(cp);
        if (kind == HIGH_RANGES && !(q->ranges[near].lo <= cp && cp <= q->ranges[near].hi)) {
            uint32_t lo = 0, hi = q->nranges;
            while (lo < hi) { const uint32_t mid = (lo + hi) / 2; if (q->ranges[mid].hi < cp) lo = mid + 1; else hi = mid; }
            in = lo < q->nranges && q->ranges[lo].lo <= cp;
            if (in) near = lo;
        }
        const uint64_t bytes = (((uint64_t)1 << n) - 1) & (0 - (uint64_t)in);
        m |= bytes << i;
        if (i + n > 64) *over = bytes >> (64 - i);
    }
    return m;
}
static __attribute__((noinline)) uint64_t high_members(const rx_batch *restrict q, const uint8_t *restrict hay, size_t at, size_t end, uint64_t lead, uint64_t *restrict over)
{
    switch (q->high) {
    case HIGH_CHARS: return each_char(hay, at, end, lead, over, q, HIGH_CHARS);
    case HIGH_WORD:  return each_char(hay, at, end, lead, over, q, HIGH_WORD);
    default:         return each_char(hay, at, end, lead, over, q, HIGH_RANGES);
    }
}
/* Which of the bytes that are not ASCII are not part of a character. One that the last block ended with may turn out to be cut off only now: no
 * match can go on past that. */
static RX_COLD uint64_t invalid(const uint8_t *hay, size_t begin, size_t at, size_t end, uint64_t high, size_t *open)
{
    uint64_t ok = 0;
    uint32_t cp;
    for (size_t k = 1; k <= 3 && at - begin >= k; k++) {
        if (hay[at - k] < 0xC0) continue;
        const size_t n = rx_utf8_decode(hay + at - k, end - at + k, &cp);
        if (n > k) ok = ((uint64_t)1 << (n - k)) - 1;
        if (!n && *open != RX_NONE && *open < at - k) *open = RX_NONE;
        break;
    }
    for (uint64_t todo = high & ~ok; todo; todo &= todo - 1) {
        const uint32_t i = (uint32_t)__builtin_ctzll(todo);
        if (hay[at + i] >= 0xC0) ok |= (((uint64_t)1 << rx_utf8_decode(hay + at + i, end - at - i, &cp)) - 1) << i;
    }
    return high & ~ok;
}

#define BY_MASKS ((size_t)1 << (8 * sizeof(size_t) - 1))    /* in *unsure: go on from there, by masks */
/* After so many blocks without a byte that every match has, looks for just that byte, which is faster. */
enum { IDLE = 8 };                          /* after one block, if the last time that went far */
static size_t next_byte(const uint8_t *hay, size_t at, size_t end, uint8_t b)
{
#if RX_WITH_PREFILTER || RX_WITH_FULL_DFA || RX_WITH_LAZY_DFA
    return rx_find_far(hay, at, end, b);
#else
    for (; at < end; at++) if (hay[at] == b) return at;
    return RX_NONE;
#endif
}

/* From where on a line can match, as there is one of `must` in it; `at` if that is near or not known, RX_NONE: nowhere. *known: where the last one
 * was found, 0 at first; without that a far one would be looked for over and over. Not to be looked into by the compiler: see rx_find_far. */
static RX_NOIPA size_t next_line_with(const rx_batch_lines *restrict p, const uint8_t *restrict hay, size_t at, size_t end, size_t *restrict known)
{
#if RX_WITH_PREFILTER || RX_WITH_FULL_DFA || RX_WITH_LAZY_DFA
    static const uint8_t line[3] = {'\n', '\n', '\n'};
    const size_t since = at - (p->mode == LINES_END && at);         /* what is before a line end at `at` counts */
    if (!*known || *known < since) *known = p->musts == 1 ? rx_find_far(hay, since, end, p->must[0]) : rx_find_bytes(hay, since, end, p->must);
    const size_t to = *known;
    if (to == RX_NONE) return to;
    if (p->mode == LINES_END) return to < at ? at : to;
    if (p->over || to - at < 256) return at;
    const size_t from = rx_rfind_bytes(hay, at, to, line);
    return from != RX_NONE ? from + 1 : at && hay[at - 1] == '\n' ? at : to;     /* to: it is all one line, which began before */
#else
    (void)p; (void)hay; (void)end; (void)known;
    return at;
#endif
}
/* Whether the second byte that a match needs is far from `at`. */
uint32_t rx_far_off = 4096;
static __attribute__((noinline)) bool far_off(const rx_batch_chain *restrict c, const uint8_t *restrict hay, size_t at, size_t end)
{
    return c->other != 0xFF && end - at > rx_far_off && next_byte(hay, at, at + rx_far_off, c->other) == RX_NONE;
}

/* Writes down where the bits are, as starts or ends of matches. Always eight at once, so that how many there are is mostly not something to guess:
 * what is too much is overwritten by the next. SLACK: the most room this takes, for up to 32. */
enum { SLACK = 40, DENSE = 72, SMALL = 80 };       /* DENSE: up to 64 */
static ALWAYS size_t put(rx_match *restrict m, uint64_t bits, size_t at, bool ends)
{
    const size_t n = (size_t)__builtin_popcountll(bits);
    size_t j = 0;
    do {
        for (const size_t z = j + 8; j < z; j++) {
            const size_t i = at + (size_t)__builtin_ctzll(bits | (uint64_t)1 << 63);       /* not of 0 */
            if (ends) { m[j].end = i; m[j].pattern = 0; } else m[j].start = i;
            bits &= bits - 1;
        }
    } while (j < n);
    return n;
}

/* How many characters there are in valid UTF-8: the bytes that are not 80..BF. */
static inline size_t count_chars(const uint8_t *hay, size_t at, size_t end, size_t stop)
{
    size_t n = 0;
    for (; at < end && stop - at >= 16; at += 16) {
        const uint32_t firsts = V16_FIRSTS(V16_LOAD(hay + at));
        n += (size_t)__builtin_popcount(end - at < 16 ? firsts & ((1u << (end - at)) - 1) : firsts);
    }
    for (; at < end; at++) n += (hay[at] & 0xC0) != 0x80;
    return n;
}

/* Whether \b of that kind holds at i. */
static ALWAYS bool edge(uint8_t kind, const uint8_t *restrict hay, size_t len, size_t i)
{
    bool a = false, b = false;
    if (i) { const uint8_t y = hay[i - 1]; a = y < 0x80 ? ascii_word(y) : kind == 2 && (rx_look_before(hay, i) & CTX_WORD_U); }
    if (i < len) { const uint8_t y = hay[i]; b = y < 0x80 ? ascii_word(y) : kind == 2 && (rx_look_after(hay, len, i) & CTX_WORD_U); }
    return a != b;
}
/* Where the character begins that ends at i, if i is within a word; else i. */
static size_t back_in_word(uint8_t kind, const uint8_t *hay, size_t len, size_t begin, size_t i)
{
    if (i <= begin || i >= len || edge(kind, hay, len, i)) return i;
    if (hay[i - 1] < 0x80) return ascii_word(hay[i - 1]) ? i - 1 : i;
    size_t s = i - 1;
    uint32_t cp;
    while (s > begin && i - s < 4 && (hay[s] & 0xC0) == 0x80) s--;
    return kind == 2 && rx_utf8_decode(hay + s, i - s, &cp) == i - s && (rx_look_before(hay, i) & CTX_WORD_U) ? s : i;
}
/* begin: where the match does, and where the step after the first; the match can turn out to begin later (`starts`). */
static __attribute__((noinline)) bool edges(const rx_batch *restrict q, const uint8_t *restrict hay, size_t len, size_t *restrict begin, size_t to)
{
    if (q->starts == 2) { while (begin[0] < begin[1] && (hay[begin[0]] >= 0x80 || !set_has(q->start, hay[begin[0]]))) begin[0]++; return begin[0] < begin[1]; }
    const size_t from = begin[0];
    return (!q->starts || (hay[from] < 0x80 && set_has(q->start, hay[from]))) && (!q->before || edge(q->before, hay, len, from)) && (!q->after || edge(q->after, hay, len, to));
}
/* Leaves the matches that are bounded as they should be, and not too long. */
static __attribute__((noinline)) size_t bounded(const rx_batch *restrict q, const uint8_t *restrict hay, size_t len, size_t stop, rx_match *restrict m, size_t k)
{
    size_t n = 0;
    const bool wide = q->high != HIGH_NONE && q->high != HIGH_BYTES;
    const uint8_t before = q->before, after = q->after;
    const size_t most = q->whole ? q->whole : SIZE_MAX;
    for (size_t i = 0; i < k; i++) {
        const rx_match x = m[i];
        bool ok = x.end - x.start <= most || (wide && x.end - x.start <= 4 * most && count_chars(hay, x.start, x.end, stop) <= most);
        if (q->skip && x.start && RX_UNLIKELY(hay[x.start - 1] >= 0x80)) ok = ok && edge(q->skip, hay, len, x.start);      /* what is not UTF-8 may hide a word before it */
        if (before) ok = ok && edge(before, hay, len, x.start);
        if (after) ok = ok && edge(after, hay, len, x.end);
        m[n] = x;
        n += ok;
    }
    return n;
}
static ALWAYS bool bounds(const rx_batch_words *restrict p, const uint8_t *restrict hay, size_t from, size_t to, size_t len)
{
    if (p->before && from) {
        const uint8_t b = hay[from - 1];
        if (b < 0x80 ? ascii_word(b) : p->before == 2 && (rx_look_before(hay, from) & CTX_WORD_U)) return false;
    }
    if (p->after && to < len) {
        const uint8_t b = hay[to];
        if (b < 0x80 ? ascii_word(b) : p->after == 2 && (rx_look_after(hay, len, to) & CTX_WORD_U)) return false;
    }
    return true;
}
/* How long a character of a run is that is not ASCII; 0: it is not part of it. */
static __attribute__((noinline)) size_t high_member(uint8_t high, const rx_range *restrict ranges, uint32_t nranges, const uint8_t *restrict hay, size_t at, size_t end)
{
    uint32_t cp;
    const size_t n = rx_utf8_decode(hay + at, end - at, &cp);
    if (!n || high == HIGH_CHARS) return n;
    if (high == HIGH_WORD) return rx_uni_is_word(cp) ? n : 0;
    uint32_t lo = 0, hi = nranges;
    while (lo < hi) { const uint32_t mid = (lo + hi) / 2; if (ranges[mid].hi < cp) lo = mid + 1; else hi = mid; }
    return lo < nranges && ranges[lo].lo <= cp ? n : 0;
}
/* \s*[^;]+ where the first run v goes from `from` to `to`, and there is none of the second there: where the second begins if it gets the last character
 * that it can have, or RX_NONE. */
static __attribute__((noinline)) size_t give_back(const rx_batch_step *restrict v, const uint8_t *restrict hay, size_t from, size_t to, size_t end)
{
    const rx_batch_step *const b = v + 1;
    if (to < end && (hay[to] < 0x80 ? set_has(b->set, hay[to]) : b->high && (b->high == HIGH_BYTES || high_member(b->high, b->ranges, b->nranges, hay, to, end)))) return to;
    size_t least = from;
    for (uint32_t i = 0; i < v->min; i++) { least++; while (v->high != HIGH_BYTES && least < to && (hay[least] & 0xC0) == 0x80) least++; }
    while (to > least) {
        to--;
        while (v->high != HIGH_BYTES && to > least && (hay[to] & 0xC0) == 0x80) to--;
        if (hay[to] < 0x80 ? set_has(b->set, hay[to]) : b->high && (b->high == HIGH_BYTES || high_member(b->high, b->ranges, b->nranges, hay, to, end))) return to;
    }
    return RX_NONE;
}
/* Where word w of p ends if it is at `at` with one of the letters that (?i) adds, or RX_NONE. */
static RX_COLD size_t odd_word(const rx_batch_words *restrict p, uint32_t w, const uint8_t *restrict hay, size_t at, size_t end)
{
    for (uint32_t i = 0; i < p->len[w]; i++) {
        const uint8_t b = p->v[w].text[i], low = p->v[w].low[i];
        if (at < end && (hay[at] | low) == b) { at++; continue; }
        if (low && b == 's' && end - at >= 2 && hay[at] == 0xC5 && hay[at + 1] == 0xBF) { at += 2; continue; }
        if (low && b == 'k' && end - at >= 3 && hay[at] == 0xE2 && hay[at + 1] == 0x84 && hay[at + 2] == 0xAA) { at += 3; continue; }
        return RX_NONE;
    }
    return at;
}
/* BATCH_CHAIN: the last run of each step. What begins within it ends there too. failed: and what comes after it was no match. */
typedef struct { size_t from[BATCH_STEPS], to[BATCH_STEPS]; bool failed[BATCH_STEPS]; size_t lost_from[BATCH_STEPS], lost_to[BATCH_STEPS]; } chain_runs;
/* BATCH_LINES: how much text after a line start is looked at, and how much of that can be for nothing. */
uint32_t rx_long_line = 1 << 16;
/* After how many blocks without a line to try, or attempts that fail, it looks for a byte that every match has. */
uint32_t rx_lines_idle = 8;
/* The groups of a match from s to z, from where the steps of p begin. */
static ALWAYS void part_groups(const rx_batch_parts *restrict p, size_t have, const size_t *restrict begin, size_t s, size_t z, rx_span *restrict g, size_t n)
{
    if (n) g[0] = (rx_span){s, z};
    for (size_t i = 1; i < n; i++) {
        const bool is = i < have && p->at[i][0] != NOWHERE && begin[p->at[i][0]] != RX_NONE;
        g[i] = is ? (rx_span){begin[p->at[i][0]], begin[p->at[i][1]]} : (rx_span){RX_NONE, RX_NONE};
    }
}
static bool one_word(const rx_batch_words *restrict p, uint32_t w, const uint8_t *restrict text)
{
    for (uint32_t i = 0; i < p->len[w]; i++) if ((text[i] | p->v[w].low[i]) != p->v[w].text[i]) return false;
    return true;
}
/* How far a run of what is from s to e goes: no more than max characters; RX_NONE: fewer than min. */
static ALWAYS size_t limited(const rx_batch_step *restrict v, const uint8_t *restrict hay, size_t s, size_t e)
{
    if (v->high <= HIGH_BYTES || (v->min <= 1 && !v->max)) return e - s < v->min ? RX_NONE : v->max && e - s > v->max ? s + v->max : e;
    const uint32_t most = v->max ? v->max : v->min;
    uint32_t n = 0;
    for (; s < e && n < most; n++) { const uint8_t b = hay[s]; s += b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4; }
    return n < v->min ? RX_NONE : v->max ? s : e;
}
static ALWAYS bool is_word(const rx_batch_words *restrict p, uint32_t w, const uint8_t *restrict text)
{
#define PART(i) (V16_BITS(V16_EQ(V16_AND(V16_OR(V16_LOAD(text + (i)), V16_LOAD(p->v[w].low + (i))), V16_LOAD(p->v[w].mask + (i))), V16_LOAD(p->v[w].text + (i)))) == 0xFFFF)
    return PART(0) && (p->len[w] <= 16 || PART(16));
#undef PART
}

#define NAME(x)     x##_16
#define W           16
#define V           rx_v16
#define LOAD(p)     V16_LOAD(p)
#define STORE(p, x) V16_STORE(p, x)
#define SET1(b)     V16_SET1(b)
#define EQ(a, b)    V16_EQ(a, b)
#define OR(a, b)    V16_OR(a, b)
#define AND(a, b)   V16_AND(a, b)
#define XOR(a, b)   V16_XOR(a, b)
#define SUBS(a, b)  V16_SUBS(a, b)
#define BITS(x)     V16_BITS(x)
#define HALVES(p)   LOAD(p)
#define SHUFFLE(t, i) V16_SHUFFLE(t, i)
#define HIGH(x)     V16_HIGH(x)
#define BEFORE(prev, x, k) V16_BEFORE(prev, x, k)
#include "batch_simd.h"

#if RX_WITH_AVX2
RX_AVX2_BEGIN
#define NAME(x)     x##_32
#define W           32
#define V           __m256i
#define LOAD(p)     _mm256_loadu_si256((const __m256i *)(const void *)(p))
#define STORE(p, x) _mm256_storeu_si256((__m256i *)(void *)(p), (x))
#define SET1(b)     _mm256_set1_epi8((char)(b))
#define EQ(a, b)    _mm256_cmpeq_epi8((a), (b))
#define OR(a, b)    _mm256_or_si256((a), (b))
#define AND(a, b)   _mm256_and_si256((a), (b))
#define XOR(a, b)   _mm256_xor_si256((a), (b))
#define SUBS(a, b)  _mm256_subs_epu8((a), (b))
#define BITS(x)     (uint32_t)_mm256_movemask_epi8(x)
#define HALVES(p)   _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)(p)))
#define SHUFFLE(t, i) _mm256_shuffle_epi8((t), (i))
#define HIGH(x)     _mm256_srli_epi16((x), 4)
#define BEFORE(prev, x, k) _mm256_alignr_epi8((x), _mm256_permute2x128_si256((prev), (x), 0x21), 16 - (k))
#include "batch_simd.h"
RX_AVX2_END
#endif

/* From runs with enough bytes to matches with the right number of characters. in: k runs; out: may be the same if there is no maximum. */
static size_t by_length(const rx_batch *restrict q, const uint8_t *restrict hay, size_t stop, const rx_match *in, size_t k, rx_match *out, size_t cap, bool wider)
{
    size_t n = 0;
    for (size_t i = 0; i < k && n < cap; i++) {
        const size_t end = in[i].end;
        if (!q->max) {
            const size_t from = in[i].start + (q->kind == BATCH_WORD);
            out[n] = in[i];
            n += end - from >= 4 * (size_t)q->min || count_chars(hay, from, end, stop) >= q->min;
            continue;
        }
        if (end - in[i].start <= q->max) {      /* so there are not too many characters either */
            out[n] = in[i];
            n += !wider || count_chars(hay, in[i].start, end, stop) >= q->min;
            continue;
        }
        for (size_t at = in[i].start; at < end && n < cap;) {   /* a long run is several matches */
            size_t to = at, have = 0;
            if (!wider) { have = end - at < q->max ? end - at : q->max; to = at + have; }
            else for (; to < end && (have < q->max || (hay[to] & 0xC0) == 0x80); to++) have += (hay[to] & 0xC0) != 0x80;
            if (have < q->min) break;
            out[n++] = (rx_match){at, to, 0};
            at = to;
        }
    }
    return n;
}

static __attribute__((noinline)) size_t parts_search(const rx_batch *q, const rx_input *in, rx_match *m, size_t cap, rx_span *groups, size_t n)
{
#if RX_WITH_AVX2
    if (rx_avx2()) return parts_32(q, in->hay, in->start, in->end, m, cap, groups, n);
#endif
    return parts_16(q, in->hay, in->start, in->end, m, cap, groups, n);
}
static __attribute__((noinline)) size_t lines_search(const rx_batch *q, const rx_input *in, rx_match *m, size_t cap, rx_span *groups, size_t n, size_t *unsure)
{
#if RX_WITH_AVX2
    if (rx_avx2()) return lines_32(q, in->hay, in->start, in->end, in->len, m, cap, groups, n, unsure);
#endif
    return lines_16(q, in->hay, in->start, in->end, in->len, m, cap, groups, n, unsure);
}
static size_t masked(const rx_batch *q, const rx_input *in, size_t at, rx_match *m, size_t k, size_t cap, rx_span *groups, size_t n, size_t *unsure)
{
#if RX_WITH_AVX2
    if (rx_avx2()) return masked_32(q, in->hay, at, in->end, in->len, m, k, cap, unsure, groups, n);
#endif
    return masked_16(q, in->hay, at, in->end, in->len, m, k, cap, unsure, groups, n);
}
static size_t by_words(const rx_batch *q, const rx_input *in, rx_match *m, size_t cap, rx_span *groups, size_t n, size_t *unsure)
{
#if RX_WITH_AVX2
    if (rx_avx2()) return q->chain->gaps ? gapped_32(q, in->hay, in->start, in->end, in->len, m, cap, groups, n, unsure) : chains_32(q, in->hay, in->start, in->end, in->len, m, cap, groups, n, unsure);
#endif
    if (q->chain->gaps) return gapped_16(q, in->hay, in->start, in->end, in->len, m, cap, groups, n, unsure);
    return chains_16(q, in->hay, in->start, in->end, in->len, m, cap, groups, n, unsure);
}
static __attribute__((noinline)) size_t chain_search(const rx_batch *q, const rx_input *in, rx_match *m, size_t cap, rx_span *groups, size_t n, size_t *unsure, uint8_t *masks)
{
    size_t k = 0, at = in->start;
    *unsure = RX_NONE;
    for (rx_input part = *in;;) {
        if (!*masks) {
            k += by_words(q, &part, m + k, cap - k, groups ? groups + k * n : NULL, n, unsure);
            if (*unsure == RX_NONE || !(*unsure & BY_MASKS)) return k;
            at = *unsure & ~BY_MASKS;
            *unsure = RX_NONE;
            *masks = 1;
        }
        k = masked(q, in, at, m, k, cap, groups, n, unsure);
        if (*unsure == RX_NONE || !(*unsure & BY_MASKS)) return k;
        part.start = *unsure & ~BY_MASKS;       /* and back, as there is little here */
        *unsure = RX_NONE;
        *masks = 0;
    }
}
size_t rx_batch_search(const rx_batch *q, const rx_input *in, rx_match *m, size_t cap, rx_span *groups, size_t n, size_t *unsure, uint8_t *masks)
{
    rx_input later;
    if (q->skip && in->start && in->start < in->end && in->start < in->len && !edge(q->skip, in->hay, in->len, in->start)) {      /* within a word: what is left of it is none */
        later = *in;
        while (later.start < in->end && !edge(q->skip, in->hay, in->len, later.start)) { later.start++; while (later.start < in->end && (in->hay[later.start] & 0xC0) == 0x80) later.start++; }
        in = &later;
    }
    if (q->tail && in->end < in->len && in->end > in->start) {
        size_t to = in->end;
        uint32_t cp;
        for (size_t k = 1; k < 4 && (in->hay[in->end] & 0xC0) == 0x80 && in->end - in->start >= k; k++) if (in->hay[in->end - k] >= 0xC0) {      /* the end is within a character */
            if (rx_utf8_decode(in->hay + in->end - k, in->len - in->end + k, &cp) > k) to = in->end - k;
            break;
        }
        for (size_t was = RX_NONE; to != was;) { was = to; to = back_in_word(q->tail, in->hay, in->len, in->start, was); }
        if (to != in->end) {
            if (in != &later) later = *in;
            later.end = to;
            in = &later;
        }
    }
    *unsure = RX_NONE;
    if (q->kind == BATCH_PARTS) return parts_search(q, in, m, cap, groups, n);
    if (q->kind == BATCH_LINES) return lines_search(q, in, m, cap, groups, n, unsure);
    if (q->kind == BATCH_CHAIN) return chain_search(q, in, m, cap, groups, n, unsure, masks);
    enum { MIDS = 256, RAW = 128 };
    size_t mids[MIDS], k = 0;
    rx_match few[SMALL + DENSE], raw[RAW + SLACK];
    const bool pair = q->kind == BATCH_PAIR || q->kind == BATCH_PHRASE, small = cap < SMALL;
    if (pair && groups && cap > MIDS) cap = MIDS;
    rx_match *const to = q->max ? raw : small ? few : m;
    const size_t room = q->max ? RAW + SLACK : small ? SMALL + DENSE : cap, want = q->max && cap > RAW ? RAW : cap;
    size_t *const mid = pair && groups ? mids : NULL;
    *unsure = RX_NONE;
    for (size_t at = in->start; !k;) {
        bool wider = false;
#if RX_WITH_AVX2
        k = rx_avx2() ? batch_32(q, in->hay, at, in->end, in->len, to, room, want, mid, unsure, &wider) : batch_16(q, in->hay, at, in->end, in->len, to, room, want, mid, unsure, &wider);
#else
        k = batch_16(q, in->hay, at, in->end, in->len, to, room, want, mid, unsure, &wider);
#endif
        if (!k) return 0;
        at = to[k - 1].end;
        wider = wider && q->high != HIGH_BYTES;     /* there every byte counts */
        if ((q->before || q->after || q->whole || q->skip == 2) && (q->kind == BATCH_RUN || q->kind == BATCH_WORD)) k = bounded(q, in->hay, in->len, in->end, to, k);
        if (q->max || wider) k = by_length(q, in->hay, in->end, to, k, q->max ? m : to, q->max ? cap : k, wider);     /* may leave none */
    }
    if (k > cap) k = cap;                       /* it stops after a block, not a match */
    if (small && !q->max) memcpy(m, few, k * sizeof *m);
    if (!groups) return k;
    for (size_t i = 0; i < k; i++) {
        const size_t from[] = {[FROM_START] = m[i].start, [FROM_END] = m[i].end, [FROM_MID] = mid ? mid[i] : 0};
        rx_span *const g = groups + i * n;
        if (n) g[0] = (rx_span){m[i].start, m[i].end};
        for (size_t j = 1; j < n; j++) {
            if (j >= q->ngroups || q->groups[j][0].from == FROM_NOWHERE) { g[j] = (rx_span){RX_NONE, RX_NONE}; continue; }
            const rx_batch_place a = q->groups[j][0], b = q->groups[j][1];
            g[j] = (rx_span){from[a.from] + (size_t)a.off, from[b.from] + (size_t)b.off};
        }
    }
    return k;
}
#endif
