/* Internal structures: compile context, HIR, NFA, engines. */
#ifndef RX_INT_H
#define RX_INT_H

#include "rx.h"
#include "rx_port.h"
#include "rx_vec.h"
#include "rx_syntax.h"
#include "rx_automata.h"
#include "unicode.h"

_Static_assert(sizeof(size_t) == 8, "rx needs a 64-bit system");

#define RX_LIKELY(x)   __builtin_expect(!!(x), 1)
#define RX_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define RX_COLD        __attribute__((cold, noinline))
#ifdef __clang__
#define RX_NOIPA       __attribute__((noinline))
#else
#define RX_NOIPA       __attribute__((noinline, noipa))
#endif

/* ---- compile context: a bump arena plus an error exit -------------------------------------- */

/* Compilation reports errors with longjmp. It is the cold path, it owns nothing outside the arena,
 * and it keeps the parser readable. No search code uses it. */
typedef struct rx_block { struct rx_block *next; size_t used, cap; } rx_block;
typedef struct rx_ctx {
    rx_jmp    fail;
    rx_error  err;
    rx_block *blocks;
} rx_ctx;

RX_COLD _Noreturn void rx_fail(rx_ctx *x, rx_status code, size_t start, size_t end);
RX_COLD _Noreturn void rx_rethrow(rx_ctx *x);           /* on to the next handler, x->err being set */
void *rx_alloc(rx_ctx *x, size_t n);                    /* 8-aligned, uninitialized; never NULL */
void *rx_grow(rx_ctx *x, void *old, size_t n, size_t *cap, size_t elem);  /* room for n + 1 */
void rx_ctx_free(rx_ctx *x);
size_t rx_blocks_size(const rx_block *b);

/* For what lives on the heap and can be used again: old if it has room for n bytes, else a new block in its
 * place. The contents are lost. NULL: out of memory; old is gone all the same. */
void *rx_fit(void *old, size_t *cap, size_t n);

/* ---- messages ------------------------------------------------------------------------------- */

/* Without RX_WITH_LOGGING the compiler still checks these, but leaves nothing of them. */
void rx_log(rx_log_level level, const char *fmt, ...) RX_COLD RX_PRINTF(2, 3);
#if RX_WITH_LOGGING
extern int rx_log_max;
#define RX_LOG(level, ...) do { if (RX_UNLIKELY(__atomic_load_n(&rx_log_max, __ATOMIC_ACQUIRE) >= (int)(level))) rx_log((level), __VA_ARGS__); } while (0)
#else
#define RX_LOG(level, ...) do { if (0) rx_log((level), __VA_ARGS__); } while (0)
#endif
#define RX_DEBUG(...) RX_LOG(RX_LOG_DEBUG, __VA_ARGS__)
#define RX_TRACE(...) RX_LOG(RX_LOG_TRACE, __VA_ARGS__)

/* ---- HIR ------------------------------------------------------------------------------------ */

#define LOOKS_WORD_U  (0x3Fu << RX_L_WORD_U)
#define LOOKS_WORD    (0xFFFu << RX_L_WORD_A)

/* The constructors in syntax.c; `sub`s are not copied. */
rx_hir *rx_mk(rx_ctx *x, rx_hkind k);
rx_hir *rx_mk_lit(rx_ctx *x, const uint8_t *b, size_t n);
rx_hir *rx_mk_look(rx_ctx *x, rx_look l);
rx_hir *rx_mk_class(rx_ctx *x, const rx_class *c, bool unicode);
rx_hir *rx_mk_rep(rx_ctx *x, rx_hir *sub, uint32_t min, uint32_t max, bool greedy);
rx_hir *rx_mk_cap(rx_ctx *x, rx_hir *sub, uint32_t group, rx_str name);
rx_hir *rx_mk_cat(rx_ctx *x, rx_hir *const *v, size_t n);
rx_hir *rx_mk_alt(rx_ctx *x, rx_hir *const *v, size_t n);

typedef struct { uint32_t group; size_t off, len; } rx_name;    /* off: into the pattern */
typedef struct { rx_hir *hir; rx_name *names; size_t nnames; uint32_t ngroups; } rx_parsed;
typedef struct { rx_ast *root; rx_span *comments; size_t ncomments; } rx_ast_out;

/* With ast, only the grammar is checked, and the HIR is of no use. */
rx_parsed rx_parse(rx_ctx *x, const uint8_t *pat, size_t len, const rx_options *opt, rx_ast_out *ast);

/* What compiling needs to know of the patterns, or HIRs, as a whole. */
typedef struct { rx_name *names; size_t nnames; uint32_t ngroups; char *text; size_t len; const char *name_text; } rx_pattern_info;
rx_str rx_info_name(const rx_pattern_info *p, size_t group);
size_t rx_info_index(const rx_pattern_info *p, const char *name, size_t len);
typedef struct {
    rx_hir **hirs;
    rx_pattern_info *pat;
    uint32_t *slot_base, *ngroups;      /* per pattern: slot of group 1, groups with group 0 */
    size_t   nslots;                    /* 2 per pattern, then the explicit groups */
    uint32_t max_groups;
    bool     has_empty;                 /* can match empty... */
    bool     utf8_empty;                /* ...and must not split a codepoint */
} rx_front;
void rx_frontend(rx_ctx *x, const rx_str *pats, const rx_hir *const *hirs, size_t n, const rx_options *opt, rx_front *f);

/* ---- NFA ------------------------------------------------------------------------------------ */

typedef struct {
    uint8_t  kind, lo, hi, look;
    uint32_t next;              /* RANGE LOOK CAP BIN: target. SPARSE UNION: first entry */
    uint32_t arg;               /* BIN: second target. SPARSE UNION: count. CAP: slot. MATCH: pattern */
} rx_nstate;

/* What the lookaround assertions can see of a neighbouring byte. */
enum { CTX_EDGE = 1, CTX_TERM = 2, CTX_CR = 4, CTX_LF = 8, CTX_WORD = 16, CTX_COUNT = 32 };
/* And what the Unicode word assertions can see of a neighbour that is not ASCII, if it is looked at whole: a word character, or no
 * character at all, as it is cut off or not valid. */
