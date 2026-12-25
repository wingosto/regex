/* rx_automata: the machinery by itself. The counterpart of upstream's regex-automata crate.
 *
 * rx_nfa      a compiled program; everything else is made from one
 * rx_table    a DFA worked out in full, dense or sparse, which can be saved and loaded
 * rx_hybrid   a DFA worked out while searching
 * rx_vm       the engines that report capture groups
 *
 * rx.h chooses between these by itself. Use this header to build DFAs ahead of time, to feed text in
 * piece by piece, or to see overlapping matches. rx_nfa and rx_table are immutable and may be shared
 * between threads; rx_hybrid and rx_vm belong to one thread, and must not outlive their rx_nfa. */
#ifndef RX_AUTOMATA_H
#define RX_AUTOMATA_H

#include "rx.h"
#include "rx_syntax.h"

/* What a search says. */
enum {
    RX_NOMATCH = 0,
    RX_MATCH = 1,
    RX_GAVE_UP = -1,            /* met a quit byte, cache kept filling, or text too long for the engine */
    RX_UNSUPPORTED = -2         /* not built for this kind of search */
};

/* After RX_GAVE_UP, at (or start and end) is where, and pattern is why: */
enum {
    RX_WHY_QUIT     = 0x100,    /* a quit byte, which is in the low 8 bits */
    RX_WHY_CACHE    = 0x200,    /* a lazy DFA that kept clearing its cache */
    RX_WHY_TOO_LONG = 0x300     /* for the backtracker */
};

/* ---- NFA ------------------------------------------------------------------------------------ */

typedef struct rx_nfa rx_nfa;

/* reverse: matches backwards, to find where a match starts once its end is known. */
rx_status rx_nfa_new(const rx_str *patterns, size_t n, const rx_options *opt, bool reverse, rx_nfa **out, rx_error *err);
rx_status rx_nfa_from_hir(const rx_hir *const *hirs, size_t n, const rx_options *opt, bool reverse, rx_nfa **out, rx_error *err);
void rx_nfa_free(rx_nfa *nfa);

typedef enum { RX_N_RANGE, RX_N_SPARSE, RX_N_LOOK, RX_N_BIN, RX_N_UNION, RX_N_CAP, RX_N_MATCH, RX_N_FAIL } rx_nkind;
typedef struct { uint32_t next; uint8_t lo, hi; } rx_trans;
typedef struct {
    rx_nkind kind;
    uint8_t  lo, hi;            /* RANGE */
    rx_look  look;              /* LOOK */
    uint32_t next;              /* RANGE LOOK CAP; BIN: the preferred one */
    uint32_t arg;               /* BIN: the other one. CAP: slot. MATCH: pattern */
    const rx_trans *trans;      /* SPARSE: n of them, sorted */
    const uint32_t *alts;       /* UNION: n of them, best first */
    uint32_t n;
} rx_nfa_state;

size_t rx_nfa_state_count(const rx_nfa *nfa);
rx_nfa_state rx_nfa_state_at(const rx_nfa *nfa, uint32_t id);       /* id must be below the count */
uint32_t rx_nfa_start(const rx_nfa *nfa, bool anchored);
uint32_t rx_nfa_pattern_start(const rx_nfa *nfa, uint32_t pattern);
size_t rx_nfa_pattern_count(const rx_nfa *nfa);
size_t rx_nfa_group_count(const rx_nfa *nfa, uint32_t pattern);     /* counts group 0 */
uint32_t rx_nfa_looks(const rx_nfa *nfa);                           /* bits, 1 << rx_look */
const uint8_t *rx_nfa_classes(const rx_nfa *nfa, size_t *n);        /* 256 entries: byte -> class */
size_t rx_class_members(const uint8_t classes[256], size_t cls, uint8_t members[256]);  /* how many; any will do for all */
uint32_t rx_nfa_next(const rx_nfa *nfa, uint32_t id, uint8_t byte);     /* from RANGE and SPARSE; RX_INF: nowhere */
rx_str rx_nfa_group_name(const rx_nfa *nfa, uint32_t pattern, size_t group);        /* as for rx_regex */
size_t rx_nfa_group_index(const rx_nfa *nfa, uint32_t pattern, const char *name, size_t len);
size_t rx_nfa_slot(const rx_nfa *nfa, uint32_t pattern, size_t group);  /* of its start; its end is next. RX_NONE: no such group */

