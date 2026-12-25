/* Codepoint classes and Unicode property lookup. Compile-time only, except rx_uni_is_word. */
#include "rx_int.h"

void rx_class_push(rx_ctx *x, rx_class *c, uint32_t lo, uint32_t hi)
{
    if (c->n >= c->cap) c->r = rx_grow(x, c->r, c->n, &c->cap, sizeof *c->r);
    c->r[c->n++] = (rx_range){lo, hi};
}

static void sift(rx_range *restrict r, size_t i, size_t n)
{
    rx_range v = r[i];
    for (size_t k; (k = 2 * i + 1) < n; i = k) {
        if (k + 1 < n && r[k + 1].lo > r[k].lo) k++;
        if (r[k].lo <= v.lo) break;
        r[i] = r[k];
    }
    r[i] = v;
}

void rx_class_canon(rx_class *c)
{
    rx_range *r = c->r;
    size_t n = c->n, w = 0;
    bool sorted = true;
    for (size_t i = 1; i < n; i++) sorted &= r[i - 1].lo <= r[i].lo;
    if (!sorted) {                      /* heapsort: no worst case to feed it, no callback */
        for (size_t i = n / 2; i-- > 0;) sift(r, i, n);
        for (size_t i = n; i-- > 1;) {
            rx_range t = r[0]; r[0] = r[i]; r[i] = t;
            sift(r, 0, i);
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (w && r[i].lo <= r[w - 1].hi + 1) {      /* hi <= 0x10FFFF, so + 1 cannot wrap */
            if (r[i].hi > r[w - 1].hi) r[w - 1].hi = r[i].hi;
        } else r[w++] = r[i];
    }
    c->n = w;
}

void rx_class_union(rx_ctx *x, rx_class *a, const rx_class *b)
{
    for (size_t i = 0; i < b->n; i++) rx_class_push(x, a, b->r[i].lo, b->r[i].hi);
    rx_class_canon(a);
}

void rx_class_negate(rx_ctx *x, rx_class *c, uint32_t max)
{
    rx_class out = {0};
    uint32_t next = 0;
    for (size_t i = 0; i <= c->n; i++) {
        uint32_t lo = i < c->n ? c->r[i].lo : max + 1;
        if (lo > next) {
            uint32_t hi = lo - 1;
            /* surrogates are not codepoints a class can hold: cut them out of the complement */
            if (max > 0xFF && next <= 0xDFFF && hi >= 0xD800) {
                if (next < 0xD800) rx_class_push(x, &out, next, 0xD7FF);
                if (hi > 0xDFFF) rx_class_push(x, &out, 0xE000, hi);
            } else rx_class_push(x, &out, next, hi);
        }
        if (i < c->n) next = c->r[i].hi + 1;
    }
    *c = out;
}

void rx_class_intersect(rx_ctx *x, rx_class *a, const rx_class *b)
{
    rx_class out = {0};
    for (size_t i = 0, j = 0; i < a->n && j < b->n;) {
        uint32_t lo = a->r[i].lo > b->r[j].lo ? a->r[i].lo : b->r[j].lo;
        uint32_t hi = a->r[i].hi < b->r[j].hi ? a->r[i].hi : b->r[j].hi;
        if (lo <= hi) rx_class_push(x, &out, lo, hi);
        if (a->r[i].hi < b->r[j].hi) i++; else j++;
    }
    *a = out;
}

static rx_class class_copy(rx_ctx *x, const rx_class *c)
{
    rx_class out = {0};
    for (size_t i = 0; i < c->n; i++) rx_class_push(x, &out, c->r[i].lo, c->r[i].hi);
    return out;
}

void rx_class_difference(rx_ctx *x, rx_class *a, const rx_class *b, uint32_t max)
{
    rx_class nb = class_copy(x, b);
    rx_class_negate(x, &nb, max);
    rx_class_intersect(x, a, &nb);
}

void rx_class_symdiff(rx_ctx *x, rx_class *a, const rx_class *b, uint32_t max)
{
    rx_class both = class_copy(x, a);
    rx_class_intersect(x, &both, b);
    rx_class_union(x, a, b);
    rx_class_difference(x, a, &both, max);
}

/* A set's ranges, packed: see gen_unicode.py. Both NULL if they were left out of the build. */
static const uint32_t *packed(uint32_t set, const uint32_t **end)
{
    const uint32_t *w = rx_uni_groups[rx_uni_sets[set].off >> 28];
    if (w) w += rx_uni_sets[set].off & 0xFFFFFFF;
    *end = w ? w + rx_uni_sets[set].n : NULL;
    return w;
}
bool rx_uni_has_set(uint32_t set) { const uint32_t *end; return packed(set, &end) != NULL; }

/* First entry of the fold table with from >= cp. */
static size_t fold_at(uint32_t cp)
{
    size_t lo = 0, hi = rx_uni_nfolds;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (rx_uni_folds[mid].lo < cp) lo = mid + 1; else hi = mid;
    }
    return lo;
}

bool rx_uni_has_fold(uint32_t cp)
{
    size_t i = fold_at(cp);
    return i < rx_uni_nfolds && rx_uni_folds[i].lo == cp;
}