enum { CTX_WORD_U = 32, CTX_BAD = 64, CTX_ALL = 128 };
uint32_t rx_look_before(const uint8_t *hay, size_t at);             /* one of these or 0, for the character that ends at `at`, */
uint32_t rx_look_after(const uint8_t *hay, size_t len, size_t at);  /* or starts there; also right for ASCII. Not for the edges */

static inline uint8_t rx_byte_ctx(uint32_t b, uint8_t term)
{
    bool word = b == '_' || (b >= '0' && b <= '9') || ((b | 32) >= 'a' && (b | 32) <= 'z');
    return (uint8_t)((b == term ? CTX_TERM : 0) | (b == '\r' ? CTX_CR : 0) | (b == '\n' ? CTX_LF : 0) | (word ? CTX_WORD : 0));
}

struct rx_nfa {
    const rx_nstate *st;
    const rx_trans  *trans;
    const uint32_t  *alts;
    uint32_t n, nalts, ncaps;
    uint32_t start, start_unanchored;
    const uint32_t *pat_start;
    uint32_t looks;             /* set of 1 << rx_look */
    uint32_t nclasses;
    uint8_t  ctx_mask;          /* the CTX_ bits some assertion depends on */
    bool     reverse;
    uint8_t  cls[256];          /* byte -> equivalence class */
    uint8_t  rep[256];          /* class -> a member */
    uint8_t  ctx[256];          /* byte -> CTX_ bits */
    uint32_t npat;
    size_t   nslots;
    const uint32_t *slot_base, *ngroups;    /* as in rx_front */
    bool     has_empty, utf8_empty, utf8;
    uint32_t looks_prefix;      /* that some match can begin with */
    const rx_pattern_info *pat; /* for group names; only if it has an owner */
    rx_block *owner;            /* if it was made by rx_nfa_new */
};

typedef struct {
    size_t   size_limit;
    uint8_t  term;
    bool     reverse, utf8, utf8_empty, no_classes, shrink;
    rx_caps  captures;
    size_t   nslots;
    const uint32_t *slot_base, *ngroups;
} rx_nfa_opts;
rx_nfa_opts rx_nfa_options(const rx_options *opt, const rx_front *f, bool reverse);

void rx_nfa_compile(rx_ctx *x, rx_hir *const *hirs, size_t n, const rx_nfa_opts *o, rx_nfa *out);

/* The state a search starts in; only_pattern must be valid. */
static inline uint32_t rx_nfa_start_for(const rx_nfa *nfa, const rx_input *in)
{
    if (!in->anchored) return nfa->start_unanchored;
    return in->only_pattern ? nfa->pat_start[in->only_pattern - 1] : nfa->start;
}

/* Turns slots into groups, as rx_captures reports them. */
void rx_fill_groups(const rx_nfa *nfa, uint32_t pattern, const size_t *slots, rx_span *groups, size_t n);

/* Decides any assertion, whatever the neighbours. */
bool rx_look_at(const rx_nfa *nfa, uint32_t look, const uint8_t *hay, size_t len, size_t at);

/* Whether an assertion holds between two neighbours. Unicode word assertions get the ASCII answer,
 * which is right whenever neither neighbour is a non-ASCII byte. */
static inline bool rx_look_ok(uint32_t look, uint32_t before, uint32_t after)
{
    bool wb = (before & CTX_WORD) != 0, wa = (after & CTX_WORD) != 0;
    switch (look >= RX_L_WORD_U ? look - (RX_L_WORD_U - RX_L_WORD_A) : look) {
    case RX_L_START:      return (before & CTX_EDGE) != 0;
    case RX_L_END:        return (after & CTX_EDGE) != 0;
    case RX_L_START_LF:   return (before & (CTX_EDGE | CTX_TERM)) != 0;
    case RX_L_END_LF:     return (after & (CTX_EDGE | CTX_TERM)) != 0;
    case RX_L_START_CRLF: return (before & (CTX_EDGE | CTX_LF)) || ((before & CTX_CR) && !(after & CTX_LF));
    case RX_L_END_CRLF:   return (after & (CTX_EDGE | CTX_CR)) || ((after & CTX_LF) && !(before & CTX_CR));
    case RX_L_WORD_A:     return wb != wa;
    case RX_L_NWORD_A:    return wb == wa;
    case RX_L_WSTART_A:   return !wb && wa;
    case RX_L_WEND_A:     return wb && !wa;
    case RX_L_WSTART_HALF_A: return !wb;
    default:           return !wa;              /* RX_L_WEND_HALF_A */
    }
}

/* The same for the Unicode word assertions, whatever the neighbours. The negative ones do not hold next to invalid UTF-8, so that
 * \B cannot split a codepoint. */
static inline bool rx_look_uni(uint32_t look, uint32_t before, uint32_t after)
{
    const bool wb = (before & (CTX_WORD | CTX_WORD_U)) != 0, wa = (after & (CTX_WORD | CTX_WORD_U)) != 0, okb = !(before & CTX_BAD), oka = !(after & CTX_BAD);
    switch (look) {
    case RX_L_WORD_U:   return wb != wa;
    case RX_L_NWORD_U:  return okb && oka && wb == wa;
    case RX_L_WSTART_U: return !wb && wa;
    case RX_L_WEND_U:   return wb && !wa;
    case RX_L_WSTART_HALF_U: return okb && !wb;
    default:            return oka && !wa;      /* RX_L_WEND_HALF_U */
    }
}

typedef struct { uint32_t *dense, *sparse; uint32_t n; } rx_sparse;

static inline bool rx_sparse_add(rx_sparse *s, uint32_t v)
{
    uint32_t i = s->sparse[v];
    if (i < s->n && s->dense[i] == v) return false;
    s->dense[s->n] = v;
    s->sparse[v] = s->n++;
    return true;
}

/* ---- prefilter ------------------------------------------------------------------------------ */