typedef struct {
    size_t   states, patterns, classes;
    size_t   slots;             /* two per pattern, for its group 0, then two for each other group */
    uint32_t looks;             /* anywhere */
    uint32_t looks_prefix_any;  /* that some match can begin with */
    bool     has_captures, has_empty, utf8, reverse;
    bool     always_anchored;   /* can only match at the start of the text */
    uint8_t  line_terminator;
    size_t   memory;
} rx_nfa_info;
rx_nfa_info rx_nfa_describe(const rx_nfa *nfa);

/* Building an NFA by hand. Every call adds a state and returns its id. RX_INF stands for a target that is
 * not known yet; fill it in with rx_builder_patch, or it leads nowhere. Matches and captures belong to
 * the pattern last started. After an error every call returns RX_INF, so checking at the end is enough:
 * rx_builder_build returns it. */
typedef struct rx_builder rx_builder;
typedef struct {
    bool    utf8;               /* empty matches must not split a codepoint; for the rest, that is up to you */
    bool    reverse;            /* it matches backwards. Assertions stay as they are for the text read forwards */
    bool    no_classes;
    bool    has_line_terminator;
    uint8_t line_terminator;
    size_t  size_limit;         /* 0: none */
} rx_builder_options;
rx_builder *rx_builder_new(const rx_builder_options *opt);      /* NULL: out of memory */
void rx_builder_free(rx_builder *b);
void rx_builder_clear(rx_builder *b);                           /* start over, with the same options */
size_t rx_builder_memory(const rx_builder *b);                  /* what counts towards size_limit */
uint32_t rx_builder_start_pattern(rx_builder *b);               /* returns its number, from 0 */
void rx_builder_finish_pattern(rx_builder *b, uint32_t start);
uint32_t rx_builder_empty(rx_builder *b, uint32_t next);
uint32_t rx_builder_union(rx_builder *b, const uint32_t *alts, size_t n);           /* best first */
uint32_t rx_builder_union_reverse(rx_builder *b, const uint32_t *alts, size_t n);   /* best last */
uint32_t rx_builder_range(rx_builder *b, uint8_t lo, uint8_t hi, uint32_t next);
uint32_t rx_builder_sparse(rx_builder *b, const rx_trans *trans, size_t n);         /* sorted, without overlap */
uint32_t rx_builder_look(rx_builder *b, rx_look look, uint32_t next);
/* The start or end of a group. Group 0 is the match, and must be there if any is. name: NULL for none. */
uint32_t rx_builder_capture(rx_builder *b, uint32_t group, bool end, const char *name, uint32_t next);
uint32_t rx_builder_match(rx_builder *b);
uint32_t rx_builder_fail(rx_builder *b);
/* Sets where a state leads; for a union, adds an alternative. Not for sparse ones. */
void rx_builder_patch(rx_builder *b, uint32_t from, uint32_t to);
/* unanchored: usually a loop over any byte that prefers to go on to `anchored`; the same state if there
 * should be no unanchored searches. The builder can be used further. RX_E_BAD_NFA: misused. */
rx_status rx_builder_build(const rx_builder *b, uint32_t anchored, uint32_t unanchored, rx_nfa **out);

/* ---- compiled DFAs -------------------------------------------------------------------------- */

typedef struct rx_table rx_table;

enum {
    RX_T_ALL         = 1u << 0, /* report every match, not just up to the leftmost-first one */
    RX_T_MINIMIZE    = 1u << 1, /* as few states as possible; slow for large DFAs */
    RX_T_UNANCHORED  = 1u << 2, /* build only for unanchored searches */
    RX_T_ANCHORED    = 1u << 3, /* build only for anchored searches; neither: for both */
    RX_T_PER_PATTERN = 1u << 4, /* also for rx_input.only_pattern */
    RX_T_WORD_ASCII  = 1u << 5, /* accept a Unicode \b, and give up on meeting a non-ASCII byte */
    RX_T_START       = 1u << 6, /* rx_table_is_start works; implied by a prefilter */
    RX_T_NO_ACCEL    = 1u << 7  /* no skipping ahead in states that few bytes lead out of */
};

typedef struct {
    uint32_t flags;
    size_t   size_limit;        /* 0: 32 MiB, of memory while building */
    size_t   table_limit;       /* 0: none; bytes of the result */
    const bool *quit;           /* NULL, or 256 entries: bytes that make a search give up */
    const rx_prefilter *prefilter;  /* NULL, or runs wherever a search is in its start state */
} rx_table_options;

