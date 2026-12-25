/* rx_syntax: patterns as data. The counterpart of upstream's regex-syntax crate.
 *
 * A pattern can be had as an AST, which mirrors the text (rx_ast), or as an HIR, which says what it
 * means (rx_hir): flags applied, classes resolved, literals joined. HIRs can also be built by hand,
 * printed back to a pattern, mined for literals, and compiled (rx_compile_hir, rx_nfa_from_hir). */
#ifndef RX_SYNTAX_H
#define RX_SYNTAX_H

#include "rx.h"

typedef struct { uint32_t lo, hi; } rx_range;           /* inclusive */

/* ---- HIR ------------------------------------------------------------------------------------ */

typedef enum { RX_H_EMPTY, RX_H_LIT, RX_H_CLASS, RX_H_LOOK, RX_H_REP, RX_H_CAP, RX_H_CAT, RX_H_ALT } rx_hkind;

typedef enum {
    RX_L_START, RX_L_END, RX_L_START_LF, RX_L_END_LF, RX_L_START_CRLF, RX_L_END_CRLF,
    /* the ASCII forms, then the Unicode forms in the same order */
    RX_L_WORD_A, RX_L_NWORD_A, RX_L_WSTART_A, RX_L_WEND_A, RX_L_WSTART_HALF_A, RX_L_WEND_HALF_A,
    RX_L_WORD_U, RX_L_NWORD_U, RX_L_WSTART_U, RX_L_WEND_U, RX_L_WSTART_HALF_U, RX_L_WEND_HALF_U,
    RX_L_COUNT
} rx_look;

/* Sets of assertions are bits, 1 << rx_look; these are all of a kind. */
#define RX_LOOKS_LF     (3u << RX_L_START_LF)
#define RX_LOOKS_CRLF   (3u << RX_L_START_CRLF)
#define RX_LOOKS_LINE   (RX_LOOKS_LF | RX_LOOKS_CRLF)
#define RX_LOOKS_ANCHOR (3u << RX_L_START | RX_LOOKS_LINE)
#define RX_LOOKS_WORD_ASCII   (0x3Fu << RX_L_WORD_A)
#define RX_LOOKS_WORD_UNICODE (0x3Fu << RX_L_WORD_U)
#define RX_LOOKS_WORD   (RX_LOOKS_WORD_ASCII | RX_LOOKS_WORD_UNICODE)
#define RX_LOOKS_ALL    ((1u << RX_L_COUNT) - 1)

rx_look rx_look_reversed(rx_look look);                 /* what it is when text is read backwards */
uint32_t rx_look_char(rx_look look);                    /* a codepoint to show it by, as upstream has them */
/* Whether an assertion holds at an offset of a text; term: the line terminator. */
bool rx_look_matches(rx_look look, uint8_t term, const void *hay, size_t len, size_t at);
bool rx_looks_match(uint32_t looks, uint8_t term, const void *hay, size_t len, size_t at);     /* all of a set */

#define RX_INF UINT32_MAX

typedef struct rx_hir {
    uint8_t  kind;              /* rx_hkind */
    uint8_t  look;              /* RX_H_LOOK: rx_look */
    bool     greedy;
    bool     unicode;           /* RX_H_CLASS: ranges are codepoints, not bytes */
    uint32_t min, max;          /* RX_H_REP counts, max RX_INF: unbounded. RX_H_CAP: min is the group */
    uint32_t minlen, maxlen;    /* of a match, in bytes; saturating. maxlen RX_INF: no bound;
                                 * minlen RX_INF: never matches */
    uint32_t n;                 /* bytes, ranges or subs */
    rx_str   name;              /* RX_H_CAP; ptr NULL: unnamed */
    union {
        const uint8_t *bytes;   /* RX_H_LIT */
        const rx_range *ranges; /* RX_H_CLASS, sorted; none: matches nothing */
        struct rx_hir *sub;     /* RX_H_REP, RX_H_CAP */
        struct rx_hir **subs;   /* RX_H_CAT, RX_H_ALT */
    } u;
} rx_hir;