/* The leading PF_MAX bytes of a literal are searched for with SIMD; the cap keeps that linear. */
enum { PF_NONE, PF_LIT, PF_BYTES, PF_LONG, PF_SET, PF_TEDDY, PF_AC };
enum { PF_MAX = 32 };
struct rx_prefilter {
    uint8_t  kind, n;           /* n: bytes in lit; PF_BYTES: at most 3, the unused ones repeat the first */
    uint8_t  lit[PF_MAX];
    uint8_t  rare[2];           /* PF_LIT, PF_LONG: where in lit the bytes are that are looked for first */
    bool     fast;
    uint8_t  nmask;             /* PF_TEDDY */
    bool     fat;               /* 16 buckets, the second 8 in the second half of these: */
    uint8_t  lo[2][3][16], hi[2][3][16];
    uint32_t bucket[17];
    const uint32_t *ids;
    uint32_t nlits;
    const rx_str *lits;         /* all of them; none if this only knows first bytes */
    size_t   min_len, max_len;
    const uint32_t *kmp;        /* PF_LONG */
    const bool *set;            /* PF_BYTES, PF_SET */
    const uint32_t *ac;         /* PF_AC */
    uint32_t ac_root;
    uint8_t  cls[256];
    rx_block *owner;            /* if it was made by rx_prefilter_new */
};
#if RX_WITH_PREFILTER
bool rx_pf_build(rx_ctx *x, const rx_str *lits, size_t n, rx_prefilter *p);
bool rx_pf_of_seq(rx_ctx *x, const rx_seq *s, rx_prefilter *p);
rx_seq *rx_pf_prefixes(const rx_hir *const *hirs, size_t n, bool all);
size_t rx_pf_start(const rx_prefilter *p, const uint8_t *hay, size_t at, size_t end);   /* or RX_NONE */
#endif
/* The first, or last, of three bytes in a part of the text; at <= end, start <= at. */
size_t rx_find_bytes(const uint8_t *hay, size_t at, size_t end, const uint8_t *three);
size_t rx_find_far(const uint8_t *hay, size_t at, size_t end, uint8_t b);   /* one byte; may be called from AVX2 code. at may be past the end */
size_t rx_rfind_bytes(const uint8_t *hay, size_t start, size_t at, const uint8_t *three);
/* The same, but any byte that is not ASCII will also do if `high`; and if there is none, the end or start. */
size_t rx_skip_bytes(const uint8_t *hay, size_t at, size_t end, const uint8_t *three, bool high);
size_t rx_rskip_bytes(const uint8_t *hay, size_t start, size_t at, const uint8_t *three, bool high);

size_t rx_cache_groups(const rx_cache *c);      /* of patterns, with a DFA each; 0 if one did for all */

/* ---- many matches at once ------------------------------------------------------------------- */

#if RX_WITH_BATCH && defined V16_SHUFFLE
#define RX_BATCH 1
#else
#define RX_BATCH 0
#endif
/* The shapes, by example: \w+ \w{2,5}   [a-z_]\w* [A-Z][a-z]+   "[^"]*"   \d{4}-\d{2}   \w+=\w+   error|\bwarnings?\b   (?:id|name)=\w+ "a": "[^"]*"
 * \d+(?:\.\d+)?   (?m)^\S+ */
enum { BATCH_NONE, BATCH_RUN, BATCH_WORD, BATCH_BETWEEN, BATCH_FIXED, BATCH_PAIR, BATCH_WORDS, BATCH_PHRASE, BATCH_CHAIN, BATCH_PARTS, BATCH_LINES, BATCH_COUNT };
/* What a set has that is not ASCII: nothing, all bytes, all characters, what \w has, or some ranges. */
enum { HIGH_NONE, HIGH_BYTES, HIGH_CHARS, HIGH_WORD, HIGH_RANGES };
/* BATCH_RUN: all runs, or those with a length (LONG). BATCH_WORD: a first byte and then a run: of a set that has all first ones (FIRST) or not (ANY),
 * that may be empty; or must not be (AFTER). */
enum { MODE_ALL, MODE_FIRST, MODE_ANY, MODE_LONG, MODE_AFTER };
enum { BATCH_SETS = 4, BATCH_ITEMS = 32 };
enum { FROM_START, FROM_END, FROM_MID, FROM_NOWHERE };
/* How far the mask of each item goes up to be where the match ends, and that of the last block down. By set, each with a multiple of 4, or
 * all with the same (rx_batch.fours): to fill up, the last is repeated. */
typedef struct { uint64_t left[32 + 3 * BATCH_SETS], right[32 + 3 * BATCH_SETS]; } rx_batch_shifts;
/* BATCH_WORDS, BATCH_PHRASE: words, in order of preference; more than BATCH_FEW are searched for in another way. Bytes that can be in two cases have 0x20 in `low`, and also in `text`. */
enum { BATCH_LIST = 64, BATCH_FEW = 8, BATCH_WORD_LEN = 32 };
typedef struct { uint8_t text[BATCH_WORD_LEN], low[BATCH_WORD_LEN], mask[BATCH_WORD_LEN]; } rx_batch_word;
typedef struct {
    uint8_t  n, min, max;               /* how many; the shortest and the longest */
    bool     odd;                       /* a letter in both cases is s or k: those can also be U+017F and U+212A, which are longer */
    bool     mixed;                     /* odd, but some s or k in both cases cannot be those */
    bool     nested;                    /* BATCH_PHRASE with a byte at its end: one can be found within another, or begin it */
    uint8_t  before, after;             /* what may not be next to a match: 0: anything may, 1: a word byte that is ASCII, 2: any word character */
    uint8_t  len[BATCH_LIST];
    uint8_t  rare[3], byte[3], fold[3]; /* n 1, with 2 bytes or more: which bytes to look for, rarest first; what they are, and their `low` */
    uint8_t  lo[3][16], hi[3][16];      /* else: which words (as bits) the first three bytes can be of, by their halves; as Teddy does it */
    uint8_t  first;                     /* with `by`: what they all begin with, or 0xFF */
    const uint64_t (*by)[256];          /* more than BATCH_FEW: which words have a byte as their first, second and third; lo and hi are of groups of words then */
    rx_batch_word v[];
} rx_batch_words;
/* BATCH_CHAIN: up to so many steps, each some words or a run of one class. After each run comes what cannot be part of it, or its length is
 * fixed, or nothing has to come: so there is only one way to match, and nothing to go back for. Or a gap: words that can also be in it. */