#if RX_WITH_FULL_DFA
/* RX_E_TOO_BIG, RX_E_DFA_WORD (a Unicode \b without RX_T_WORD_ASCII) or RX_E_NOMEM on failure. */
rx_status rx_table_new(const rx_nfa *nfa, const rx_table_options *opt, rx_table **out);
/* The two tables rx_table_find needs, straight from patterns. */
rx_status rx_table_pair(const rx_str *patterns, size_t n, const rx_options *opt, const rx_table_options *topt,
                        rx_table **fwd, rx_table **rev, rx_error *err);
/* The same DFA in less memory, but slower. */
rx_status rx_table_to_sparse(const rx_table *t, rx_table **out);
/* One that always matches the empty string, or never anything. */
rx_status rx_table_trivial(bool always, rx_table **out);
void rx_table_free(rx_table *t);
/* Prefilters are not part of the bytes of a table, so set them again after loading. Without RX_T_START it
 * only runs once, at the start of a search. It must outlive the table. */
void rx_table_set_prefilter(rx_table *t, const rx_prefilter *p);

/* A table is one block of bytes: write it out, and later use it where it lies, which must be aligned
 * to 4 and outlive the table. Loading checks everything, so that no input can cause a search to read
 * out of bounds; what a forged table matches is another matter. The bytes are in this machine's order;
 * rx_table_write converts. */
const void *rx_table_bytes(const rx_table *t, size_t *len);
rx_status rx_table_from_bytes(const void *bytes, size_t len, rx_table **out);       /* RX_E_BAD_TABLE */
/* Takes almost no time, but only for bytes that are known to be good. */
rx_status rx_table_from_bytes_unchecked(const void *bytes, size_t len, rx_table **out);
typedef enum { RX_NATIVE, RX_LITTLE, RX_BIG } rx_endian;
size_t rx_table_write(const rx_table *t, rx_endian order, void *buf, size_t cap);   /* how many bytes; writes if they fit */
#endif

typedef struct {
    size_t   states, patterns, classes, stride;     /* stride: ids of a dense table are multiples of it */
    size_t   special, matching, accelerated;        /* states */
    bool     sparse, reverse, has_empty, utf8_empty;
    bool     always_anchored;   /* can only match at the start of the text, or was built that way */
    bool     start_unanchored, start_anchored, start_per_pattern, start_states;     /* built for; RX_T_START */
    size_t   memory;
} rx_table_info;
/* Zero-initialize it: see rx_table_next_overlap. */
typedef struct { uint8_t phase; uint32_t id; size_t at, pos, i, n; } rx_overlap;

#if RX_WITH_FULL_DFA
rx_table_info rx_table_describe(const rx_table *t);
/* The bytes that lead out of an accelerated state: how many, or 0 if it is not one. */
size_t rx_table_accelerator(const rx_table *t, uint32_t state, uint8_t bytes[3]);

size_t rx_table_state_count(const rx_table *t);
size_t rx_table_pattern_count(const rx_table *t);
bool rx_table_is_sparse(const rx_table *t);

/* Where the match ends; for a table of a reversed NFA, given in->end, where it starts. */
int rx_table_find_end(const rx_table *t, const rx_input *in, rx_half *h);
int rx_table_find_start(const rx_table *rev, const rx_input *in, rx_half *h);
/* Whole matches. rev must be built with RX_T_ALL and, for several patterns, RX_T_PER_PATTERN. */
int rx_table_find(const rx_table *fwd, const rx_table *rev, const rx_input *in, rx_match *m);
int rx_table_next(const rx_table *fwd, const rx_table *rev, rx_iter *it, rx_match *m);

/* Byte by byte. Matches show one byte late: after feeding byte i, rx_table_matches says what ended
 * just before it, and rx_table_eoi what ends with the text. `before` is the byte that precedes the
 * text, -1 if none. */
