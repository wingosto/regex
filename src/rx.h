/* rx: a C port of rust-lang/regex. Linear-time regular expressions over bytes, Unicode by default.
 *
 * A compiled rx_regex is immutable and can be shared between threads. Everything a search writes to
 * lives in an rx_cache: one per thread. It grows with what the text asks for; when there is no more memory, searches do without. */
#ifndef RX_H
#define RX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rx_config.h"

#define RX_NONE SIZE_MAX        /* offset of a group that did not take part in the match */

typedef struct rx_regex rx_regex;
typedef struct rx_cache rx_cache;
typedef struct rx_prefilter rx_prefilter;       /* see rx_automata.h */

/* Syntax flags; the letter is the inline form, (?i). */
enum {
    RX_ICASE      = 1u << 0,    /* i */
    RX_MULTILINE  = 1u << 1,    /* m: ^ and $ match at line boundaries */
    RX_DOTALL     = 1u << 2,    /* s: . matches the line terminator */
    RX_SWAP_GREED = 1u << 3,    /* U */
    RX_EXTENDED   = 1u << 4,    /* x: ignore whitespace, allow # comments */
    RX_CRLF       = 1u << 5,    /* R: \r\n is a line terminator too */
    RX_NO_UNICODE = 1u << 6,    /* (?-u) */
    RX_BYTES      = 1u << 7,    /* like regex::bytes: matches need not be valid UTF-8 */
    RX_MATCH_ALL  = 1u << 8,    /* report the longest of all matches rather than leftmost-first */
    RX_OCTAL      = 1u << 9,    /* \141 is an octal escape; without this it is an error */
    RX_EMPTY_MIN  = 1u << 10,   /* a{,5} is a{0,5}; without this it is an error */
    RX_EMPTY_ANYWHERE = 1u << 11,   /* without RX_BYTES: an empty match may split a codepoint after all */
    /* engine switches, for testing and measuring; results are the same either way */
    RX_NO_DFA       = 1u << 16,
    RX_NO_PREFILTER = 1u << 17,
    RX_NO_ONEPASS   = 1u << 18,
    RX_NO_BACKTRACK = 1u << 19,
    RX_PIKE_ONLY    = 15u << 16,
    RX_FULL_DFA     = 1u << 20, /* work out small DFAs in full: less memory per cache and no surprises, but
                                 * compiling takes longer, and searching is no faster than with the lazy one */
    RX_NO_HYBRID    = 1u << 22, /* the same, and never use the lazy one, even for patterns that are too large */
    RX_NO_CLASSES   = 1u << 21, /* DFAs keep all 256 bytes apart: larger, but easier to read */
    RX_SHRINK       = 1u << 23  /* spend more time on compiling to make reversed programs with large Unicode classes
                                 * smaller. Worth it before working out a DFA in full */
};

/* Which groups to compile in. Fewer make for smaller programs; the others then do not exist. */
typedef enum { RX_CAPS_ALL, RX_CAPS_IMPLICIT, RX_CAPS_NONE } rx_caps;      /* implicit: only group 0, the match */

typedef struct {
    uint32_t flags;
    uint32_t nest_limit;        /* 0: 250 */
    size_t   size_limit;        /* 0: 10 MiB of compiled program */
    size_t   dfa_cache;         /* 0: 2 MiB per lazy DFA, at most: they start small and grow. A set that needs
                               * more gets up to 64 DFAs of half that, for a part of the patterns each. With a Unicode
                               * word assertion each can take half as much again, once the text is not ASCII */
    size_t   onepass_limit;     /* 0: 1 MiB of one-pass DFA; beyond that, do without */
    size_t   full_dfa_limit;    /* 0: 40 KiB for each direction with RX_FULL_DFA; beyond that, do without */
    uint32_t full_dfa_states;   /* 0: 30. Do not even try for programs with more states than this */
    rx_caps  captures;          /* RX_CAPS_NONE only makes a difference to rx_nfa_new */
    uint8_t  line_terminator;   /* used when has_line_terminator, else '\n' */
    bool     has_line_terminator;
    const rx_prefilter *prefilter;  /* use this one, rather than find one. It must outlive the regex, and
                                     * must find something wherever a match can start */
} rx_options;