enum { BATCH_STEPS = 16 };
typedef struct {
    const rx_batch_words *words;        /* NULL: a run, of min to max characters; max 0: no limit */
    const rx_range *ranges;             /* HIGH_RANGES */
    uint32_t nranges, min, max;
    uint8_t  set[16], high;
    bool     sharp;                     /* a run: what comes before it cannot end with a member of it, so going back it begins at one place only */
    uint8_t  gap;                       /* the words after it can also be in it: 1: the last place they fit, 2: the first */
    bool     over;                      /* a run after it can have the same in it, and needs one character: it may have to give that back */
} rx_batch_step;
typedef struct { int8_t step; uint8_t off; } rx_batch_edge;     /* so far into that step; step -1: the group is never there */
/* BATCH_CHAIN where attempts are close together: its first `steps` steps, all at once in masks of up to 4 KB of text. Each operation takes a set:
 * one more byte of it, or (MASK_STAR) as many as there are. */
enum { MASK_SETS = 12, MASK_OPS = 40, MASK_STAR = 0x80 };
struct rx_batch_;
typedef struct {
    uint8_t  nsets, nops, steps;
    uint8_t  probe;                     /* the operation that finds the first word: what is left then are attempts of the other search */
    uint32_t worth;                     /* attempts have to be closer together than this many bytes */
    uint32_t shortest;                  /* no match has fewer bytes in those steps */
    uint8_t  op[MASK_OPS], of[BATCH_STEPS];     /* of: the set of a run */
    struct {
        const struct rx_batch_ *more;   /* what is not ASCII, for high_members(); or NULL */
        const rx_range *ranges;
        uint32_t nranges;
        bool     one;                   /* a byte: text, with `low` in it */
        bool     counted;               /* its characters are counted, so none may have more than a byte */
        bool     run;                   /* some run without a limit is of it */
        uint8_t  text, low, high, set[16];
    } set[MASK_SETS];
} rx_batch_masks;
typedef struct {
    const rx_batch_masks *masks;        /* or NULL */
    const rx_batch_edge (*at)[2];       /* where groups begin and end */
    uint32_t worth;                     /* looking for `rare` has to skip so many bytes on average */
    uint32_t dense;                     /* where attempts fail closer together than this many bytes, the engines are faster */
    uint8_t  must;                      /* seek: what `rare` would be; without one there is no match */
    uint8_t  seek;                      /* the step with words after a gap that are looked for instead of `rare`; 0: none */
    uint8_t  n, rare;                   /* a byte that every match has, at the first word or after it; 0xFF: none */
    uint8_t  lead;                      /* it begins with so many runs; the word that is searched for comes after them */
    uint8_t  near_min, near[16], near_high;     /* that many bytes before the word have to be of these */
    uint32_t word_worth;                /* the same for `seek` */
    uint8_t  word_upto[16], word_high;  /* upto, upto_high for that */
    bool     check;                     /* what is before `seek` has no gap: it is looked at before going there */
    bool     gaps;                      /* some step has a gap, or `over` */
    bool     over;
    bool     open, lines;               /* there is a run without a limit; no match has a \n in it */
    uint8_t  upto[16], upto_high;       /* all that can be from that word to `rare` */
    uint8_t  other, other_step, other_off;          /* a second byte like `rare`, or 0xFF, and where in the chain it is: for where attempts fail, and it is far away */
    uint8_t  all[16];                   /* all that can be in a match, of ASCII */
    rx_batch_step v[];
} rx_batch_chain;
/* BATCH_PARTS: a row of runs, where some in a row can also be missing, or come again and again: a group, as (?:\.\d+)? is. The next character always
 * tells which way to go. Each match has the key: one certain byte, or the start of its first run that has to be there. From that the match goes back over
 * the steps before it and on over the others. */
enum { PART_STEPS = 40, PART_NEAR = 8 };
enum { PART_RUN, PART_OPT, PART_STAR };       /* the last two: a group; its steps come right after it. One or more: once, and then PART_STAR */
typedef struct {
    rx_batch_step run;
    uint8_t kind, inside, of;           /* inside: how many steps the group has. of: 0, or 1 + the group this is in */
} rx_batch_part;
typedef struct {
    const uint8_t (*at)[2];             /* before which steps groups of the pattern begin and end; 0xFF: never there */
    uint8_t  n, key;
    bool     starts;                    /* the key is where a run starts, else `byte`, with `low` in it */
    uint8_t  byte, low;
    uint32_t look;                      /* that byte can also be before the key: a match that has it further on, but begins earlier, ends within so many bytes of this one's start */
    int8_t   off;                       /* so far from the key is one of `second`, or a byte that is not ASCII, if that can be; 0: nothing is known */
    bool     high, via;                 /* second has members that are not ASCII; and so do the steps between */
    uint8_t  second[16], lead[16];      /* lead: what members of the run that are not ASCII begin with, see rx_batch.lead */
    rx_batch_part v[];
} rx_batch_parts;
/* BATCH_LINES: patterns with (?m)^ at the start, $ at the end or both. How they are searched for:
 * LINES_FROM: from every line start on, at which one of `first` is, the steps of way[0], and if that is no match, way[1]: without an optional part that they begin with.
 * LINES_KEY: ^\s*#: a run that can go over line ends, and then the byte `key`: from that back to the first line start, and on over the other steps.
 * LINES_END: \s+$: from a line end back over the run.
 * LINES_WORD: ^.*error.*$, also without ^ or $: from the word both ways. */