typedef struct {
    uint32_t looks;             /* anywhere */
    uint32_t looks_prefix, looks_suffix;            /* checked at the start, end of every match */
    uint32_t looks_prefix_any, looks_suffix_any;    /* of some match */
    uint32_t groups;            /* explicit ones */
    uint32_t static_groups;     /* how many take part in every match; RX_INF: it varies */
    bool     utf8;              /* never matches invalid UTF-8 */
    bool     literal;           /* is one literal */
    bool     literal_alt;       /* is an alternation of literals, or one literal */
} rx_hir_props;

/* ---- AST ------------------------------------------------------------------------------------ */

typedef enum {
    RX_A_EMPTY, RX_A_FLAGS, RX_A_LITERAL, RX_A_DOT, RX_A_LOOK, RX_A_PERL, RX_A_UNICODE, RX_A_CLASS,
    RX_A_REP, RX_A_GROUP, RX_A_ALT, RX_A_CAT,
    /* inside RX_A_CLASS only */
    RX_A_RANGE, RX_A_ASCII, RX_A_UNION, RX_A_OP
} rx_akind;

enum {                          /* how a literal was written */
    RX_LIT_VERBATIM, RX_LIT_META, RX_LIT_SUPERFLUOUS, RX_LIT_OCTAL, RX_LIT_SPECIAL,
    RX_LIT_X2, RX_LIT_U4, RX_LIT_U8,                /* \x7F \u007F \U0000007F */
    RX_LIT_X, RX_LIT_U, RX_LIT_UL                   /* \x{7F} \u{7F} \U{7F} */
};

typedef struct rx_ast {
    uint8_t  kind;              /* rx_akind */
    uint8_t  form;              /* LITERAL: RX_LIT_*. UNICODE: 0 for \pL, 'n' for \p{name}, else the operator
                                 * = : or !. GROUP: 'P' for (?P<. REP: ? * + or {, or ,
                                 * for {n,m}, which can be {n,n} */
    bool     negated;           /* CLASS PERL ASCII UNICODE */
    bool     greedy;            /* REP: no ? after it */
    uint32_t c;                 /* LITERAL: codepoint. PERL: d s w. OP: & - ~. LOOK: ^ $ A z b B < >, and
                                 * s e S E for \b{start} {end} {start-half} {end-half} */
    uint32_t min, max;          /* REP; max RX_INF: unbounded */
    uint32_t group;             /* GROUP: 0 if it does not capture */
    rx_span  span;              /* in the pattern */
    rx_str   name, value;       /* GROUP ASCII UNICODE names; FLAGS and non-capturing GROUP: value is the flags */
    uint32_t n;
    struct rx_ast **subs;       /* CLASS REP GROUP: one. RANGE OP: two */
} rx_ast;

/* ---- parsing -------------------------------------------------------------------------------- */

/* Owns the trees that came out of it, or were built in it. */
typedef struct rx_syntax rx_syntax;

rx_status rx_syntax_parse(const char *pattern, size_t len, const rx_options *opt, rx_syntax **out, rx_error *err);
/* Several patterns into one rx_syntax. */
rx_status rx_syntax_parse_many(const rx_str *patterns, size_t n, const rx_options *opt, rx_syntax **out, rx_error *err);
/* Only the grammar is checked: \p{NoSuchThing} is fine here. */
rx_status rx_syntax_parse_ast(const char *pattern, size_t len, const rx_options *opt, rx_syntax **out, rx_error *err);
rx_syntax *rx_syntax_new(void);                         /* to build in; NULL when out of memory */
void rx_syntax_free(rx_syntax *s);

/* The HIR of an AST, which may have been built or changed by hand. Errors are located in the text that
 * rx_ast_print gives for it. */
rx_status rx_syntax_translate(const rx_ast *ast, const rx_options *opt, rx_syntax **out, rx_error *err);