uint32_t rx_table_start(const rx_table *t, bool anchored, int before);              /* a quit state if not built for it */
/* Whether searches start in the same state whatever comes before; if so, which. */
bool rx_table_start_universal(const rx_table *t, bool anchored, uint32_t *state);
uint32_t rx_table_step(const rx_table *t, uint32_t state, uint8_t byte);
uint32_t rx_table_eoi(const rx_table *t, uint32_t state);
bool rx_table_is_dead(const rx_table *t, uint32_t state);   /* no more matches, whatever follows */
bool rx_table_is_quit(const rx_table *t, uint32_t state);
bool rx_table_is_start(const rx_table *t, uint32_t state);  /* always false without RX_T_START */
bool rx_table_is_special(const rx_table *t, uint32_t state);    /* dead, quit, start, matching or accelerated */
size_t rx_table_matches(const rx_table *t, uint32_t state, const uint32_t **patterns);  /* how many */

/* Every (end, pattern) of every match, in order of end. Zero-initialize the state, then call until it
 * no longer returns RX_MATCH. Needs RX_T_ALL to be of much use. On a reversed table: every start. */
int rx_table_next_overlap(const rx_table *t, const rx_input *in, rx_overlap *o, rx_half *h);
/* Only which patterns match anywhere: matched[i] = 1, and how many in *count. */
int rx_table_which(const rx_table *t, const rx_input *in, uint8_t *matched, size_t *count);
#endif

/* ---- lazy DFAs ------------------------------------------------------------------------------ */

typedef struct rx_hybrid rx_hybrid;
typedef struct {
    bool     all;                           /* as RX_T_ALL */
    size_t   cache;                         /* 0: 2 MiB */
    uint32_t min_clears;                    /* 0: 3. After this many clears... */
    uint32_t min_bytes_per_state;           /* 0: 10. ...give up if progress is slower than this */
    const bool *quit;                       /* as in rx_table_options; may be freed afterwards */
    const rx_prefilter *prefilter;
    bool     start_states;                  /* rx_hybrid_is_start works; implied by a prefilter */
    bool     strict;                        /* fail if the cache is below rx_hybrid_min_cache, not enlarge it */
} rx_hybrid_options;

#if RX_WITH_LAZY_DFA
rx_hybrid *rx_hybrid_new(const rx_nfa *nfa, const rx_hybrid_options *opt);      /* NULL: out of memory, or strict */
/* Makes h what rx_hybrid_new would return, using its memory again where that is enough. False where that
 * returns NULL; then h is only good for another rx_hybrid_reuse, or rx_hybrid_free. */
bool rx_hybrid_reuse(rx_hybrid *h, const rx_nfa *nfa, const rx_hybrid_options *opt);
rx_hybrid_options rx_hybrid_get_options(const rx_hybrid *h);    /* with the defaults filled in; its pointers are into h */
size_t rx_hybrid_min_cache(const rx_nfa *nfa);
size_t rx_hybrid_memory(const rx_hybrid *h);
void rx_hybrid_free(rx_hybrid *h);
void rx_hybrid_reset(rx_hybrid *h);
size_t rx_hybrid_clear_count(const rx_hybrid *h);
int rx_hybrid_find_end(rx_hybrid *h, const rx_input *in, rx_half *out);
int rx_hybrid_find_start(rx_hybrid *rev, const rx_input *in, rx_half *out);
int rx_hybrid_find(rx_hybrid *fwd, rx_hybrid *rev, const rx_input *in, rx_match *m);    /* rev: with `all` */
int rx_hybrid_next(rx_hybrid *fwd, rx_hybrid *rev, rx_iter *it, rx_match *m);
int rx_hybrid_next_overlap(rx_hybrid *h, const rx_input *in, rx_overlap *o, rx_half *out);
int rx_hybrid_which(rx_hybrid *h, const rx_input *in, uint8_t *matched, size_t *count);     /* with `all` */
/* As for tables. Every step can invalidate all states but the one it returns. */
uint32_t rx_hybrid_start(rx_hybrid *h, bool anchored, int before);
uint32_t rx_hybrid_step(rx_hybrid *h, uint32_t state, uint8_t byte);
uint32_t rx_hybrid_eoi(rx_hybrid *h, uint32_t state);
/* Whether a search is worth going on with is judged by its progress. These tell of it: call them before
 * the first step, now and then, and after the last. They are not needed for correct results. */
void rx_hybrid_search_start(rx_hybrid *h, size_t at);
void rx_hybrid_search_update(rx_hybrid *h, size_t at);
void rx_hybrid_search_finish(rx_hybrid *h, size_t at);
size_t rx_hybrid_search_len(const rx_hybrid *h);            /* bytes searched since the cache was last cleared */
bool rx_hybrid_is_match(uint32_t state);
bool rx_hybrid_is_start(uint32_t state);                    /* an unanchored one */
bool rx_hybrid_is_dead(uint32_t state);
bool rx_hybrid_is_quit(uint32_t state);
size_t rx_hybrid_matches(const rx_hybrid *h, uint32_t state, const uint32_t **patterns);  /* *patterns: only until the next step or search */
#endif