enum { LINES_FROM, LINES_KEY, LINES_END, LINES_WORD };
typedef struct {
    uint8_t  mode, key, low;            /* key: with `low` in it */
    bool     from, to;                  /* there is ^; there is $ */
    bool     high;                      /* `first` has members that are not ASCII */
    uint8_t  first[16];                 /* LINES_END: what the run has */
    uint8_t  musts, must[3];            /* so many bytes, one of which every match has; 0: that is not known */
    bool     over;                      /* before that there can be line ends */
    uint32_t slack;                     /* a step that fails has looked at fewer bytes than this */
    const rx_batch_parts *way[2];
    const rx_batch_words *words;
    rx_batch_step run;                  /* LINES_KEY, LINES_END, LINES_WORD */
} rx_batch_lines;
typedef struct { uint8_t from; int8_t off; } rx_batch_place;    /* relative to where a match starts, ends, or its first run does */
typedef struct rx_batch_ {
    uint8_t  kind, high;
    uint8_t  open, close;               /* BATCH_BETWEEN; BATCH_PAIR: close is what is between the runs; BATCH_PHRASE: what comes after the run, or 0xFF */
    bool     twin;                      /* open and close are the same, and no other ASCII byte can end it */
    uint8_t  mode;                      /* BATCH_RUN, BATCH_WORD */
    uint32_t min, max;                  /* those: how many characters a run has; max 0: no limit. BATCH_BETWEEN, BATCH_PHRASE: min 1 if it may not be empty */
    uint8_t  nsets, len;                /* BATCH_FIXED: how many bytes; of a set: its one byte, or 0xFF, and how many items have it */
    uint8_t  only[BATCH_SETS], uses[BATCH_SETS];
    uint8_t  first[BATCH_SETS], fours;  /* where its shifts begin; if there are at most two sets of at most 8 items: how many times 4 each has, else 0 */
    uint8_t  sure, sure_at, sure_set;   /* the rarest of those bytes, which item it is, and which set; 0xFF: none. Of runs: all there is to one, or its first byte */
    const rx_batch_shifts *shifts;
    const rx_batch_words *words;        /* BATCH_CHAIN: the first ones */
    const rx_batch_chain *chain;
    const rx_batch_parts *parts;
    const rx_batch_lines *lines;
    uint8_t  set[BATCH_SETS][16];       /* the ASCII part, see rx_run_exits */
    uint8_t  lead[16];                  /* what those that are not ASCII begin with; not for HIGH_BYTES */
    const rx_range *ranges;             /* HIGH_RANGES */
    uint32_t nranges, ngroups;
    const rx_batch_place (*groups)[2];
    uint8_t  before, after;             /* \b there that has to be looked at: 1: ASCII, 2: Unicode. For words: see rx_batch_words */
    uint8_t  skip;                      /* begins with \b\w+, and \b is left out: only where a search starts within a word that matters. Same values */
    uint8_t  tail;                      /* the same with \w+\b at the end, and a search that ends within a word */
    uint8_t  starts;                    /* BATCH_CHAIN that begins with a run: 1: it has to begin with one of `start`; 2: it begins at the first of those in it */
    uint32_t whole;                     /* BATCH_RUN: matches are whole words of at most so many characters; 0: no limit */
    uint8_t  start[16];
} rx_batch;
#if RX_BATCH
/* rare: every match has a word in it, or is one of a few: they are searched for faster than this can look at the text. fast: the engines
 * skip to where a match can begin. copy: h will not last. lf: lines end with \n. */
void rx_batch_plan(rx_ctx *x, const rx_hir *h, uint32_t ngroups, bool rare, bool fast, bool copy, bool lf, rx_batch *q);
/* For searches that are not anchored nor want the earliest. 0: no more matches; but if *unsure is not RX_NONE, there may be some, which this
 * cannot tell from *unsure on. Only BATCH_FIXED, BATCH_WORDS, BATCH_PHRASE, BATCH_CHAIN and BATCH_LINES are ever unsure. No match of the first two is longer than BATCH_REACH.
 * BATCH_CHAIN and BATCH_LINES also are where that would take longer than the engines do, and may then have found some before it. */
enum { BATCH_REACH = BATCH_ITEMS * 4 };
/* masks: kept from one call to the next, 0 at first: whether BATCH_CHAIN is to go on by masks. It begins with that after so many attempts that are
 * close together, rx_masks_after; tests set that to 1, which means at once and always. */
extern uint32_t rx_masks_after;
extern uint32_t rx_ahead_after;     /* after how many matches rx_next begins to find more than one at a time; 1 in tests */
extern uint32_t rx_long_line;       /* BATCH_LINES: attempts that look at more than that are left to the engines; less in tests */
extern uint32_t rx_lines_idle;      /* BATCH_LINES: when it looks for a byte that every match has; 1 in tests */
extern uint32_t rx_far_off;         /* how far away `other` has to be to go there; less in tests */
size_t rx_batch_search(const rx_batch *q, const rx_input *in, rx_match *m, size_t cap, rx_span *groups, size_t n, size_t *unsure, uint8_t *masks);
#endif

/* For rx_team_find: how far past where a match starts one has to look, at least; 0: that is not known, or matches can be empty. */
size_t rx_reach(const rx_regex *re);
const rx_batch *rx_batch_of(const rx_regex *re);
/* For tests: how long the pieces are, 0: as it sees fit; and how far past them a thread looks. */
void rx_team_tune(rx_team *t, size_t piece, size_t look);

#if RX_WITH_AVX2
/* Whether this processor has AVX2, with BMI, BMI2 and LZCNT, and the system saves its registers. Asked once: 0 not yet, 1 no, 2 yes. */
extern int rx_avx2_known;
RX_COLD int rx_ask_avx2(void);
static inline bool rx_avx2(void)
{
    int r = __atomic_load_n(&rx_avx2_known, __ATOMIC_RELAXED);
    if (RX_UNLIKELY(!r)) r = rx_ask_avx2();
    return r == 2;
}
#endif

/* ---- strategy ------------------------------------------------------------------------------- */

typedef enum { RX_S_CORE, RX_S_LITERAL, RX_S_REVERSE_ANCHORED, RX_S_REVERSE_SUFFIX, RX_S_REVERSE_INNER } rx_strategy;
/* all: the union of the patterns' properties. pf: for the last two. prefix: what comes before the
 * literal, for the last. Never returns RX_S_LITERAL. */
rx_strategy rx_choose(rx_ctx *x, rx_hir *const *hirs, size_t n, const rx_hir_props *all, bool auto_prefilter, bool have_fast,
                      rx_prefilter *pf, rx_hir **prefix);

/* ---- engines -------------------------------------------------------------------------------- */

typedef struct rx_pike rx_pike;
/* The ..._new functions of the engines take an old one to use the memory of, or NULL. When they return NULL,
 * the old one is gone too. */
rx_pike *rx_pike_new(rx_pike *old, const rx_nfa *nfa, size_t max_slots);
void rx_pike_free(rx_pike *p);
/* slots[0..nslots] receives the winner's; nslots may be 0. start_state: the NFA's own when RX_INF. For
 * all engines, a start state other than that is for anchored searches only. */