const rx_hir *rx_syntax_hir(const rx_syntax *s);        /* NULL unless from rx_syntax_parse or _translate */
const rx_hir *const *rx_syntax_hirs(const rx_syntax *s, size_t *n);     /* of all patterns */
const rx_ast *rx_syntax_ast(const rx_syntax *s);        /* NULL unless from rx_syntax_parse_ast */
/* Comments of an AST parsed with RX_EXTENDED: the spans from # to the end of the line. */
const rx_span *rx_syntax_comments(const rx_syntax *s, size_t *n);

/* These append to out. False: out of memory. An HIR printed is a pattern with the same meaning, to
 * be read with no flags but RX_BYTES. */
bool rx_ast_print(const rx_ast *ast, rx_buf *out);
bool rx_hir_print(const rx_hir *hir, rx_buf *out);

rx_hir_props rx_hir_properties(const rx_hir *hir);
rx_hir_props rx_hir_props_union(const rx_hir_props *v, size_t n);       /* of a set of patterns */
size_t rx_hir_memory(const rx_hir *hir);                /* bytes the tree takes */

/* Walks a tree without recursion, however deep it is. pre and post are called for every node, before and
 * after its subs, and between before sub i > 0 of a concatenation, alternation or class operation. Any
 * may be NULL. Returning false stops the walk and makes it return false; so does running out of memory. */
typedef struct {
    bool (*pre)(void *user, const rx_ast *a);
    bool (*between)(void *user, const rx_ast *a, uint32_t i);
    bool (*post)(void *user, const rx_ast *a);
} rx_ast_visitor;
typedef struct {
    bool (*pre)(void *user, const rx_hir *h);
    bool (*between)(void *user, const rx_hir *h, uint32_t i);
    bool (*post)(void *user, const rx_hir *h);
} rx_hir_visitor;
bool rx_ast_visit(const rx_ast *ast, const rx_ast_visitor *v, void *user);
bool rx_hir_visit(const rx_hir *hir, const rx_hir_visitor *v, void *user);
/* Line and column, from 1, of an offset into a pattern; columns count codepoints. */
void rx_line_column(const char *pattern, size_t len, size_t offset, size_t *line, size_t *column);

/* Constructors. They simplify as they go (a|b is [ab]), so the result may be of another kind. NULL
 * when out of memory, for invalid arguments, or if a sub is NULL: only the last needs checking.
 * Subs must belong to the same rx_syntax. Inputs are copied. */
rx_hir *rx_hir_empty(rx_syntax *s);
rx_hir *rx_hir_fail(rx_syntax *s);                      /* matches nothing */
rx_hir *rx_hir_literal(rx_syntax *s, const void *bytes, size_t n);
rx_hir *rx_hir_class(rx_syntax *s, const rx_range *ranges, size_t n, bool unicode);
rx_hir *rx_hir_assert(rx_syntax *s, rx_look look);
/* Any codepoint, or byte, but those in except: "" for (?s:.), "\n" for ".", "\r\n" for (?R:.). */
rx_hir *rx_hir_dot(rx_syntax *s, bool unicode, const char *except);
rx_hir *rx_hir_repeat(rx_syntax *s, rx_hir *sub, uint32_t min, uint32_t max, bool greedy);
rx_hir *rx_hir_group(rx_syntax *s, rx_hir *sub, uint32_t group, const char *name, size_t len);   /* group >= 1 */
rx_hir *rx_hir_concat(rx_syntax *s, rx_hir *const *subs, size_t n);
rx_hir *rx_hir_alternate(rx_syntax *s, rx_hir *const *subs, size_t n);

/* Compiles HIRs in place of patterns. Of opt, the syntax flags have no effect; RX_BYTES still says
 * whether an empty match may split a codepoint. rx_pattern gives empty strings. */
rx_status rx_compile_hir(const rx_hir *const *hirs, size_t n, const rx_options *opt, rx_regex **out, rx_error *err);

/* ---- literals ------------------------------------------------------------------------------- */

typedef struct { const uint8_t *ptr; size_t len; bool exact; } rx_literal;  /* exact: is a whole match */

/* Literals in order of preference, such that every match starts (or ends) with one of them. Not
 * finite: there is no such list, or it would be too long. */
typedef struct { rx_literal *v; size_t n, cap; bool finite; } rx_seq;

