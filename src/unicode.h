/* Unicode data and codepoint classes (sorted, non-overlapping ranges). */
#ifndef RX_UNICODE_H
#define RX_UNICODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rx_syntax.h"

/* unicode_tables.c, generated */
typedef struct { uint32_t off, n; } rx_uni_set;         /* the group is in the high 4 bits of off */
typedef struct { const char *name; uint32_t set; } rx_uni_name;
extern const uint32_t *const rx_uni_groups[];   /* those left out of the build are NULL */
extern const rx_uni_set  rx_uni_sets[];
extern const rx_uni_name rx_uni_binary[], rx_uni_props[], rx_uni_values[];
extern const size_t      rx_uni_nbinary, rx_uni_nprops, rx_uni_nfolds, rx_uni_nperl_word;
extern const uint32_t    rx_uni_value_start[];
extern const rx_range    rx_uni_folds[], rx_uni_perl_word[];
extern const uint32_t    rx_uni_age_first, rx_uni_digit, rx_uni_space, rx_uni_alpha, rx_uni_number, rx_uni_other, rx_uni_separator, rx_uni_extend, rx_uni_ignorable;
#define RX_UNI_NO_TABLE UINT32_MAX      /* in place of a set: a known name for which there is nothing */
enum { RX_UNI_KIND_AGE = 3 };           /* index in gen_unicode.py's `kinds` */

struct rx_ctx;

typedef struct { rx_range *r; size_t n, cap; } rx_class;

void rx_class_push(struct rx_ctx *x, rx_class *c, uint32_t lo, uint32_t hi);
void rx_class_canon(rx_class *c);       /* sort and merge; the operations below need it done */
void rx_class_union(struct rx_ctx *x, rx_class *a, const rx_class *b);
void rx_class_negate(struct rx_ctx *x, rx_class *c, uint32_t max);  /* max: 0x10FFFF or 0xFF */
void rx_class_intersect(struct rx_ctx *x, rx_class *a, const rx_class *b);
void rx_class_difference(struct rx_ctx *x, rx_class *a, const rx_class *b, uint32_t max);
void rx_class_symdiff(struct rx_ctx *x, rx_class *a, const rx_class *b, uint32_t max);
void rx_class_fold(struct rx_ctx *x, rx_class *c, bool unicode);
void rx_class_add_set(struct rx_ctx *x, rx_class *c, uint32_t set);     /* nothing, if it is not there */
bool rx_uni_perl(struct rx_ctx *x, uint32_t letter, rx_class *out);     /* d, s or w. False: not in this build */

/* \p{name} and \p{name=value}. 0: found; 1: no such property; 2: no such value. */
int rx_uni_lookup(struct rx_ctx *x, const char *name, size_t nlen, const char *value, size_t vlen, rx_class *out);

bool rx_uni_has_fold(uint32_t cp);
bool rx_uni_has_set(uint32_t set);
bool rx_uni_in_set(uint32_t set, uint32_t cp);
bool rx_uni_is_word(uint32_t cp);

/* Decodes the codepoint at s, n > 0. Returns its length, or 0 when the bytes are not valid UTF-8. */
static inline size_t rx_utf8_decode(const uint8_t *restrict s, size_t n, uint32_t *restrict cp)
{
    uint32_t b0 = s[0];
    if (b0 < 0x80) { *cp = b0; return 1; }
    if (b0 < 0xC2) return 0;
    if (b0 < 0xE0) {
        if (n < 2 || (s[1] & 0xC0) != 0x80) return 0;
        *cp = (b0 & 0x1F) << 6 | (s[1] & 0x3Fu);
        return 2;
    }
    if (b0 < 0xF0) {
        if (n < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) return 0;
        uint32_t c = (b0 & 0x0F) << 12 | (s[1] & 0x3Fu) << 6 | (s[2] & 0x3Fu);
        if (c < 0x800 || (c >= 0xD800 && c <= 0xDFFF)) return 0;
        *cp = c;
        return 3;
    }
    if (b0 > 0xF4 || n < 4 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) return 0;
    uint32_t c = (b0 & 0x07) << 18 | (s[1] & 0x3Fu) << 12 | (s[2] & 0x3Fu) << 6 | (s[3] & 0x3Fu);
    if (c < 0x10000 || c > 0x10FFFF) return 0;
    *cp = c;
    return 4;
}

static inline size_t rx_utf8_encode(uint32_t cp, uint8_t *out)
{
    if (cp < 0x80) { out[0] = (uint8_t)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (uint8_t)(0xC0 | cp >> 6);
        out[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (uint8_t)(0xE0 | cp >> 12);
        out[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
        out[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (uint8_t)(0xF0 | cp >> 18);
    out[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3F));
    out[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
    out[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

/* The states of the part of \w that is not ASCII, see tools/gen_word.c. */
typedef struct { uint16_t to; uint8_t lo, hi; } rx_word_trans;
extern const rx_word_trans rx_word_fwd[], rx_word_rev[];
extern const uint8_t  rx_word_fwd_count[];
extern const uint16_t rx_word_rev_alts[];
extern const uint8_t  rx_word_page[1024];     /* cp / 64 -> 64 codepoints: */
extern const uint64_t rx_word_bits[];
extern const uint32_t rx_word_nfwd, rx_word_nfwd_trans, rx_word_nrev, rx_word_nrev_alts;

#endif