bool rx_pike_search(rx_pike *p, const rx_nfa *nfa, const rx_input *in, uint32_t start_state, bool all,
                    const rx_prefilter *pf, size_t *slots, size_t nslots, size_t *end, uint32_t *pattern);
size_t rx_pike_which(rx_pike *p, const rx_nfa *nfa, const rx_input *in, bool all, bool utf8_empty,
                     uint8_t *matched, size_t npatterns);

/* The searches that try one start after the other look at HOP_WASTE bytes in vain at most, or they could take quadratic
 * time. If that happens a lot, they are not tried for a while. */
enum { HOP_WASTE = 64, HOP_REST = 500 };
typedef struct { int32_t luck, rest; } rx_luck;
static inline void rx_unlucky(rx_luck *l) { if (--l->luck < -8) *l = (rx_luck){0, HOP_REST}; }
static inline void rx_lucky(rx_luck *l) { if (l->luck < 8) l->luck++; }

/* runs: for states that ASCII bytes lead back to without setting a slot, those bytes: see rx_run_exits. any_run[state]: whether there are some. */
typedef struct { uint32_t n, shift, start; const uint64_t *tab, *mat; const uint32_t *pat_start, *looks; const uint8_t (*runs)[16], *any_run; } rx_onepass;
/* Which of the 16 bytes at p are not in a set of ASCII bytes, as bits. Bit h of set[l] is for byte 16 * h + l. */
static inline uint32_t rx_run_exits(const uint8_t *set, const uint8_t *p)
{
#ifdef V16_SHUFFLE
    static const uint8_t bit[16] = {1, 2, 4, 8, 16, 32, 64, 128};
    const rx_v16 x = V16_LOAD(p), l = V16_SHUFFLE(V16_LOAD(set), x), h = V16_SHUFFLE(V16_LOAD(bit), V16_AND(V16_HIGH(x), V16_SET1(15)));
    return V16_BITS(V16_EQ(V16_AND(l, h), V16_SET1(0)));
#else
    uint32_t out = 0;
    for (uint32_t i = 0; i < 16; i++) out |= (uint32_t)(p[i] >= 0x80 || !(set[p[i] & 15] >> (p[i] >> 4) & 1)) << i;
    return out;
#endif
}
#if RX_WITH_ONEPASS
/* only_patterns: build just pat_start, leaving start 0. all: do not stop at a match. limit: bytes. */
bool rx_onepass_build(rx_ctx *x, const rx_nfa *nfa, bool only_patterns, bool all, size_t limit, rx_onepass *out);
bool rx_onepass_search(const rx_onepass *o, const rx_nfa *nfa, const rx_input *in, uint32_t start,
                       size_t *restrict slots, size_t *end, uint32_t *pattern);
/* Like rx_dfa_hop, with the groups, but the caller looks at luck->rest: tries the places where the pattern of `start` can start.
 * For regexes of one pattern: a match sets all of its slots, but not those of others. */
int rx_onepass_hop(const rx_onepass *o, const rx_nfa *nfa, const rx_input *in, uint32_t start, const rx_prefilter *pf, rx_luck *luck,
                   size_t *restrict slots, size_t *from, size_t *end, uint32_t *pattern);
#endif

typedef struct rx_back rx_back;
enum { RX_BACK_LIMIT = 1 << 16 };       /* the default */
#if RX_WITH_BACKTRACK
rx_back *rx_back_new(rx_back *old, size_t limit);       /* bytes; 0: the default */
void rx_back_free(rx_back *b);
size_t rx_back_max_len(const rx_back *b, const rx_nfa *nfa);
size_t rx_back_memory(const rx_back *b);
int rx_back_search(rx_back *b, const rx_nfa *nfa, const rx_input *in, uint32_t start, const rx_prefilter *pf,
                   size_t *restrict slots, size_t nslots, size_t *end, uint32_t *pattern);
#endif
size_t rx_pike_memory(const rx_pike *p);

typedef struct rx_dfa rx_dfa;
enum { RX_MIN_CLEARS = 3, RX_MIN_BYTES_PER_STATE = 10 };        /* upstream's thresholds for giving up */
enum { DFA_NOMATCH = 0, DFA_MATCH = 1, DFA_GAVE_UP = -1, DFA_UNSURE = -2 };
#if RX_WITH_LAZY_DFA || RX_WITH_FULL_DFA
/* tag_start: mark start states, for a prefilter. quit: NULL, or 256 entries. wide: decide Unicode word assertions next to
 * characters that are not ASCII, instead of giving up; only for the searches below, as going one step at a time does not see them. */
rx_dfa *rx_dfa_new(rx_dfa *old, const rx_nfa *nfa, size_t budget, bool all, bool tag_start, const bool *quit, bool wide);
/* For only the patterns lo to hi - 1. It works in the memory of `whole`, made by rx_dfa_new for three patterns or more, which must
 * be kept and left alone meanwhile. */
rx_dfa *rx_dfa_part(const rx_dfa *whole, size_t budget, uint32_t lo, uint32_t hi);
size_t rx_dfa_min_budget(const rx_nfa *nfa);
void rx_dfa_patience(rx_dfa *d, uint32_t min_clears, uint32_t min_bytes_per_state);     /* 0: the default */
size_t rx_dfa_memory(const rx_dfa *d);
const uint8_t *rx_dfa_classes(const rx_dfa *d, uint32_t *n);        /* the NFA's, but for quit bytes */
bool rx_dfa_quits(const rx_dfa *d, uint8_t b);
/* Why the last search gave up: at is where. */
uint32_t rx_dfa_why(const rx_dfa *d, size_t *at);
void rx_dfa_begin(rx_dfa *d, size_t at);        /* for searches one step at a time */
void rx_dfa_end(rx_dfa *d, size_t at);
size_t rx_dfa_progress(const rx_dfa *d, size_t at);
void rx_dfa_free(rx_dfa *d);
/* Without a match, *end is how far it had to look. */
int rx_dfa_fwd(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *end, uint32_t *pattern);
/* Need not find matches that start after `limit`; so it stops soon after that, if nothing has begun by then. Not for `all`. */
int rx_dfa_fwd_until(rx_dfa *d, const rx_input *in, size_t limit, size_t *end, uint32_t *pattern);
/* Tries to find a match and where it starts in one pass, by trying the places where one can start. DFA_UNSURE: that
 * was not to be, search from *start on; no match starts before. Only for forward DFAs, not for `all`. */