void rx_class_fold(rx_ctx *x, rx_class *c, bool unicode)
{
    size_t n = c->n;
    if (!RX_WITH_UNICODE_CASE && unicode && n) rx_fail(x, RX_E_CASE_UNAVAILABLE, 0, 0);
    for (size_t i = 0; i < n; i++) {
        rx_range r = c->r[i];
        if (unicode) {
            for (size_t k = fold_at(r.lo); k < rx_uni_nfolds && rx_uni_folds[k].lo <= r.hi; k++)
                rx_class_push(x, c, rx_uni_folds[k].hi, rx_uni_folds[k].hi);
        } else {
            uint32_t lo = r.lo > 'a' ? r.lo : 'a', hi = r.hi < 'z' ? r.hi : 'z';
            if (lo <= hi) rx_class_push(x, c, lo - 32, hi - 32);
            lo = r.lo > 'A' ? r.lo : 'A'; hi = r.hi < 'Z' ? r.hi : 'Z';
            if (lo <= hi) rx_class_push(x, c, lo + 32, hi + 32);
        }
    }
    rx_class_canon(c);
}

void rx_class_add_set(rx_ctx *x, rx_class *c, uint32_t set)
{
    const uint32_t *end, *w = packed(set, &end);
    while (w != end) {
        uint32_t lo = *w >> 11, n = *w & 2047;
        w++;
        rx_class_push(x, c, lo, n ? lo + n - 1 : *w++);
    }
    rx_class_canon(c);
}

bool rx_uni_perl(rx_ctx *x, uint32_t letter, rx_class *out)
{
    if (letter == 'w') {
        for (size_t i = 0; RX_WITH_UNICODE_PERL && i < rx_uni_nperl_word; i++) rx_class_push(x, out, rx_uni_perl_word[i].lo, rx_uni_perl_word[i].hi);
        return RX_WITH_UNICODE_PERL;
    }
    const uint32_t set = letter == 'd' ? rx_uni_digit : rx_uni_space;
    rx_class_add_set(x, out, set);
    return rx_uni_has_set(set);
}

bool rx_uni_in_set(uint32_t set, uint32_t cp)
{
    const uint32_t *end, *w = packed(set, &end);
    while (w != end) {
        uint32_t lo = *w >> 11, n = *w & 2047;
        w++;
        uint32_t hi = n ? lo + n - 1 : *w++;
        if (cp <= hi) return cp >= lo;
    }
    return false;
}

bool rx_uni_is_word(uint32_t cp)
{
#if RX_WITH_UNICODE_PERL && !defined RX_NO_WORD_TABLES
    if (cp < 0x10000) return rx_word_bits[rx_word_page[cp >> 6]] >> (cp & 63) & 1;
#endif
    if (cp < 0x80) return cp == '_' || cp - '0' < 10 || (cp | 32) - 'a' < 26;
    size_t lo = 0, hi = rx_uni_nperl_word;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (rx_uni_perl_word[mid].hi < cp) lo = mid + 1; else hi = mid;
    }
    return lo < rx_uni_nperl_word && rx_uni_perl_word[lo].lo <= cp;
}

/* UAX44-LM3: ignore case, spaces, _ and -, and a leading "is". Non-ASCII is dropped. Names longer
 * than the buffer match nothing, as no table name comes close. */
enum { NAME_MAX = 64 };
static void normalize(const char *restrict s, size_t n, char out[restrict NAME_MAX])
{
    bool is = n >= 2 && (s[0] | 32) == 'i' && (s[1] | 32) == 's';
    size_t w = 0;
    for (size_t i = is ? 2 : 0; i < n; i++) {
        unsigned char b = (unsigned char)s[i];
        if (b == ' ' || b == '_' || b == '-' || b >= 0x80) continue;
        if (w == NAME_MAX - 1) { w = 0; break; }
        out[w++] = (char)(b >= 'A' && b <= 'Z' ? b + 32 : b);
    }
    out[w] = 0;
    if (is && w == 1 && out[0] == 'c') memcpy(out, "isc", 4);   /* ISO_Comment */
}

static const rx_uni_name *lookup(const rx_uni_name *t, size_t n, const char *key)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(t[mid].name, key);
        if (c == 0) return &t[mid];
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

int rx_uni_lookup(rx_ctx *x, const char *name, size_t nlen, const char *value, size_t vlen, rx_class *out)
{
    char key[NAME_MAX];
    normalize(name, nlen, key);
    if (!value) {
        const rx_uni_name *e = lookup(rx_uni_binary, rx_uni_nbinary, key);
        if (!e) return 1;
        if (e->set == RX_UNI_NO_TABLE) return 2;
        if (!rx_uni_has_set(e->set)) return 1;
        rx_class_add_set(x, out, e->set);
        return 0;
    }
    const rx_uni_name *p = lookup(rx_uni_props, rx_uni_nprops, key);
    if (!p) return 1;
    if (p->set == RX_UNI_NO_TABLE) return 2;
    normalize(value, vlen, key);
    uint32_t first = rx_uni_value_start[p->set];
    const rx_uni_name *v = lookup(rx_uni_values + first, rx_uni_value_start[p->set + 1] - first, key);
    if (!v) return 2;
    if (!rx_uni_has_set(v->set)) return 1;
    if (p->set == RX_UNI_KIND_AGE) {    /* cumulative: everything assigned up to that version */
        for (uint32_t s = rx_uni_age_first; s <= v->set; s++) rx_class_add_set(x, out, s);
    } else rx_class_add_set(x, out, v->set);
    return 0;
}