typedef enum {
    RX_OK = 0,
    RX_E_NOMEM, RX_E_TOO_BIG, RX_E_PATTERN_UTF8,
    /* syntax */
    RX_E_CLASS_ESCAPE_INVALID, RX_E_CLASS_RANGE_INVALID, RX_E_CLASS_RANGE_LITERAL,
    RX_E_CLASS_UNCLOSED, RX_E_DECIMAL_INVALID, RX_E_ESCAPE_HEX_EMPTY, RX_E_ESCAPE_HEX_INVALID,
    RX_E_ESCAPE_HEX_DIGIT, RX_E_ESCAPE_EOF, RX_E_ESCAPE_UNRECOGNIZED, RX_E_FLAG_DANGLING_NEGATION,
    RX_E_FLAG_DUPLICATE, RX_E_FLAG_REPEATED_NEGATION, RX_E_FLAG_EOF, RX_E_FLAG_UNRECOGNIZED,
    RX_E_GROUP_NAME_DUPLICATE, RX_E_GROUP_NAME_EMPTY, RX_E_GROUP_NAME_INVALID, RX_E_GROUP_NAME_EOF,
    RX_E_GROUP_UNCLOSED, RX_E_GROUP_UNOPENED, RX_E_NEST_LIMIT, RX_E_REP_COUNT_INVALID,
    RX_E_REP_COUNT_EMPTY, RX_E_REP_COUNT_UNCLOSED, RX_E_REP_MISSING, RX_E_WORD_UNCLOSED,
    RX_E_WORD_UNRECOGNIZED, RX_E_WORD_EOF, RX_E_UNICODE_CLASS_INVALID, RX_E_BACKREFERENCE,
    RX_E_LOOKAROUND,
    /* meaning */
    RX_E_UNICODE_NOT_ALLOWED, RX_E_INVALID_UTF8, RX_E_LINE_TERMINATOR, RX_E_PROPERTY_NOT_FOUND,
    RX_E_PROPERTY_VALUE_NOT_FOUND,
    RX_E_PERL_UNAVAILABLE, RX_E_CASE_UNAVAILABLE,       /* rx_config.h: left out of this build */
    /* rx_automata.h */
    RX_E_DFA_WORD, RX_E_NOT_ONEPASS, RX_E_BAD_TABLE, RX_E_BAD_NFA,
    RX_E_WORD_UNAVAILABLE, RX_E_NOT_BUILT,              /* rx_config.h: left out of this build */
    RX_E_COUNT
} rx_status;

typedef struct {
    rx_status code;
    uint32_t  pattern;          /* which pattern of a set */
    size_t    start, end;       /* byte span of the problem within that pattern */
    bool      has_other;        /* for duplicates: other is where the first one is */
    struct { size_t start, end; } other;
} rx_error;

typedef struct { const char *ptr; size_t len; } rx_str;
typedef struct { size_t start, end; } rx_span;
typedef struct { size_t start, end; uint32_t pattern; } rx_match;
typedef struct { size_t at; uint32_t pattern; } rx_half;    /* one end of a match */

/* The haystack is always the whole text, and start..end the part to search: ^, $ and \b look at the
 * bytes around the bounds rather than treating them as the edges of the text. */
typedef struct {
    const uint8_t *hay;
    size_t len, start, end;
    bool anchored;              /* the match must begin at `start` */
    bool earliest;              /* stop as soon as a match is known to exist */
    uint32_t only_pattern;      /* with anchored: 1 + the one pattern of a set to look for; 0: any */
} rx_input;

typedef struct {
    rx_input in;
    size_t   last_end;          /* RX_NONE before the first match */
    uint64_t ahead;             /* for rx_next alone; 0 before the first match */
} rx_iter;

typedef struct {
    rx_iter  it;
    size_t   last;              /* where the next piece begins */
    size_t   limit;             /* pieces still allowed */
} rx_split;

/* A regex compiled on first use, for static variables:
 *     static rx_lazy date = RX_LAZY("\\d{4}-\\d{2}");
 *     const rx_regex *re = rx_lazy_get(&date); */
typedef struct { const char *pattern; uint32_t flags; void *re; } rx_lazy;
#define RX_LAZY(pattern) {(pattern), 0, NULL}
#define RX_LAZY_FLAGS(pattern, flags) {(pattern), (flags), NULL}

typedef struct { char *ptr; size_t len, cap; } rx_buf;      /* free(ptr) when done */

/* opt and err may be NULL. On failure *out is NULL. */
rx_status rx_compile(const char *pattern, size_t len, const rx_options *opt, rx_regex **out, rx_error *err);
rx_status rx_compile_set(const rx_str *patterns, size_t n, const rx_options *opt, rx_regex **out, rx_error *err);
void rx_free(rx_regex *re);
const char *rx_strerror(rx_status code);