int rx_dfa_hop(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *start, size_t *end, uint32_t *pattern);
/* Scans backwards from `from` to in->start, whatever in->end is; the match must end at `from`. pattern: RX_INF for any.
 * Gives up, rather than look at what is before `floor`; RX_NONE: no floor. */
int rx_dfa_rev(rx_dfa *d, const rx_input *in, size_t from, uint32_t pattern, size_t floor, size_t *start, uint32_t *which);
/* Only whether there is a match anywhere; not for `all`, nor with utf8_empty. */
int rx_dfa_has(rx_dfa *d, const uint8_t *hay, size_t len, const rx_prefilter *pf);
/* Marks every pattern that matches anywhere, for a DFA made with `all`. */
int rx_dfa_which(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count);
/* The same, for searches in groups. With in->earliest, rx_dfa_why() says where the match ended. */
int rx_dfa_part_which(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count);
#endif

/* table[state + cls], in an order that matters: scans wait for one state to look up the next, so what is not known before
 * that has to have as little as possible done to it. Here the class goes to the pointer first, and only the load is left. Compilers
 * undo that when they see through it, hence the barrier. */
static inline uint32_t rx_follow(const uint32_t *table, uint32_t state, uint32_t cls)
{
    const uint32_t *row = table + cls;
    __asm__("" : "+r"(row));
    return row[state];
}

/* A state id is its offset in the transition table plus tags. All tags are above any offset, so the
 * scan loop asks one question of an id: is it >= TAG_MIN? */
#define TAG_SKIP    0x04000000u         /* few bytes lead out of it: see rx_skip_bytes. Not in ids given to others */
#define TAG_START   0x08000000u         /* only when asked for */
#define TAG_MATCH   0x10000000u
#define ID_DEAD     0x20000000u
#define ID_GAVE_UP  0x40000000u
#define ID_WIDE     0x60000000u         /* depends on the character the byte is part of: see wide_fwd() in dfa.c */
#define ID_UNKNOWN  0x80000000u
#define TAG_MIN     TAG_SKIP
#define OFFSET_MASK (TAG_SKIP - 1)

/* One step at a time; at is only used to judge progress when the cache fills up. */
uint32_t rx_dfa_start(rx_dfa *d, uint32_t nfa_state, uint32_t ctx, size_t at);
uint32_t rx_dfa_step(rx_dfa *d, uint32_t id, uint32_t cls, size_t at);     /* id below ID_DEAD; cls nclasses: the end */
size_t rx_dfa_matches(const rx_dfa *d, uint32_t id, const uint32_t **patterns);
void rx_dfa_reset(rx_dfa *d);
size_t rx_dfa_clears(const rx_dfa *d);
/* States are numbered from 0 in order of discovery, as long as the cache is not cleared. */
uint32_t rx_dfa_count(const rx_dfa *d);
uint32_t rx_dfa_index(const rx_dfa *d, uint32_t id);
uint32_t rx_dfa_id(const rx_dfa *d, uint32_t index);

#if RX_WITH_FULL_DFA
/* rx_table_find_start, with two members of the input given apart: changing them there, just before a
 * short search, makes the CPU wait for its own writes. */
int rx_table_rev(const rx_table *t, const rx_input *in, uint32_t only_pattern, bool earliest, rx_half *h);
#endif
#if RX_WITH_LAZY_DFA
const rx_nfa *rx_hybrid_nfa(const rx_hybrid *h);
bool rx_hybrid_quits(const rx_hybrid *h, uint8_t b);
uint32_t rx_hybrid_start_input(rx_hybrid *h, const rx_input *in, int before);
#endif

/* ---- what rx_config.h leaves out ------------------------------------------------------------ */

/* These stand in for it, so that the rest needs to know little of it. None can really be reached, as there is
 * nothing to call them on. */