typedef struct { bool suffix; size_t max_class, max_repeat, max_len, max_total; } rx_extract;  /* 0: 10 10 100 250 */

rx_seq *rx_seq_new(void);                               /* finite and empty; NULL when out of memory */
rx_seq *rx_seq_extract(const rx_hir *hir, const rx_extract *opt);   /* opt may be NULL. NULL: out of memory */
void rx_seq_free(rx_seq *s);
/* The ones that return bool are false when out of memory, leaving s unspecified but safe to free. */
bool rx_seq_push(rx_seq *s, const void *bytes, size_t n, bool exact);
bool rx_seq_cross(rx_seq *s, const rx_seq *with, bool reverse);     /* reverse: `with` goes in front */
bool rx_seq_union(rx_seq *s, const rx_seq *with);
void rx_seq_make_infinite(rx_seq *s);
void rx_seq_make_inexact(rx_seq *s);
bool rx_seq_reverse(rx_seq *s);                         /* the bytes of each literal */
bool rx_seq_is_exact(const rx_seq *s);                  /* finite, and all literals are */
size_t rx_seq_min_len(const rx_seq *s);                 /* of its literals; RX_NONE: none, or not finite */
size_t rx_seq_max_len(const rx_seq *s);
size_t rx_seq_union_len(const rx_seq *a, const rx_seq *b);  /* at most how many that gives; RX_NONE: not finite */
size_t rx_seq_cross_len(const rx_seq *a, const rx_seq *b);
void rx_seq_dedup(rx_seq *s);                           /* neighbours only, as order matters */
void rx_seq_sort(rx_seq *s);
void rx_seq_minimize(rx_seq *s, bool keep_exact);       /* drops what an earlier literal is a prefix of */
void rx_seq_keep(rx_seq *s, size_t n, bool last);       /* cuts literals to their first or last n bytes */
rx_str rx_seq_common(const rx_seq *s, bool suffix);     /* longest common prefix; ptr NULL: none defined */
void rx_seq_optimize(rx_seq *s, bool suffix);           /* turns s into something worth searching for */
uint8_t rx_byte_rank(uint8_t b);                        /* how common a byte is; 255: the most */

/* ---- Unicode -------------------------------------------------------------------------------- */

typedef struct { rx_range *v; size_t n; } rx_ranges;    /* free(v) when done */

/* \p{name} or, with value, \p{name=value}: RX_OK, RX_E_PROPERTY_..._NOT_FOUND or RX_E_NOMEM. "\\d", "\\s" and
 * "\\w" give the Perl classes, or RX_E_PERL_UNAVAILABLE. */
rx_status rx_unicode_class(const char *name, const char *value, rx_ranges *out);

/* op: '|' '&' '-' '~' of a and b; '!' a negated; 'i' a and its case variants; '=' only sorted and
 * merged. bytes: ranges are of bytes, and case is ASCII's. The inputs need no particular order. */
rx_status rx_class_op(char op, const rx_range *a, size_t na, const rx_range *b, size_t nb, bool bytes, rx_ranges *out);

bool rx_is_word_char(uint32_t cp);                      /* only ASCII, in a build without that table */
bool rx_is_meta(uint32_t cp);                           /* needs a \ to stand for itself */
bool rx_is_escapable(uint32_t cp);                      /* may have a \ and still stand for itself */

/* The encodings of a range of codepoints, as products of byte ranges:
 *     rx_utf8_ranges u = rx_utf8_ranges_of(0x80, 0xFFFF);
 *     while ((n = rx_utf8_next(&u, bytes))) ...           bytes[0..n], 1 <= n <= 4 */
typedef struct { rx_range v[16]; size_t n; } rx_utf8_ranges;
typedef struct { uint8_t lo, hi; } rx_byte_range;
rx_utf8_ranges rx_utf8_ranges_of(uint32_t lo, uint32_t hi);
size_t rx_utf8_next(rx_utf8_ranges *u, rx_byte_range out[4]);
bool rx_utf8_matches(const rx_byte_range *seq, size_t n, const void *bytes, size_t len);    /* at the start of bytes */

#endif