/* How it will be searched for, for the curious. */
typedef struct {
    const char *strategy;       /* "core", "literal", "reverse anchored", "reverse suffix" or "reverse inner" */
    const char *prefilter;      /* its kind; "none" */
    bool   accelerated;         /* likely to be much faster than looking at every byte */
    size_t memory;              /* bytes, without caches */
    bool   full_dfa;            /* small enough to have been worked out beforehand */
    const char *batch;          /* what makes rx_next_batch fast: "run", "word", "between", "fixed", "pair", "words", "phrase" or "chain"; "none" */
    bool   splits;              /* rx_team_find can use several threads: no match is empty, and it has such a shape or matches have a limited length */
} rx_info;
rx_info rx_describe(const rx_regex *re);
/* The options it was compiled with, the defaults filled in; compiling with these gives the same. The flags
 * also say which engines this build does not have. */
rx_options rx_get_options(const rx_regex *re);

/* Messages about what is decided when compiling (RX_LOG_DEBUG), and also what is done when searching
 * (RX_LOG_TRACE). For the whole process, so set it before other threads use the library; fn can then be
 * called from any of them. NULL, or RX_LOG_OFF: no more messages. False: this build has none, see
 * RX_WITH_LOGGING in rx_config.h. */
typedef enum { RX_LOG_OFF, RX_LOG_DEBUG, RX_LOG_TRACE } rx_log_level;
typedef void (*rx_logger)(void *user, rx_log_level level, const char *message);
bool rx_set_logger(rx_logger fn, void *user, rx_log_level level);

rx_cache *rx_cache_new(const rx_regex *re);     /* NULL when out of memory */
void rx_cache_free(rx_cache *c);
/* Makes it a cache for another regex, or an empty one for the same, using its memory again where that is
 * enough. False: out of memory; then it is only good for another rx_cache_reset, or rx_cache_free. */
bool rx_cache_reset(rx_cache *c, const rx_regex *re);
size_t rx_cache_memory(const rx_regex *re, const rx_cache *c);

/* A pool lends out things that are costly to make, to any number of threads. It makes one when it has
 * none left, and keeps at most `keep` (0: 64) of those that come back; the others are dropped. */
typedef struct rx_pool rx_pool;
rx_pool *rx_pool_new(void *(*make)(void *user), void (*drop)(void *item), void *user, size_t keep);  /* NULL: out of memory */
void rx_pool_free(rx_pool *p);                  /* everything must have come back */
void *rx_pool_get(rx_pool *p);                  /* NULL if make returns that */
void rx_pool_put(rx_pool *p, void *item);
/* One of rx_cache for a regex, for when there is no good place to keep one per thread. */
rx_pool *rx_cache_pool(const rx_regex *re, size_t keep);

/* What *slot points to, made on first use. Safe to call from several threads at once: all get the same.
 * NULL, and another try the next time, if make returns that. */
void *rx_once(void **slot, void *(*make)(void *user), void (*drop)(void *item), void *user);

/* Safe to call from several threads at once. NULL if the pattern is invalid or memory runs out. */
const rx_regex *rx_lazy_get(rx_lazy *lazy);

size_t rx_pattern_count(const rx_regex *re);
rx_str rx_pattern(const rx_regex *re, size_t pattern);                      /* as it was given to compile */
size_t rx_group_count(const rx_regex *re, size_t pattern);                  /* counts group 0 */
size_t rx_static_group_count(const rx_regex *re);       /* how many take part in every match; RX_NONE: it varies */
rx_str rx_group_name(const rx_regex *re, size_t pattern, size_t group);     /* ptr NULL: unnamed */
size_t rx_group_index(const rx_regex *re, size_t pattern, const char *name, size_t len);  /* or RX_NONE */

rx_input rx_input_of(const void *hay, size_t len);
bool rx_is_match(const rx_regex *re, rx_cache *c, const void *hay, size_t len);
/* Where the search first knew there is a match: at or before the end rx_find would report. As cheap
 * as rx_is_match, but the exact offset may depend on the engine. */
bool rx_shortest_match(const rx_regex *re, rx_cache *c, const rx_input *in, size_t *end);
bool rx_find(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m);
/* Only where the match ends, which saves finding out where it starts. */
bool rx_find_half(const rx_regex *re, rx_cache *c, const rx_input *in, rx_half *h);
/* Fills groups[0..n]; groups past the pattern's own count are set to RX_NONE. */
bool rx_captures(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m, rx_span *groups, size_t n);
/* For sets: matched[i] = 1 for every pattern that matches anywhere. Compile with RX_MATCH_ALL,
 * otherwise a match of one pattern hides those of lower priority. Returns how many matched. */
size_t rx_which(const rx_regex *re, rx_cache *c, const rx_input *in, uint8_t *matched);

/* Going through all matches. The text must stay as it is until the last one, as for some patterns the next ones have been found
 * already when one is returned. To go on elsewhere, set in.start; another iterator, regex or cache can be used in between. */
rx_iter rx_iter_of(const void *hay, size_t len);
bool rx_next(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m);
bool rx_next_half(const rx_regex *re, rx_cache *c, rx_iter *it, rx_half *h);
bool rx_next_captures(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, rx_span *groups, size_t n);