/* ---- engines with capture groups ------------------------------------------------------------ */

typedef enum {
    RX_VM_PIKE,                 /* always works */
    RX_VM_BACKTRACK,            /* faster; RX_GAVE_UP when text times program is too large. Ignores `earliest` */
    RX_VM_ONEPASS               /* fastest; anchored only, and only for patterns that never leave a choice */
} rx_vm_kind;
typedef struct rx_vm rx_vm;

typedef struct {
    bool   all;                 /* go on to the last match, not the preferred one. Not for RX_VM_BACKTRACK */
    const rx_prefilter *prefilter;      /* not for RX_VM_ONEPASS */
    size_t limit;               /* bytes. ONEPASS: of the DFA, 0: 10 MiB. BACKTRACK: of memory of where it has been, 0: 64 KiB */
} rx_vm_options;

/* RX_E_NOT_ONEPASS if the pattern is not, or has more than 16 groups; RX_E_NOT_BUILT if rx_config.h leaves that
 * engine out. The NFA must not be reversed. */
rx_status rx_vm_new(const rx_nfa *nfa, rx_vm_kind kind, const rx_vm_options *opt, rx_vm **out);
/* Makes vm what rx_vm_new would, using its memory again where that is enough. After an error it is only good
 * for another rx_vm_reuse, or rx_vm_free. */
rx_status rx_vm_reuse(rx_vm *vm, const rx_nfa *nfa, rx_vm_kind kind, const rx_vm_options *opt);
rx_vm_kind rx_vm_get_kind(const rx_vm *vm);
rx_vm_options rx_vm_get_options(const rx_vm *vm);       /* with the defaults filled in; its pointer is into vm */
void rx_vm_free(rx_vm *vm);
/* groups may be NULL; otherwise as in rx_captures. m->start is RX_NONE if the NFA has no captures. */
int rx_vm_search(rx_vm *vm, const rx_input *in, rx_match *m, rx_span *groups, size_t n);
int rx_vm_next(rx_vm *vm, rx_iter *it, rx_match *m, rx_span *groups, size_t n);
/* With RX_VM_PIKE and `all`: which patterns match anywhere. */
int rx_vm_which(rx_vm *vm, const rx_input *in, uint8_t *matched, size_t *count);
size_t rx_vm_memory(const rx_vm *vm);
#if RX_WITH_BACKTRACK
size_t rx_backtrack_limit(const rx_nfa *nfa, size_t len);   /* the limit it takes for texts of this length */
#endif
size_t rx_vm_max_len(const rx_vm *vm);      /* longest text that RX_VM_BACKTRACK takes; else SIZE_MAX */

/* ---- prefilters ----------------------------------------------------------------------------- */

/* Finds the leftmost occurrence of any of a few literals and, of those that match there, the first in the
 * list. What it is made of depends on them: SIMD searches for bytes or a string, Teddy, a set of bytes,
 * or Aho-Corasick. rx_options.prefilter and others take one. */
#if RX_WITH_PREFILTER
rx_prefilter *rx_prefilter_new(const rx_str *literals, size_t n);   /* NULL: none, or an empty one, or out of memory */
/* From the literals that matches of the HIRs start with; NULL also if there are none worth it. all: for
 * searches that report all matches. */
rx_prefilter *rx_prefilter_from_hir(const rx_hir *const *hirs, size_t n, bool all);
void rx_prefilter_free(rx_prefilter *p);
bool rx_prefilter_find(const rx_prefilter *p, const void *hay, size_t start, size_t end, rx_span *where);
bool rx_prefilter_prefix(const rx_prefilter *p, const void *hay, size_t start, size_t end, rx_span *where);   /* only at start */
#endif

typedef struct {
    const char *name;           /* memchr memmem teddy byteset aho-corasick */
    size_t literals, min_len, max_len;
    bool   fast;                /* likely to beat an engine by far */
    size_t memory;
} rx_prefilter_info;
#if RX_WITH_PREFILTER
rx_prefilter_info rx_prefilter_describe(const rx_prefilter *p);
#endif

#endif