#if !RX_WITH_PREFILTER
static inline bool rx_pf_build(rx_ctx *x, const rx_str *l, size_t n, rx_prefilter *p) { (void)x; (void)l; (void)n; memset(p, 0, sizeof *p); return false; }
static inline bool rx_pf_of_seq(rx_ctx *x, const rx_seq *s, rx_prefilter *p) { (void)s; return rx_pf_build(x, NULL, 0, p); }
static inline rx_seq *rx_pf_prefixes(const rx_hir *const *h, size_t n, bool all) { (void)h; (void)n; (void)all; return NULL; }
static inline size_t rx_pf_start(const rx_prefilter *p, const uint8_t *hay, size_t at, size_t end) { (void)p; (void)hay; (void)end; return at; }
static inline bool rx_prefilter_find(const rx_prefilter *p, const void *hay, size_t s, size_t e, rx_span *w) { (void)p; (void)hay; (void)s; (void)e; (void)w; return false; }
static inline bool rx_prefilter_prefix(const rx_prefilter *p, const void *hay, size_t s, size_t e, rx_span *w) { return rx_prefilter_find(p, hay, s, e, w); }
static inline rx_prefilter_info rx_prefilter_describe(const rx_prefilter *p) { (void)p; return (rx_prefilter_info){.name = "none"}; }
#endif
#if !RX_WITH_ONEPASS
static inline bool rx_onepass_build(rx_ctx *x, const rx_nfa *nfa, bool only, bool all, size_t limit, rx_onepass *out) { (void)x; (void)nfa; (void)only; (void)all; (void)limit; (void)out; return false; }
static inline bool rx_onepass_search(const rx_onepass *o, const rx_nfa *nfa, const rx_input *in, uint32_t start, size_t *slots, size_t *end, uint32_t *pattern) { (void)o; (void)nfa; (void)in; (void)start; (void)slots; (void)end; (void)pattern; return false; }
static inline int rx_onepass_hop(const rx_onepass *o, const rx_nfa *nfa, const rx_input *in, uint32_t start, const rx_prefilter *pf, rx_luck *luck, size_t *slots, size_t *from, size_t *end, uint32_t *pattern) { (void)o; (void)nfa; (void)start; (void)pf; (void)luck; (void)slots; (void)end; (void)pattern; *from = in->start; return DFA_UNSURE; }
#endif
#if !RX_WITH_BACKTRACK
static inline rx_back *rx_back_new(rx_back *old, size_t limit) { (void)old; (void)limit; return NULL; }
static inline void rx_back_free(rx_back *b) { (void)b; }
static inline size_t rx_back_max_len(const rx_back *b, const rx_nfa *nfa) { (void)b; (void)nfa; return 0; }
static inline size_t rx_back_memory(const rx_back *b) { (void)b; return 0; }
static inline int rx_back_search(rx_back *b, const rx_nfa *nfa, const rx_input *in, uint32_t start, const rx_prefilter *pf, size_t *slots, size_t nslots, size_t *end, uint32_t *pattern) { (void)b; (void)nfa; (void)in; (void)start; (void)pf; (void)slots; (void)nslots; (void)end; (void)pattern; return RX_GAVE_UP; }
#endif
#if !RX_WITH_LAZY_DFA && !RX_WITH_FULL_DFA      /* dfa.c is part of both */
static inline rx_dfa *rx_dfa_new(rx_dfa *old, const rx_nfa *nfa, size_t budget, bool all, bool tag, const bool *quit, bool wide) { (void)old; (void)nfa; (void)budget; (void)all; (void)tag; (void)quit; (void)wide; return NULL; }
static inline void rx_dfa_free(rx_dfa *d) { (void)d; }
static inline rx_dfa *rx_dfa_part(const rx_dfa *w, size_t budget, uint32_t lo, uint32_t hi) { (void)w; (void)budget; (void)lo; (void)hi; return NULL; }
static inline void rx_dfa_patience(rx_dfa *d, uint32_t c, uint32_t b) { (void)d; (void)c; (void)b; }
static inline uint32_t rx_dfa_why(const rx_dfa *d, size_t *at) { (void)d; *at = 0; return 0; }
static inline int rx_dfa_fwd_until(rx_dfa *d, const rx_input *in, size_t limit, size_t *end, uint32_t *pattern) { (void)d; (void)in; (void)limit; (void)end; (void)pattern; return DFA_GAVE_UP; }
static inline size_t rx_dfa_memory(const rx_dfa *d) { (void)d; return 0; }
static inline int rx_dfa_fwd(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *end, uint32_t *pattern) { (void)d; (void)in; (void)pf; (void)end; (void)pattern; return DFA_GAVE_UP; }
static inline int rx_dfa_rev(rx_dfa *d, const rx_input *in, size_t from, uint32_t pattern, size_t floor, size_t *start, uint32_t *which) { (void)d; (void)in; (void)from; (void)pattern; (void)floor; (void)start; (void)which; return DFA_GAVE_UP; }
static inline int rx_dfa_hop(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, size_t *start, size_t *end, uint32_t *pattern) { (void)d; (void)pf; (void)end; (void)pattern; *start = in->start; return DFA_UNSURE; }
static inline int rx_dfa_has(rx_dfa *d, const uint8_t *hay, size_t len, const rx_prefilter *pf) { (void)d; (void)hay; (void)len; (void)pf; return DFA_GAVE_UP; }
static inline int rx_dfa_part_which(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count) { (void)pf; (void)d; (void)in; (void)matched; (void)count; return DFA_GAVE_UP; }
static inline int rx_dfa_which(rx_dfa *d, const rx_input *in, const rx_prefilter *pf, uint8_t *matched, size_t *count) { (void)pf; (void)d; (void)in; (void)matched; (void)count; return DFA_GAVE_UP; }
#endif
#if !RX_WITH_LAZY_DFA
static inline const rx_nfa *rx_hybrid_nfa(const rx_hybrid *h) { (void)h; return NULL; }
static inline bool rx_hybrid_quits(const rx_hybrid *h, uint8_t b) { (void)h; (void)b; return false; }
static inline uint32_t rx_hybrid_start_input(rx_hybrid *h, const rx_input *in, int before) { (void)h; (void)in; (void)before; return ID_DEAD; }
static inline uint32_t rx_hybrid_step(rx_hybrid *h, uint32_t id, uint8_t b) { (void)h; (void)b; return id; }
static inline uint32_t rx_hybrid_eoi(rx_hybrid *h, uint32_t id) { (void)h; return id; }
static inline size_t rx_hybrid_matches(const rx_hybrid *h, uint32_t id, const uint32_t **p) { (void)h; (void)id; (void)p; return 0; }
static inline void rx_hybrid_search_update(rx_hybrid *h, size_t at) { (void)h; (void)at; }
static inline bool rx_hybrid_is_dead(uint32_t id) { (void)id; return true; }
static inline bool rx_hybrid_is_quit(uint32_t id) { (void)id; return false; }
#endif
#if !RX_WITH_FULL_DFA
static inline rx_status rx_table_new(const rx_nfa *nfa, const rx_table_options *opt, rx_table **out) { (void)nfa; (void)opt; *out = NULL; return RX_E_NOT_BUILT; }
static inline void rx_table_free(rx_table *t) { (void)t; }
static inline rx_table_info rx_table_describe(const rx_table *t) { (void)t; return (rx_table_info){0}; }
static inline int rx_table_find_end(const rx_table *t, const rx_input *in, rx_half *h) { (void)t; (void)in; (void)h; return RX_GAVE_UP; }
static inline int rx_table_rev(const rx_table *t, const rx_input *in, uint32_t only, bool earliest, rx_half *h) { (void)t; (void)in; (void)only; (void)earliest; (void)h; return RX_GAVE_UP; }
static inline uint32_t rx_table_step(const rx_table *t, uint32_t id, uint8_t b) { (void)t; (void)b; return id; }
static inline uint32_t rx_table_eoi(const rx_table *t, uint32_t id) { (void)t; return id; }
static inline size_t rx_table_matches(const rx_table *t, uint32_t id, const uint32_t **p) { (void)t; (void)id; (void)p; return 0; }
static inline bool rx_table_is_dead(const rx_table *t, uint32_t id) { (void)t; (void)id; return true; }
static inline bool rx_table_is_quit(const rx_table *t, uint32_t id) { (void)t; (void)id; return false; }
#endif

#endif