/* The same matches as from calling rx_next again and again, up to cap of them at once. For many patterns of simple shapes
 * this is the fastest way, though rx_next does the same inside; rx_describe() tells which. The two can be mixed. With groups, it also has those of each match: n
 * for the first, then n for the second and so on; so there have to be cap * n. NULL: without.
 * Returns how many matches; 0 if there are no more. Fewer than cap does not mean that: go on until it is 0. What is in m and groups past
 * those is undefined. 256 is a good cap; one below 64 costs speed. */
size_t rx_next_batch(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, size_t cap, rx_span *groups, size_t n);

/* All matches of one large text, by several threads: the same ones as from rx_next. That is for the patterns whose rx_describe() says so
 * (splits), and for texts of 64 KB or more; others are searched by the calling thread alone.
 * threads: with the calling one; 0: as many as there are processors. NULL: out of memory. The regex must outlive the team. The threads
 * sleep between searches, so keep a team rather than make one for each text. One search at a time. */
typedef struct rx_team rx_team;
rx_team *rx_team_new(const rx_regex *re, size_t threads);
void rx_team_free(rx_team *t);
size_t rx_team_threads(const rx_team *t);       /* how many there are: 1 if the pattern does not split */
/* Receives n > 0 matches that follow each other, the first of which is number `first` of the whole text, from 0. It is called BY SEVERAL
 * THREADS AT ONCE, in any order. m is only valid during the call. It must return, and not use the team. */
typedef void rx_team_fn(void *user, size_t first, const rx_match *m, size_t n);
/* fn may be NULL. Returns how many matches there are, when all calls of fn are over. It cannot fail: without memory it is slower. */
size_t rx_team_find(rx_team *t, const void *hay, size_t len, rx_team_fn *fn, void *user);

/* The parts of the text between matches. n pieces at most, the last being all that is left; n = 0
 * gives none. Matches at the edges or next to each other give empty pieces. */
rx_split rx_split_of(const void *hay, size_t len);
rx_split rx_splitn_of(const void *hay, size_t len, size_t n);
bool rx_next_piece(const rx_regex *re, rx_cache *c, rx_split *s, rx_span *piece);

/* Appends text to out with a \ before everything that is special in a pattern, so that it matches
 * itself. Not enough under RX_EXTENDED, which also ignores spaces. False: out of memory. */
bool rx_escape(const char *text, size_t len, rx_buf *out);
bool rx_buf_put(rx_buf *b, const void *bytes, size_t n);
/* Appends a byte, or bytes in quotes, for people to read, in the way of Rust's Debug: invalid UTF-8 is escaped,
 * and so are characters that cannot be seen or that combine with the one before. Builds without the tables
 * to tell (RX_WITH_UNICODE_GENCAT and _BOOL) escape all that is not ASCII. False: out of memory. */
bool rx_show_byte(uint8_t byte, rx_buf *out);
bool rx_show_bytes(const void *bytes, size_t len, rx_buf *out);
/* Appends a message for people, which shows the pattern and points at the problem. */
bool rx_error_print(const rx_error *err, const char *pattern, size_t len, rx_buf *out);

/* Appends to out (zero-initialize it) with up to `limit` matches replaced, 0 meaning all. With
 * `expand`, $1, $name, ${name} and $$ in the replacement are interpreted. False: out of memory. */
bool rx_replace(const rx_regex *re, rx_cache *c, const void *hay, size_t len, size_t limit,
                const char *with, size_t with_len, bool expand, rx_buf *out);

/* Appends the replacement for one match: what rx_replace does with $1 and the like. groups must hold
 * all groups of the pattern that matched. */
bool rx_expand(const rx_regex *re, const void *hay, const rx_match *m, const rx_span *groups,
               const char *with, size_t with_len, rx_buf *out);

/* The interpretation of $ by itself. index: the group that a name stands for, RX_NONE if there is no such;
 * put: appends what a group matched, if anything. $1 and the like do not go through index. */
bool rx_interpolate(const char *with, size_t with_len, size_t (*index)(void *user, const char *name, size_t len),
                    bool (*put)(void *user, size_t group, rx_buf *out), void *user, rx_buf *out);

/* The same as rx_replace, with the replacement written by a function, which appends it to out. groups holds all n
 * groups of the match. Returning false stops, and makes rx_replace_with return false. */
typedef bool (*rx_replacer)(void *user, const uint8_t *hay, const rx_match *m, const rx_span *groups, size_t n, rx_buf *out);
bool rx_replace_with(const rx_regex *re, rx_cache *c, const void *hay, size_t len, size_t limit,
                     rx_replacer fn, void *user, rx_buf *out);

#endif
