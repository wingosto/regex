/* What has to hold in every build, whatever rx_config.h leaves out, and that what is left out says so. Also the tests
 * of options read back, caches and engines used again, RX_SHRINK, escaping for people and messages. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include "rx_int.h"
#include "rx_automata.h"

#if !RX_WITH_STD
void rx_port_free(void *p);
#define free rx_port_free
#endif

static int run, bad;
#define CHECK(x) do { run++; if (!(x)) { bad++; printf("FAIL features.c:%d: %s\n", __LINE__, #x); } } while (0)

static rx_regex *make(const char *p, uint32_t flags)
{
    rx_regex *re;
    CHECK(!rx_compile(p, strlen(p), &(rx_options){.flags = flags}, &re, NULL));
    return re;
}

/* ---- what is there and what is not ---------------------------------------------------------- */

/* there: whether this build can compile it; if not, code is what it says. */
static void needs(int line, bool there, const char *p, rx_status code, const char *hay)
{
    rx_regex *re;
    const rx_status e = rx_compile(p, strlen(p), NULL, &re, NULL);
    run++;
    bool ok = e == (there ? RX_OK : code);
    if (ok && there) {
        rx_cache *c = rx_cache_new(re);
        ok = rx_is_match(re, c, hay, strlen(hay));
        rx_cache_free(c);
    }
    rx_free(re);
    if (!ok) { bad++; printf("FAIL features.c:%d: %s: %s\n", line, p, rx_strerror(e)); }
}
#define NEEDS(there, p, code, hay) needs(__LINE__, there, p, code, hay)

static void unicode(void)
{
    const bool age = RX_WITH_UNICODE_AGE, boolean = RX_WITH_UNICODE_BOOL, fold = RX_WITH_UNICODE_CASE, gencat = RX_WITH_UNICODE_GENCAT,
               perl = RX_WITH_UNICODE_PERL, script = RX_WITH_UNICODE_SCRIPT, segment = RX_WITH_UNICODE_SEGMENT, word = RX_WITH_UNICODE_WORD_BOUNDARY;
    const rx_status none = RX_E_PROPERTY_NOT_FOUND;
    NEEDS(age, "\\p{age=6.0}", none, "a");
    NEEDS(boolean, "\\p{Alphabetic}+$", none, "\xCE\xB2");
    NEEDS(gencat, "\\pL\\p{Nd}", none, "x\xCE\xB2""7");
    NEEDS(gencat, "\\p{gc=Lu}", none, "\xCE\x94");
    NEEDS(gencat, "\\p{any}", none, "a");
    NEEDS(script, "\\p{Greek}", none, "\xCE\xB2");
    NEEDS(script, "\\p{scx=Greek}", none, "\xCE\xB2");
    NEEDS(segment, "\\p{wb=Numeric}", none, "5");
    NEEDS(segment, "\\p{gcb=CR}", none, "\r");
    NEEDS(segment, "\\p{sb=Lower}", none, "a");
    NEEDS(perl, "^\\w+$", RX_E_PERL_UNAVAILABLE, "\xCE\xB2_1");
    NEEDS(perl || gencat, "^\\d$", RX_E_PERL_UNAVAILABLE, "\xD9\xA3");
    NEEDS(perl || boolean, "^[\\s]$", RX_E_PERL_UNAVAILABLE, "\xE2\x80\x83");
    NEEDS(fold, "(?i)\xCE\xB2", RX_E_CASE_UNAVAILABLE, "\xCE\x92");
    NEEDS(fold, "(?i)[a-k]", RX_E_CASE_UNAVAILABLE, "\xE2\x84\xAA");
    NEEDS(word, "\\bab", RX_E_WORD_UNAVAILABLE, ".ab");
    NEEDS(word, "a\\b{end}", RX_E_WORD_UNAVAILABLE, "a");
    /* these never need a table */
    NEEDS(true, "(?-u:\\w+\\s\\d\\b)", RX_OK, "ab 1");
    NEEDS(true, "(?i-u)hello", RX_OK, "HeLLo");
    NEEDS(true, "[\xCE\xB1-\xCF\x89]{2}.$", RX_OK, "\xCE\xB1\xCE\xB2\xE2\x98\x83");
    NEEDS(true, "(?x) a \xE2\x80\x83 b # c", RX_OK, "ab");
    NEEDS(true, "(?P<n_1>[[:alpha:]])", RX_OK, "a");
    /* where it says the problem is */
    rx_regex *re;
    rx_error err;
    if (!perl) CHECK(rx_compile("ab[\\w]", 6, NULL, &re, &err) == RX_E_PERL_UNAVAILABLE && err.start == 3 && err.end == 5);
    if (!fold) CHECK(rx_compile("1(?i)x", 6, NULL, &re, &err) == RX_E_CASE_UNAVAILABLE && err.start == 5 && err.end == 6);
    rx_ranges r;
    CHECK(rx_unicode_class("\\w", NULL, &r) == (perl ? RX_OK : RX_E_PERL_UNAVAILABLE)); free(r.v);
    CHECK(rx_unicode_class("Greek", NULL, &r) == (script ? RX_OK : RX_E_PROPERTY_NOT_FOUND)); free(r.v);
    CHECK(rx_class_op('i', &(rx_range){'a', 'a'}, 1, NULL, 0, false, &r) == (fold ? RX_OK : RX_E_CASE_UNAVAILABLE)); free(r.v);
    CHECK(!rx_class_op('i', &(rx_range){'a', 'a'}, 1, NULL, 0, true, &r) && r.n == 2); free(r.v);
    CHECK(rx_is_word_char('a') && rx_is_word_char('_') && !rx_is_word_char('-') && !rx_is_word_char('@') && rx_is_word_char(0x3B2) == (perl || word));
    rx_builder *b = rx_builder_new(NULL);
    rx_nfa *n;
    rx_builder_start_pattern(b);
    const uint32_t m = rx_builder_match(b), l = rx_builder_look(b, RX_L_WORD_U, m);
    rx_builder_finish_pattern(b, l);
    CHECK(rx_builder_build(b, l, l, &n) == (word ? RX_OK : RX_E_WORD_UNAVAILABLE));
    rx_nfa_free(n);
    rx_builder_free(b);
}

static bool has(uint32_t flags, uint32_t bit) { return (flags & bit) != 0; }

static void engines(void)
{
    static const struct { rx_vm_kind kind; bool there; } kinds[] = {{RX_VM_PIKE, true}, {RX_VM_BACKTRACK, RX_WITH_BACKTRACK}, {RX_VM_ONEPASS, RX_WITH_ONEPASS}};
    const rx_str p = {"(a+)(b)", 7};
    rx_nfa *n;
    CHECK(!rx_nfa_new(&p, 1, NULL, false, &n, NULL));
    for (size_t i = 0; i < 3; i++) {
        rx_vm *vm;
        rx_input in = rx_input_of("aab", 3);
        rx_match m;
        rx_span g[3];
        in.anchored = true;
        CHECK(rx_vm_new(n, kinds[i].kind, NULL, &vm) == (kinds[i].there ? RX_OK : RX_E_NOT_BUILT));
        if (vm) CHECK(rx_vm_search(vm, &in, &m, g, 3) == RX_MATCH && m.end == 3 && g[1].end == 2 && g[2].start == 2);
        rx_vm_free(vm);
    }
    rx_nfa_free(n);
    rx_regex *re = make("(a+)(b)", 0);
    const uint32_t f = rx_get_options(re).flags;
    CHECK(has(f, RX_NO_ONEPASS) == !RX_WITH_ONEPASS && has(f, RX_NO_BACKTRACK) == !RX_WITH_BACKTRACK && has(f, RX_NO_PREFILTER) == !RX_WITH_PREFILTER);
    CHECK(has(f, RX_NO_HYBRID) == (!RX_WITH_LAZY_DFA && RX_WITH_FULL_DFA) && has(f, RX_NO_DFA) == (!RX_WITH_LAZY_DFA && !RX_WITH_FULL_DFA));
    CHECK(rx_describe(re).full_dfa == (!RX_WITH_LAZY_DFA && RX_WITH_FULL_DFA));
    rx_free(re);
    re = make("[0-9]+foo", 0);
    CHECK(strcmp(rx_describe(re).strategy, "reverse suffix") ? !RX_WITH_PREFILTER || !RX_WITH_LAZY_DFA : RX_WITH_PREFILTER && RX_WITH_LAZY_DFA);
    rx_free(re);
#if RX_WITH_FULL_DFA
    rx_table *t, *r;
    CHECK(!rx_table_pair(&(rx_str){"a[^x]*b", 7}, 1, NULL, NULL, &t, &r, NULL));
    rx_match m;
    rx_input in = rx_input_of("..a...................................b...", 42);
    CHECK(rx_table_find(t, r, &in, &m) == RX_MATCH && m.start == 2 && m.end == 39);
    rx_table_free(t);
    rx_table_free(r);
#endif
}

/* Every way to search, against the Pike VM. */
static void same_answers(void)
{
    static const char *const pats[] = {"[a-z]+foo", "(\\d+)-(\\d+)$", "foo|bar|quux", "(?i-u)foo", "(a|ab)(c|bcd)(d*)", "[^a]*?b", "x*", "(?m)^[a-z ]+$", "[0-9]+foo[0-9]+", "(?-u:\\b\\w{3}\\b)", "(?:)", "a.c"};
    static const char hay[] = "foo xfoo 12-34\nbarfoo quux abcd 12foo34 aaab a\xE2\x98\x83""c  xx FOO\n99-100";
    static const uint32_t flags[] = {RX_PIKE_ONLY, 0, RX_NO_PREFILTER, RX_NO_DFA, RX_FULL_DFA, RX_NO_HYBRID, RX_NO_ONEPASS, RX_SHRINK};
    for (size_t i = 0; i < sizeof pats / sizeof *pats; i++) {
        size_t want[100], n = 0;
        char p[80];
        snprintf(p, sizeof p, "%s%s", RX_WITH_UNICODE_PERL ? "" : "(?-u)", pats[i]);          /* for the \d in one of them */
        for (size_t k = 0; k < sizeof flags / sizeof *flags; k++) {
            rx_regex *re;
            rx_cache *c;
            rx_match m;
            rx_span g[4];
            size_t at = 0;
            bool same = true;
            CHECK(!rx_compile(p, strlen(p), &(rx_options){.flags = flags[k] | RX_BYTES}, &re, NULL));
            if (!re) continue;
            c = rx_cache_new(re);
            for (rx_iter it = rx_iter_of(hay, sizeof hay - 1); rx_next_captures(re, c, &it, &m, g, 4) && at + 5 < 100;) {
                const size_t row[5] = {m.start, m.end, g[1].start, g[2].end, g[3].end};
                if (!k) memcpy(want + at, row, sizeof row); else same = same && at < n && !memcmp(want + at, row, sizeof row);
                at += 5;
            }
            if (!k) n = at;
            CHECK(same && at == n);
            rx_cache_free(c);
            rx_free(re);
        }
    }
}

/* ---- options read back ---------------------------------------------------------------------- */

static void options(void)
{
    rx_regex *re = make("a", RX_BYTES), *again;
    rx_options o = rx_get_options(re);
    CHECK((o.flags & 0xFFFF) == RX_BYTES && o.nest_limit == 250 && o.size_limit == 10 << 20 && o.dfa_cache == 2 << 20 && o.onepass_limit == 1 << 20);
    CHECK(o.full_dfa_limit == 40 << 10 && o.full_dfa_states == 30 && o.captures == RX_CAPS_ALL && o.line_terminator == '\n' && !o.has_line_terminator && !o.prefilter);
    rx_free(re);
    const rx_options given = {.flags = RX_ICASE | RX_NO_UNICODE | RX_BYTES | RX_SHRINK, .nest_limit = 7, .size_limit = 12345, .dfa_cache = 9999, .onepass_limit = 777, .full_dfa_limit = 5,
                              .full_dfa_states = 6, .captures = RX_CAPS_NONE, .line_terminator = ';', .has_line_terminator = true};
    CHECK(!rx_compile("(a)", 3, &given, &re, NULL));
    o = rx_get_options(re);
    CHECK((o.flags & given.flags) == given.flags && o.nest_limit == 7 && o.size_limit == 12345 && o.dfa_cache == 9999 && o.onepass_limit == 777 && o.full_dfa_limit == 5
          && o.full_dfa_states == 6 && o.captures == RX_CAPS_IMPLICIT && o.line_terminator == ';' && o.has_line_terminator);
    CHECK(!rx_compile("(a)", 3, &o, &again, NULL) && rx_group_count(again, 0) == 1);
    const rx_options o2 = rx_get_options(again);
    CHECK(o2.flags == o.flags && o2.size_limit == o.size_limit && o2.captures == o.captures);
    rx_free(again);
    rx_free(re);
#if RX_WITH_PREFILTER
    rx_prefilter *pf = rx_prefilter_new(&(rx_str){"a", 1}, 1);
    CHECK(!rx_compile("a\\d*", 4, &(rx_options){.prefilter = pf, .flags = RX_NO_UNICODE}, &re, NULL) && rx_get_options(re).prefilter == pf);
    rx_free(re);
    rx_prefilter_free(pf);
#endif
}

/* ---- used again ----------------------------------------------------------------------------- */

static size_t all_matches(const rx_regex *re, rx_cache *c, const char *hay, size_t n)
{
    size_t h = 0;
    rx_match m;
    rx_span g[4];
    for (rx_iter it = rx_iter_of(hay, n); rx_next_captures(re, c, &it, &m, g, 4);) h = h * 1000003 + m.start * 31 + m.end * 7 + g[1].start * 5 + g[2].end + m.pattern;
    uint8_t w[16];                      /* one for each pattern of a set */
    if (rx_pattern_count(re) > sizeof w) { puts("all_matches: too many patterns"); exit(2); }
    const rx_input in = rx_input_of(hay, n);
    h = h * 31 + rx_which(re, c, &in, w);
    return h * 2 + rx_is_match(re, c, hay, n);
}

static void reuse(void)
{
    static const struct { const char *p; uint32_t flags; } v[] = {
        {"[0-9]+foo", 0}, {"foo", 0}, {"([0-9]+)-([0-9]+)", 0}, {"(a|ab)(c|bcd)", RX_NO_ONEPASS}, {"[a-z]{40,60}|[0-9a-f]{3,50}x", 0}, {"[0-9]+foo[0-9]+", 0},
        {"a|ab|b", RX_MATCH_ALL}, {"[0-9]x|zz", RX_MATCH_ALL | RX_NO_DFA}, {"\\x{3b1}[^a]*b", 0}, {"[a-z]+", RX_PIKE_ONLY}, {"[a-z]+$", 0}, {"x*", RX_FULL_DFA}, {"(?:(a)|b|c|d){1,60}", RX_NO_DFA}};
    enum { N = sizeof v / sizeof *v };
    static const char hay[] = "foo xfoo 12-34 abcd 12foo34 aaab \xCE\xB1  xxb deadbeefx FOO 99-100 acbcd";
    rx_regex *re[N];
    size_t want[N], most = 0;
    for (size_t i = 0; i < N; i++) {
        re[i] = make(v[i].p, v[i].flags);
        rx_cache *c = rx_cache_new(re[i]);
        want[i] = all_matches(re[i], c, hay, sizeof hay - 1);
        if (rx_cache_memory(re[i], c) > most) most = rx_cache_memory(re[i], c);
        rx_cache_free(c);
    }
    rx_cache *c = rx_cache_new(re[0]);
    for (size_t round = 0; round < 3; round++)
        for (size_t i = 0; i < N; i++)
            for (size_t j = 0; j < N; j++) {
                CHECK(rx_cache_reset(c, re[i]) && all_matches(re[i], c, hay, sizeof hay - 1) == want[i]);
                CHECK(rx_cache_reset(c, re[j]) && all_matches(re[j], c, hay, sizeof hay - 1) == want[j]);
            }
    CHECK(rx_cache_memory(re[N - 1], c) < 4 * most);
    /* memory is counted, kept for the same regex, and what the next one has no use for is let go */
    rx_regex *plain = make("a", RX_PIKE_ONLY), *walk = make("(a|ab)c", RX_NO_DFA | RX_NO_ONEPASS | RX_NO_PREFILTER), *set = make("a|ab", RX_MATCH_ALL);
    rx_cache *used = rx_cache_new(plain);
    const size_t small = rx_cache_memory(plain, used);
    CHECK(rx_cache_reset(used, plain) && rx_cache_memory(plain, used) == small && small > 100);
    CHECK(rx_cache_reset(used, set));
    const size_t big = rx_cache_memory(set, used);
    CHECK(rx_cache_reset(used, set) && rx_cache_memory(set, used) == big && (!RX_WITH_LAZY_DFA || big > small + 500));
    CHECK(rx_cache_reset(used, plain) && rx_cache_memory(plain, used) < small + 2000);
    CHECK(rx_cache_reset(used, walk) && (!RX_WITH_BACKTRACK || rx_cache_memory(walk, used) > small + 500));
    CHECK(rx_cache_reset(used, plain) && rx_cache_memory(plain, used) < small + 2000);
    rx_cache_free(used);
    rx_free(plain);
    rx_free(walk);
    rx_free(set);
    rx_cache_free(c);
    for (size_t i = 0; i < N; i++) rx_free(re[i]);

    /* the engines by themselves */
    const rx_str p[3] = {{"(a+)(b)", 7}, {"[a-z]{3,9}(x)?y(z{2,9})", 23}, {"b", 1}};
    rx_nfa *n[3];
    for (size_t i = 0; i < 3; i++) CHECK(!rx_nfa_new(&p[i], 1, NULL, false, &n[i], NULL));
    static const char *const hays[3] = {"aab", "abcxyzz", "b"};
    const rx_vm_kind kinds[] = {RX_VM_PIKE, RX_VM_BACKTRACK, RX_VM_ONEPASS};
    rx_vm *vm;
    CHECK(!rx_vm_new(n[0], RX_VM_PIKE, NULL, &vm));
    for (size_t i = 0; i < 300; i++) {
        const size_t k = i * 7 % 3, at = i * 5 % 11 % 3;
        if ((kinds[k] == RX_VM_BACKTRACK && !RX_WITH_BACKTRACK) || (kinds[k] == RX_VM_ONEPASS && !RX_WITH_ONEPASS)) continue;
        const rx_status e = rx_vm_reuse(vm, n[at], kinds[k], NULL);
        CHECK(e == (kinds[k] == RX_VM_ONEPASS && at == 1 ? RX_E_NOT_ONEPASS : RX_OK));
        if (e) continue;
        const size_t len = strlen(hays[at]);
        rx_input in = rx_input_of(hays[at], len);
        rx_match m;
        in.anchored = true;
        CHECK(rx_vm_search(vm, &in, &m, NULL, 0) == RX_MATCH && m.start == 0 && m.end == len);
        const rx_vm_options o = rx_vm_get_options(vm);
        CHECK(rx_vm_get_kind(vm) == kinds[k] && !o.all && !o.prefilter && o.limit == (k == 0 ? 0u : k == 1 ? 64u << 10 : 10u << 20));
        CHECK(!rx_vm_reuse(vm, n[at], kinds[k], &o) && rx_vm_search(vm, &in, &m, NULL, 0) == RX_MATCH && m.end == len);
    }
    rx_vm_free(vm);
#if RX_WITH_LAZY_DFA
    bool quit[256] = {false};
    quit['!'] = true;
    rx_hybrid *h = rx_hybrid_new(n[0], NULL);
    rx_hybrid_options o = rx_hybrid_get_options(h);
    CHECK(!o.all && o.cache == 2 << 20 && o.min_clears == 3 && o.min_bytes_per_state == 10 && !o.quit && !o.prefilter && !o.start_states && !o.strict);
    for (size_t i = 0; i < 60; i++) {
        const size_t at = i * 5 % 7 % 3, len = strlen(hays[at]);
        const rx_input in = rx_input_of(hays[at], len), stop = rx_input_of("!", 1);
        rx_half e;
        o = (rx_hybrid_options){.all = i & 1, .quit = i & 2 ? quit : NULL, .cache = i & 4 ? 1 : 0, .min_clears = 5};
        CHECK(rx_hybrid_reuse(h, n[at], &o) && rx_hybrid_find_end(h, &in, &e) == RX_MATCH && e.at == len);
        o = rx_hybrid_get_options(h);
        CHECK(o.all == (i & 1) && !o.quit == !(i & 2) && (!o.quit || (o.quit['!'] && !o.quit['a'])) && o.min_clears == 5);
        CHECK(rx_hybrid_reuse(h, n[at], &o) && rx_hybrid_find_end(h, &in, &e) == RX_MATCH && e.at == len);
        CHECK(rx_hybrid_find_end(h, &stop, &e) == (i & 2 ? RX_GAVE_UP : RX_NOMATCH));
    }
    CHECK(!rx_hybrid_reuse(h, n[1], &(rx_hybrid_options){.cache = 1, .strict = true}) && rx_hybrid_reuse(h, n[1], NULL));
    rx_hybrid_free(h);
#endif
    for (size_t i = 0; i < 3; i++) rx_nfa_free(n[i]);
}

/* ---- RX_SHRINK ------------------------------------------------------------------------------ */

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }

#if RX_WITH_FULL_DFA
/* Where the reversed class says a codepoint at the end of the text starts; RX_NONE: it does not match. */
static size_t start_of(const rx_table *t, uint32_t cp)
{
    uint8_t s[5] = {'.'};
    size_t n = 1;
    if (cp < 0x80) s[n++] = (uint8_t)cp;
    else if (cp < 0x800) { s[n++] = (uint8_t)(0xC0 | cp >> 6); s[n++] = (uint8_t)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { s[n++] = (uint8_t)(0xE0 | cp >> 12); s[n++] = (uint8_t)(0x80 | (cp >> 6 & 63)); s[n++] = (uint8_t)(0x80 | (cp & 63)); }
    else { s[n++] = (uint8_t)(0xF0 | cp >> 18); s[n++] = (uint8_t)(0x80 | (cp >> 12 & 63)); s[n++] = (uint8_t)(0x80 | (cp >> 6 & 63)); s[n++] = (uint8_t)(0x80 | (cp & 63)); }
    rx_input in = rx_input_of(s, n);
    rx_half h;
    in.anchored = true;
    return rx_table_find_start(t, &in, &h) == RX_MATCH ? h.at : RX_NONE;
}
#endif

static void shrink(void)
{
    static const char *const big[] = {"\\w", "\\W", "\\pL", "[^\\pL\\pN]", "\\p{Greek}", "."};
    const bool there[] = {RX_WITH_UNICODE_PERL, RX_WITH_UNICODE_PERL, RX_WITH_UNICODE_GENCAT, RX_WITH_UNICODE_GENCAT, RX_WITH_UNICODE_SCRIPT, true};
    for (size_t i = 0; i < 6 + 40; i++) {
        rx_syntax *s = rx_syntax_new();
        rx_range r[30];
        const rx_hir *hir;
        rx_syntax *parsed = NULL;
        if (i < 6) {
            if (!there[i]) { rx_syntax_free(s); continue; }
            CHECK(!rx_syntax_parse(big[i], strlen(big[i]), NULL, &parsed, NULL));
            hir = rx_syntax_hir(parsed);
        } else {
            /* random, but mostly where the length of the encoding or its first bytes change */
            static const uint32_t near[] = {0x80, 0x800, 0x840, 0x1000, 0xD000, 0xE000, 0x10000, 0x10040, 0x11000, 0x40000, 0x100000, 0x10FFFF};
            const size_t n = 1 + rnd(30);
            for (size_t k = 0; k < n; k++) {
                uint32_t a = rnd(4) ? near[rnd(12)] + rnd(200) - 100 : rnd(0x110000), b = a + (rnd(3) ? rnd(100) : rnd(0x20000));
                if (a > 0x10FFFF) a = 0x10FFFF;
                if (b > 0x10FFFF) b = 0x10FFFF;
                if (b >= 0xD800 && b < 0xE000) b = 0xE000;
                if (a >= 0xD800 && a < 0xE000) a = 0xE000;
                r[k] = (rx_range){a, b < a ? a : b};
            }
            rx_ranges v;
            CHECK(!rx_class_op('=', r, n, NULL, 0, false, &v));
            hir = rx_hir_class(s, v.v, v.n, true);
            free(v.v);
        }
        rx_nfa *f[2];
        for (int k = 0; k < 2; k++) CHECK(!rx_nfa_from_hir(&hir, 1, &(rx_options){.flags = k ? RX_SHRINK : 0}, true, &f[k], NULL));
        const size_t plain = rx_nfa_state_count(f[0]), small = rx_nfa_state_count(f[1]);
        CHECK(small <= (i < 6 ? plain : 2 * plain) + 2 && (i != 0 || small * 2 < plain));       /* for a few odd classes it takes more */
#if RX_WITH_FULL_DFA
        rx_table *t[2];
        for (int k = 0; k < 2; k++) CHECK(!rx_table_new(f[k], &(rx_table_options){.flags = RX_T_ALL | RX_T_ANCHORED | RX_T_MINIMIZE}, &t[k]));
        CHECK(rx_table_state_count(t[0]) == rx_table_state_count(t[1]));        /* the smallest DFA is unique, but for its numbering */
        size_t wrong = 0;
        for (uint32_t cp = 0; cp <= 0x10FFFF; cp += i < 6 || cp < 0x3000 ? 1 : 1 + rnd(200)) {
            if (cp >= 0xD800 && cp < 0xE000) cp = 0xE000;
            bool in = false;
            for (uint32_t lo = 0, hi = hir->kind == RX_H_CLASS ? hir->n : 0; lo < hi && !in;) {
                const uint32_t mid = (lo + hi) / 2;
                if (hir->u.ranges[mid].hi < cp) lo = mid + 1; else if (hir->u.ranges[mid].lo > cp) hi = mid; else in = true;
            }
            const size_t a = start_of(t[0], cp), b = start_of(t[1], cp);
            wrong += a != b || (hir->kind == RX_H_CLASS && b != (in ? 1 : RX_NONE));
        }
        CHECK(!wrong);
        rx_table_free(t[0]);
        rx_table_free(t[1]);
#endif
        rx_nfa_free(f[0]);
        rx_nfa_free(f[1]);
        rx_syntax_free(parsed);
        rx_syntax_free(s);
    }
}

/* ---- searches with vectors ------------------------------------------------------------------ */

#if RX_WITH_PREFILTER
/* Against the obvious way, for every length and start around the sizes of vectors. The text is allocated to the byte,
 * so that a -Guard build notices reading past it. */
static void vectors(void)
{
    static const size_t counts[] = {1, 1, 1, 2, 3, 5, 9, 16, 17, 30, 64};
    size_t wrong = 0, found = 0;
    for (size_t round = 0; round < 660; round++) {
        const size_t n = counts[round % 11], longest = round % 11 == 0 ? 1 : round % 11 == 1 ? 40 : 1 + rnd(12), letters = 2 + rnd(round % 3 ? 24 : 3);
        char store[64][41];
        rx_str lits[64];
        for (size_t i = 0; i < n; i++) {
            lits[i] = (rx_str){store[i], longest == 1 ? 1 : 1 + rnd(3) / 2 + rnd((uint32_t)longest)};
            if (lits[i].len > 40) lits[i].len = 40;
            for (size_t k = 0; k < lits[i].len; k++) store[i][k] = (char)('a' + rnd((uint32_t)letters));
        }
        rx_prefilter *p = rx_prefilter_new(lits, n);
        CHECK(p != NULL);
        for (size_t t = 0; p && t < 24; t++) {
            const size_t len = t < 20 ? rnd(140) : 200 + rnd(400);
            char *hay = malloc(len ? len : 1);
            /* mostly bytes of no literal, some of them, and whole ones; some at the very end */
            for (size_t k = 0; k < len; k++) hay[k] = (char)(rnd(3) ? '.' : 'a' + rnd((uint32_t)letters));
            for (size_t k = rnd(3); k > 0; k--) {
                const rx_str l = lits[rnd((uint32_t)n)];
                if (l.len <= len) memcpy(hay + (rnd(2) ? len - l.len : rnd((uint32_t)(len - l.len + 1))), l.ptr, l.len);
            }
            for (size_t k = 0; k < 6; k++) {
                const size_t from = k ? rnd((uint32_t)len + 1) : 0, to = k < 3 ? len : from + rnd((uint32_t)(len - from) + 1);
                rx_span want = {RX_NONE, RX_NONE}, got = {RX_NONE, RX_NONE};
                for (size_t at = from; at < to && want.start == RX_NONE; at++)
                    for (size_t i = 0; i < n && want.start == RX_NONE; i++)
                        if (lits[i].len <= to - at && !memcmp(hay + at, lits[i].ptr, lits[i].len)) want = (rx_span){at, at + lits[i].len};
                const bool is = rx_prefilter_find(p, hay, from, to, &got);
                wrong += is != (want.start != RX_NONE) || (is && (got.start != want.start || got.end != want.end));
                found += is;
            }
            free(hay);
        }
        rx_prefilter_free(p);
    }
    CHECK(!wrong && found > 20000);
}
#endif
#if RX_WITH_FULL_DFA
/* The same for the search for up to three bytes that tables use, in both directions. */
static void table_skips(void)
{
    static const char *const pats[] = {"q[^x]*x", "q[^xy]*[xy]", "q[^xyz]*[xyz]"};
    for (size_t i = 0; i < 3; i++) {
        rx_table *t, *r;
        size_t wrong = 0;
        CHECK(!rx_table_pair(&(rx_str){pats[i], strlen(pats[i])}, 1, &(rx_options){.flags = RX_NO_UNICODE | RX_BYTES}, NULL, &t, &r, NULL));
        for (size_t before = 0; before < 40; before += 3) for (size_t gap = 0; gap < 300; gap++) {
            const size_t len = before + gap + 2 + gap % 5;
            char *hay = malloc(len);
            memset(hay, '.', len);
            hay[before] = 'q';
            hay[before + 1 + gap] = (char)('x' + gap % (i + 1));
            const rx_input in = rx_input_of(hay, len);
            rx_match m;
            wrong += rx_table_find(t, r, &in, &m) != RX_MATCH || m.start != before || m.end != before + gap + 2;
            free(hay);
        }
        CHECK(!wrong);
        rx_table_free(t);
        rx_table_free(r);
    }
    /* two in one vector: the one nearer to where the search starts */
    rx_table *t, *r;
    size_t wrong = 0;
    CHECK(!rx_table_pair(&(rx_str){"q[^qx]*x", 8}, 1, &(rx_options){.flags = RX_NO_UNICODE | RX_BYTES}, NULL, &t, &r, NULL));
    for (size_t a = 0; a < 60; a++) for (size_t b = a + 1; b < 70; b++) {
        char hay[100];
        rx_match m;
        memset(hay, '.', sizeof hay);
        hay[a] = hay[b] = 'q';
        hay[80] = hay[90] = 'x';
        const rx_input in = rx_input_of(hay, sizeof hay);
        wrong += rx_table_find(t, r, &in, &m) != RX_MATCH || m.start != b || m.end != 81;
    }
    CHECK(!wrong);
    rx_table_free(t);
    rx_table_free(r);
}
#endif
#if RX_WITH_LAZY_DFA
/* States of the lazy DFA that are left by few bytes, and matches found without going back for the start, against the
 * Pike VM. The texts have long runs in them, and one cache sees many, so that states are tagged and lose that again. */
static void long_runs(void)
{
    static const char *const pats[] = {"q[^q]*q", "q[^x\n]*x", "\\{[^{}]*\\}", "x.*", "x.*y", ".*x", "[a-z]+", "[a-z]+[0-9]", "\\b[a-z]+\\b", "(?m)^[^\n]+$", "(?m)^x.*$", "x[^y]*?y|q",
                                       "[^xyz]+", "[^wxyz]+z", "x\\B.*", "[a-z]*", "(?:x|[^x]{3})[^q]*", "\\s+[^\\s]+\\s", "xx|x[^q]*qq|\\.+x", "[^\\x00-\\x7F]+x", "x[\\x00-\\x7F]*", "yyy[^q]*", "[0-9.]+q?", "x(?s:.*)",
                                       "xx", "[^q]{3,9}q", "(?:[a-z]{2}|[^x]{5})+y", "x[^q]{2,7}.*1"};
    static const char *const bits[] = {"q", "x", "y", "z", "{", "}", "\n", " ", "xx", "qq", "yyy", "1", "a", ".", "\xC3\xA9", "\xE2\x82\xAC", "w", "x1"};
    size_t wrong = 0, found = 0;
    for (size_t i = 0; i < 4 * sizeof pats / sizeof *pats; i++) {      /* also with next to no cache */
        const uint32_t flags = i % 2 ? RX_BYTES | RX_NO_UNICODE : 0;
        rx_regex *re[2];
        rx_cache *c[2];
        bool ok = true;
        for (int k = 0; k < 2; k++) {
            const char *p = pats[i / 4];
            rx_regex *r = NULL;
            ok = !rx_compile(p, strlen(p), &(rx_options){.flags = flags | (k ? RX_PIKE_ONLY : 0), .dfa_cache = i % 4 / 2}, &r, NULL) && ok;    /* not all without Unicode */
            re[k] = r;
            c[k] = r ? rx_cache_new(r) : NULL;
        }
        for (size_t t = 0; ok && t < 100; t++) {
            const size_t cap = 1 + rnd(t % 3 ? 120 : 900), runs = t % 50 < 25 ? 90 : 6;      /* for a while long ones, then short ones */
            char *text = malloc(cap + 200);
            size_t n = 0;
            while (n < cap) {
                const char *b = bits[rnd(sizeof bits / sizeof *bits)];
                for (size_t k = rnd(3) ? 1 : 1 + rnd((uint32_t)runs); k > 0 && n < cap; k--) { memcpy(text + n, b, strlen(b)); n += strlen(b); }
            }
            char *hay = malloc(n);                      /* to the byte, for -Guard */
            memcpy(hay, text, n);
            free(text);
            rx_iter it[2] = {rx_iter_of(hay, n), rx_iter_of(hay, n)};
            if (t % 4 == 0) for (int k = 0; k < 2; k++) { it[k].in.start = n / 5; it[k].in.end = n - n / 7; }
            for (;;) {
                rx_match m[2];
                const bool r0 = rx_next(re[0], c[0], &it[0], &m[0]), r1 = rx_next(re[1], c[1], &it[1], &m[1]);
                if (r0 != r1 || (r0 && (m[0].start != m[1].start || m[0].end != m[1].end))) { if (!wrong++) printf("%s, flags %u: %d %zu..%zu, not %d %zu..%zu of %zu\n", pats[i / 4], (unsigned)flags, r0, m[0].start, m[0].end, r1, m[1].start, m[1].end, n); break; }
                if (!r0) break;
                found++;
            }
            /* only where they end: this way there is no trying of starts */
            rx_iter ends[2] = {rx_iter_of(hay, n), rx_iter_of(hay, n)};
            for (;;) {
                rx_half h[2];
                const bool r0 = rx_next_half(re[0], c[0], &ends[0], &h[0]), r1 = rx_next_half(re[1], c[1], &ends[1], &h[1]);
                if (r0 != r1 || (r0 && h[0].at != h[1].at)) { wrong++; break; }
                if (!r0) break;
            }
            wrong += rx_is_match(re[0], c[0], hay, n) != rx_is_match(re[1], c[1], hay, n);
            free(hay);
        }
        for (int k = 0; k < 2; k++) { rx_cache_free(c[k]); rx_free(re[k]); }
    }
    CHECK(!wrong && found > 20000);
    /* Every place looks like a start and none is, or only after a long look: this must not take quadratic time (it would be minutes). */
    static const char *const slow[] = {"[a-z]+[0-9]", "x[^y]*y", "\\b[a-z ]+[0-9]", "a[^b]*b|c"};
    const size_t n = 2000000;
    char *hay = malloc(n);
    for (size_t i = 0; i < 4; i++) {
        memset(hay, i == 1 ? 'x' : 'a', n);
        if (i == 2) for (size_t k = 1; k < n; k += 2) hay[k] = ' ';
        rx_regex *re = make(slow[i], RX_BYTES | RX_NO_UNICODE);
        rx_cache *c = rx_cache_new(re);
        const rx_input in = rx_input_of(hay, n);
        rx_match m;
        CHECK(!rx_find(re, c, &in, &m));
        rx_cache_free(c);
        rx_free(re);
    }
    free(hay);
}
/* The same with a cache that is cleared all the time: by finding out what leads out of a state, and halfway a match. */
static void tight_runs(void)
{
    static const char *const sets[][3] = {{"x[a-c]*a[a-c]{5}y", "[a-c]{2,}([0-9]{1,30}[a-c]{3,9})?", "[0-9]+z|[0-9]{3}([a-c]{4,30}y)?"},
                                          {"q[^q]{2,20}q", "[^qx]+(x[^q]{1,12}y)?", "x[^y]*y"}, {"[^a]{4,}a[^b]{3,}b", "[a-c]+[^c]*1", "[^z]"}, {"a.{0,14}z", "a[^z]*", "[^a]+"}};
    size_t wrong = 0, found = 0;
    for (size_t i = 0; i < sizeof sets / sizeof *sets; i++) {
        const rx_options o = {.flags = RX_BYTES | RX_NO_UNICODE}, small = {.flags = o.flags, .dfa_cache = 1}, pike = {.flags = o.flags | RX_PIKE_ONLY};
        rx_str p[3];
        rx_regex *re[2];
        rx_nfa *f, *b = NULL;
        for (size_t k = 0; k < 3; k++) p[k] = (rx_str){sets[i][k], strlen(sets[i][k])};
        CHECK(!rx_compile_set(p, 3, &small, &re[0], NULL) && !rx_compile_set(p, 3, &pike, &re[1], NULL));
        CHECK(!rx_nfa_new(p, 3, &o, false, &f, NULL) && !rx_nfa_new(p, 3, &o, true, &b, NULL));
        rx_cache *c[2] = {rx_cache_new(re[0]), rx_cache_new(re[1])};
        rx_hybrid *hf = rx_hybrid_new(f, &(rx_hybrid_options){.cache = 1, .min_clears = 1u << 30}), *hb = rx_hybrid_new(b, &(rx_hybrid_options){.all = true, .cache = 1, .min_clears = 1u << 30});
        for (size_t t = 0; t < 1500; t++) {
            char hay[160];
            const size_t n = 10 + rnd(150);
            for (size_t k = 0; k < n;) {
                const char ch = "abcxyzq019."[rnd(11)];
                for (size_t r = rnd(4) ? 1 + rnd(3) : 1 + rnd(40); r > 0 && k < n; r--) hay[k++] = ch;
            }
            if (t % 8 == 0) { rx_cache_free(c[0]); c[0] = rx_cache_new(re[0]); }        /* it has given up by now */
            rx_iter it[3] = {rx_iter_of(hay, n), rx_iter_of(hay, n), rx_iter_of(hay, n)};
            for (;;) {
                rx_match m[3];
                const bool r = rx_next(re[1], c[1], &it[1], &m[1]);
                if (rx_next(re[0], c[0], &it[0], &m[0]) != r || (rx_hybrid_next(hf, hb, &it[2], &m[2]) == RX_MATCH) != r) { wrong++; break; }
                if (!r) break;
                for (int k = 0; k < 3; k += 2) wrong += m[k].start != m[1].start || m[k].end != m[1].end || m[k].pattern != m[1].pattern;
                found++;
            }
        }
        CHECK(rx_hybrid_clear_count(hf) > 100);
        for (int k = 0; k < 2; k++) { rx_cache_free(c[k]); rx_free(re[k]); }
        rx_hybrid_free(hf);
        rx_hybrid_free(hb);
        rx_nfa_free(f);
        rx_nfa_free(b);
    }
    CHECK(!wrong && found > 10000);
}
/* Which pattern matched has to survive that the cache is cleared in the middle of a match. */
static void clears(void)
{
    static const char *const pats[2][3] = {{"x[a-c]*a[a-c]{5}y", "[a-c]{2,}([0-9]{1,30}[a-c]{3,9})?", "[0-9]+z|[0-9]{3}([a-c]{4,30}y)?"},
                                           {"y[a-c]{5}a[a-c]*x", "([a-c]{3,9}[0-9]{1,30})?[a-c]{2,}", "z[0-9]+|(y[a-c]{4,30})?[0-9]{3}"}};
    size_t wrong = 0, found = 0;
    for (int reverse = 0; reverse < 2; reverse++) {
        rx_nfa *n;
        rx_str p[3];
        for (size_t i = 0; i < 3; i++) p[i] = (rx_str){pats[reverse][i], strlen(pats[reverse][i])};
        CHECK(!rx_nfa_new(p, 3, &(rx_options){.flags = RX_NO_UNICODE}, reverse, &n, NULL));
        rx_hybrid *roomy = rx_hybrid_new(n, &(rx_hybrid_options){.all = reverse}), *tight = rx_hybrid_new(n, &(rx_hybrid_options){.all = reverse, .cache = 1, .min_clears = 1u << 30});
        for (size_t i = 0; i < 4000; i++) {
            char hay[80];
            const size_t len = 10 + rnd(70);
            for (size_t k = 0; k < len;)            /* in runs, so that a match is long over before the search is */
                for (size_t kind = rnd(5), left = 1 + rnd(25); left > 0 && k < len; left--) hay[k++] = kind < 2 ? (char)('a' + rnd(3)) : kind < 4 ? (char)('0' + rnd(10)) : "xyz."[rnd(4)];
            rx_input in = rx_input_of(hay, len);
            in.anchored = reverse;
            rx_half a = {0}, b = {0};
            const int x = (reverse ? rx_hybrid_find_start : rx_hybrid_find_end)(roomy, &in, &a), y = (reverse ? rx_hybrid_find_start : rx_hybrid_find_end)(tight, &in, &b);
            wrong += x != y || (x == RX_MATCH && (a.at != b.at || a.pattern != b.pattern));
            found += x == RX_MATCH;
        }
        rx_hybrid_free(roomy);
        rx_hybrid_free(tight);
        rx_nfa_free(n);
    }
    CHECK(!wrong && found > 4000);
}
#endif

/* ---- many patterns -------------------------------------------------------------------------- */

/* The Pike VM on several patterns, with groups: as the pattern that wins says when it is alone. */
static void many_patterns(void)
{
    static const char *const p[] = {"(a)(b)?c", "x", "(?:(b)|(c))+(d)(e)?", "a(b(c(d)?)?)?e", "([0-9])([0-9])([0-9])([0-9])?", "(c)|(d)", "[xy](a|b|c)*(y)"};
    enum { N = sizeof p / sizeof *p };
    rx_str str[N];
    rx_regex *one[N], *all, *over;
    rx_cache *co[N];
    for (size_t i = 0; i < N; i++) { str[i] = (rx_str){p[i], strlen(p[i])}; one[i] = make(p[i], RX_PIKE_ONLY); co[i] = rx_cache_new(one[i]); }
    CHECK(!rx_compile_set(str, N, &(rx_options){.flags = RX_PIKE_ONLY}, &all, NULL));
    CHECK(!rx_compile_set(str, N, &(rx_options){.flags = RX_PIKE_ONLY | RX_MATCH_ALL}, &over, NULL));
    rx_cache *c = rx_cache_new(all), *cv = rx_cache_new(over);
    size_t wrong = 0, seen[N] = {0};
    for (int round = 0; round < 3000; round++) {
        char hay[12];
        const size_t n = 1 + rnd(sizeof hay);
        for (size_t k = 0; k < n; k++) hay[k] = "abcdexy012"[rnd(10)];
        const rx_input in = rx_input_of(hay, n);
        rx_match m, w;
        rx_span g[8], h[8];
        /* the leftmost, and of those the first pattern */
        size_t best = N, start = n + 1;
        for (size_t i = 0; i < N; i++) if (rx_find(one[i], co[i], &in, &w) && w.start < start) { best = i; start = w.start; }
        const bool found = rx_captures(all, c, &in, &m, g, 8);
        wrong += found != (best < N);
        if (!found || best == N) continue;
        wrong += m.pattern != best;
        seen[best]++;
        const size_t groups = rx_group_count(one[best], 0);
        wrong += !rx_captures(one[best], co[best], &in, &w, h, 8) || w.start != m.start || w.end != m.end;
        for (size_t k = 0; k < groups; k++) wrong += g[k].start != h[k].start || g[k].end != h[k].end;
        /* only the span asked for */
        wrong += !rx_find(all, c, &in, &w) || w.start != m.start || w.end != m.end || w.pattern != m.pattern;
        /* with all matches wanted, it is some match, and its span is one that its pattern can have */
        wrong += !rx_captures(over, cv, &in, &w, g, 8) || w.start > w.end || w.end > n;
        if (w.pattern < N) {
            wrong += g[0].start != w.start || g[0].end != w.end || !rx_is_match(one[w.pattern], co[w.pattern], hay + w.start, w.end - w.start);
        } else wrong++;
    }
    for (size_t i = 0; i < N; i++) CHECK(seen[i] > 5);
    CHECK(!wrong);
    for (size_t i = 0; i < N; i++) { rx_cache_free(co[i]); rx_free(one[i]); }
    rx_cache_free(c); rx_cache_free(cv);
    rx_free(all); rx_free(over);
    /* memory goes with the size of the set, not with its square */
    enum { BIG = 1500 };
    static char text[BIG][16];
    static rx_str big[BIG];
    for (int i = 0; i < BIG; i++) big[i] = (rx_str){text[i], (size_t)snprintf(text[i], sizeof text[i], "(w%dx)+", i)};
    for (int k = 0; k < 2; k++) {
        CHECK(!rx_compile_set(big, BIG, &(rx_options){.flags = k ? RX_MATCH_ALL : 0}, &all, NULL));
        c = rx_cache_new(all);
        CHECK(rx_cache_memory(all, c) < 12u << 20);
        static uint8_t w[BIG];
        const rx_input in = rx_input_of("..w1499xw1499xw7x", 17);
        rx_match m;
        rx_span g[2];
        CHECK(rx_captures(all, c, &in, &m, g, 2) && (k || (m.pattern == 1499 && m.start == 2 && m.end == 14 && g[1].start == 8 && g[1].end == 14)));
        if (k) CHECK(rx_which(all, c, &in, w) == 2 && w[1499] && w[7]);
        rx_cache_free(c);
        rx_free(all);
    }
}

/* ---- patterns in groups --------------------------------------------------------------------- */

/* Sets that need so many states, for caches so small, that their patterns are dealt into groups: every kind of search has to
 * say what the Pike VM says. */
#if RX_WITH_UNICODE_WORD_BOUNDARY
#define WB "\\b"
#else
#define WB "(?-u:\\b)"
#endif
static void in_groups(void)
{
    static const char *const form[] = {"%s.*%s", "%s.*%s", "%s[^x]*?%s", "(%s)(.{0,6}%s)?", "%s.{2,9}%s", "(?:%s|(%s))+", "%s\\n?%s", "(?s:%s.*%s)", "(?m:^%s.*%s)", "%s.*(%s)$", "(?-u:\\b)%s.*%s", WB "%s.*%s" WB, "%s" WB "(?s-u:.)+?%s", "%s(?s-u:.){0,9}" WB "%s", "(?:%s.*%s)?"};
    static const char *const text[] = {"a", "b", "c", "ab", "bc", "ca", "x", "y", "xa", "cy", "abc", "\n", "\xC3\xA9", "a\xC3\xA9", " "};
    enum { MOST = 60, FORMS = sizeof form / sizeof *form, TEXTS = sizeof text / sizeof *text };
    static char pat[MOST][48];
    static uint8_t w1[MOST], w2[MOST];
    rx_str str[MOST];
    size_t wrong = 0, grouped = 0, was_split = 0, matches = 0, later = 0;
    for (int round = 0; round < 250; round++) {
        const size_t n = 3 + rnd(round % 3 ? 12 : MOST - 3), few = round % 4 ? FORMS - 1 : FORMS;      /* the last matches empty */
        for (size_t i = 0; i < n; i++) str[i] = (rx_str){pat[i], (size_t)snprintf(pat[i], sizeof pat[i], form[rnd((uint32_t)few)], text[rnd(TEXTS)], text[rnd(TEXTS)])};
        const uint32_t all = RX_BYTES | (round % 2 ? RX_MATCH_ALL : 0);
        rx_regex *re, *vm;
        const rx_options small = {.flags = all, .dfa_cache = (size_t)1 << (10 + rnd(6))}, slow = {.flags = all | RX_PIKE_ONLY};
        const bool ok = !rx_compile_set(str, n, &small, &re, NULL) && !rx_compile_set(str, n, &slow, &vm, NULL);
        CHECK(ok);
        if (!ok) return;
        rx_cache *c = rx_cache_new(re), *cv = rx_cache_new(vm);
        size_t first = 0;
        for (int k = 0; k < 12; k++) {
            char hay[1600];
            size_t len = 0;
            const size_t want = rnd(k % 3 ? 120 : 1500);
            while (len < want) { const char *t = text[rnd(rnd(4) ? TEXTS : 5)]; memcpy(hay + len, t, strlen(t)); len += strlen(t); }
            rx_input in = rx_input_of(hay, len);
            if (k % 4 == 3) { in.start = rnd((uint32_t)len + 1); in.end = in.start + rnd((uint32_t)(len - in.start) + 1); }
            if (k % 6 == 5) { in.anchored = true; in.only_pattern = rnd(3) ? 0 : 1 + rnd((uint32_t)n); }
            const size_t a = rx_which(re, c, &in, w1), b = rx_which(vm, cv, &in, w2);
            wrong += a != b || (all && memcmp(w1, w2, n));
            wrong += rx_is_match(re, c, hay, len) != rx_is_match(vm, cv, hay, len);
            rx_input soon = in;
            rx_match s1 = {0}, s2 = {0};
            soon.earliest = true;
            const size_t a1 = rx_which(re, c, &soon, w1), b1 = rx_which(vm, cv, &soon, w2);
            wrong += a1 != b1 || (all && memcmp(w1, w2, n));
            const bool y1 = rx_find(re, c, &soon, &s1), y2 = rx_find(vm, cv, &soon, &s2);
            wrong += y1 != y2 || (y1 && (s1.start != s2.start || s1.end != s2.end || s1.pattern != s2.pattern));
            const bool literal = !strcmp(rx_describe(re).strategy, "literal");     /* that only knows whole matches, as upstream */
            size_t e1 = 0, e2 = 0;
            wrong += rx_shortest_match(re, c, &in, &e1) != rx_shortest_match(vm, cv, &in, &e2) || (e1 != e2 && !(literal && e1 > e2));
            rx_half h1 = {0}, h2 = {0};
            wrong += rx_find_half(re, c, &in, &h1) != rx_find_half(vm, cv, &in, &h2) || h1.at != h2.at || h1.pattern != h2.pattern;
            rx_iter i1 = {in, RX_NONE, 0}, i2 = i1;
            for (int j = 0; j < 40; j++) {
                rx_match m1 = {0}, m2 = {0};
                rx_span g1[4] = {{0}}, g2[4] = {{0}};
                const bool f1 = k & 1 ? rx_next(re, c, &i1, &m1) : rx_next_captures(re, c, &i1, &m1, g1, 4);
                const bool f2 = k & 1 ? rx_next(vm, cv, &i2, &m2) : rx_next_captures(vm, cv, &i2, &m2, g2, 4);
                const bool same = f1 == f2 && (!f1 || (m1.start == m2.start && m1.end == m2.end && m1.pattern == m2.pattern && !memcmp(g1, g2, sizeof g1)));
                wrong += !same;
                if (!same || !f1) break;
                matches++;
                later += m1.start > in.start + 300 && !j;
            }
            if (!first) first = rx_cache_groups(c);
        }
        grouped += first > 0;
        was_split += rx_cache_groups(c) > first;
        /* and with a used cache, for something else */
        if (round % 10 == 0) {
            rx_regex *one = make("a+b", 0);
            rx_match m;
            CHECK(rx_cache_reset(c, one) && !rx_cache_groups(c) && rx_find(one, c, &(rx_input){.hay = (const uint8_t *)"xaab", .len = 4, .end = 4}, &m) && m.start == 1 && m.end == 4);
            rx_free(one);
        }
        rx_cache_free(c); rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
    CHECK(!wrong);
    CHECK(matches > 2000);
    if (RX_WITH_LAZY_DFA) CHECK(grouped > 50 && was_split > 10);
    if (getenv("RX_TEST_VERBOSE")) printf("groups: %zu wrong, %zu grouped, %zu split, %zu matches, %zu far\n", wrong, grouped, was_split, matches, later);
    /* one match, everywhere, as groups look at one stretch of the text after the other; what comes right after its first byte
     * depends on that one. And at the end two that are empty, in different groups, of which the first pattern's counts */
    static const char *const p[] = {"a.*1", "b.*2", "c.*3", "d.*4", "e.*5", "f.*6", "a.*7", "b.*8", "c.*9", "Q(?-u:\\b)-.{0,5}Z", "$", "(?:e.*1)?!$", "d.*0", "f.*1|$"};
    enum { N = sizeof p / sizeof *p, LEN = 1500 };
    for (size_t i = 0; i < N; i++) str[i] = (rx_str){p[i], strlen(p[i])};
    rx_regex *re;
    CHECK(!rx_compile_set(str, N, &(rx_options){.flags = RX_BYTES, .dfa_cache = 8192}, &re, NULL));
    rx_cache *c = rx_cache_new(re);
    static char hay[LEN];
    size_t off = 0;
    for (size_t at = 0; at + 3 <= LEN; at++) {
        for (size_t i = 0; i < LEN; i++) hay[i] = "abcdef\n"[rnd(7)];         /* line ends make the DFA begin again */
        memcpy(hay + at, "Q-Z", 3);
        rx_match m;
        rx_input in = rx_input_of(hay, LEN);
        off += !rx_find(re, c, &in, &m) || m.start != at || m.end != at + 3 || m.pattern != 9;
        in.start = at + 1;
        off += !rx_find(re, c, &in, &m) || m.start != LEN || m.end != LEN || m.pattern != 10;
    }
    CHECK(!off && (!RX_WITH_LAZY_DFA || rx_cache_groups(c)));
    rx_cache_free(c);
    rx_free(re);
}

/* ---- runs ------------------------------------------------------------------------------------ */

/* Runs of bytes that a state leads back to itself on, of all lengths, and ended by bytes just outside the set: after some
 * searches they are looked at 16 at a time, by the DFA and by the one-pass DFA. */
#if RX_WITH_UNICODE_PERL && RX_WITH_UNICODE_CASE && RX_WITH_UNICODE_WORD_BOUNDARY
static void runs(void)
{
    static const char *const pats[] = {"[a-z]+", "\\w+", "(?-u)\\w+", "[^a-y ]+", "[A-Za-z_][A-Za-z0-9_]*", "([a-z]+) ([a-z]+)", "([a-z]*)=([^ ]*)", "(\\w+)-(\\d+)?", "[0-9a-f]+x?", "([!-~]+)( |$)", "([a-z]+?)(z| )", "(?:([a-m]+)|([n-z]+)):",
        "([a-z]+)\\b([-=:])", "\\b\\w+\\b", "(?i)[k-s]+", "[\\x00-\\x1F]+", "[\\x40-\\x5F]+", "([^=]+)=", "(a[a-z]*)?-", "[a-z]+$", "(?-u)[a-z\\x80-\\xFF]+", "([a-z]+)(?-u:\\b)([^a-z])", "([a-z -]+)(?-u:\\b)", "([a-z.=]+)\\b", "([a-z=]+)(?-u:\\b{end})"};
    static const char ends[] = " -=:@[`{/9.^~\n\x7F_AZaz0";
    size_t wrong = 0, matches = 0;
    for (size_t i = 0; i < sizeof pats / sizeof *pats; i++) {
        rx_regex *re = make(pats[i], RX_BYTES), *vm = make(pats[i], RX_BYTES | RX_PIKE_ONLY);
        rx_options o = {.flags = RX_BYTES | RX_MATCH_ALL};
        rx_regex *set, *slow;
        const rx_str two[2] = {{pats[i], strlen(pats[i])}, {"[a-z]+[0-9]", 11}};
        CHECK(!rx_compile_set(two, 2, &o, &set, NULL));
        o.flags |= RX_PIKE_ONLY;
        CHECK(!rx_compile_set(two, 2, &o, &slow, NULL));
        rx_cache *c = rx_cache_new(re), *cv = rx_cache_new(vm), *cs = rx_cache_new(set), *cl = rx_cache_new(slow);
        for (int k = 0; k < 40; k++) {
            char hay[1200];
            size_t len = 0;
            const size_t want = 40 + rnd(1000);
            while (len < want) {
                const char first = "aAn05\x01"[rnd(6)];
                for (uint32_t n = rnd(rnd(3) ? 8 : 50); n-- > 0;) hay[len++] = (char)(first + (char)rnd(first >= '0' ? 6 + 7 * (first > '9') : 9));
                hay[len++] = rnd(12) ? ends[rnd(sizeof ends - 1)] : (char)(0x80 + rnd(0x80));
            }
            rx_input in = rx_input_of(hay, len);
            if (k % 4 == 3) { in.start = rnd(30); in.end = in.start + rnd((uint32_t)(len - in.start)) + 1; }
            rx_iter i1 = {in, RX_NONE, 0}, i2 = i1;
            for (;;) {
                rx_match m1, m2;
                rx_span g1[3], g2[3];
                const bool f1 = k & 1 ? rx_next(re, c, &i1, &m1) : rx_next_captures(re, c, &i1, &m1, g1, 3), f2 = rx_next_captures(vm, cv, &i2, &m2, g2, 3);
                const bool same = f1 == f2 && (!f1 || (m1.start == m2.start && m1.end == m2.end && (k & 1 || !memcmp(g1, g2, sizeof g1))));
                wrong += !same;
                if (!same || !f1) break;
                matches++;
            }
            uint8_t w1[2], w2[2];
            in.start = in.end > 100 ? in.end - rnd(100) : 0;
            for (; in.start < in.end; in.start += 1 + rnd(20)) wrong += rx_which(set, cs, &in, w1) != rx_which(slow, cl, &in, w2) || memcmp(w1, w2, 2);
        }
        rx_cache_free(c); rx_cache_free(cv); rx_cache_free(cs); rx_cache_free(cl);
        rx_free(re); rx_free(vm); rx_free(set); rx_free(slow);
    }
    CHECK(!wrong);
    CHECK(matches > 10000);
#if RX_WITH_ONEPASS
    /* the shortest match, in the middle of what would be a run */
    rx_nfa *f;
    rx_vm *vm = NULL;
    rx_match m;
    rx_input in = rx_input_of("abcdefghijklmnopqrstuvwxyz=", 27);
    CHECK(!rx_nfa_new(&(rx_str){"([a-z]+)", 8}, 1, NULL, false, &f, NULL) && !rx_vm_new(f, RX_VM_ONEPASS, NULL, &vm));
    in.anchored = true;
    CHECK(rx_vm_search(vm, &in, &m, NULL, 0) == RX_MATCH && m.end == 26);
    in.earliest = true;
    CHECK(rx_vm_search(vm, &in, &m, NULL, 0) == RX_MATCH && m.end == 1);
    rx_vm_free(vm);
    rx_nfa_free(f);
#endif
    /* no match inside a character, not even at the start of all and with nothing to search */
    rx_regex *re;
    CHECK(!rx_compile_set((rx_str[2]){{"a*", 2}, {"b", 1}}, 2, &(rx_options){.flags = RX_MATCH_ALL}, &re, NULL));
    rx_cache *c = rx_cache_new(re);
    for (size_t end = 0; end < 3; end++) {
        rx_input part = rx_input_of("\xA9\xA9z", 3);
        uint8_t w[2];
        part.end = end;
        CHECK(rx_which(re, c, &part, w) == (end == 2));
    }
    rx_cache_free(c);
    rx_free(re);
    if (getenv("RX_TEST_VERBOSE")) printf("runs: %zu wrong, %zu matches\n", wrong, matches);
}
#endif

/* ---- Unicode word boundaries ----------------------------------------------------------------- */

/* Next to characters that are not ASCII, whole, cut off and invalid: as the Pike VM says. */
#if RX_WITH_UNICODE_WORD_BOUNDARY && RX_WITH_UNICODE_PERL
static void wide(void)
{
    static const char *const bit[] = {"\\b", "\\B", "\\b{start}", "\\b{end}", "\\b{start-half}", "\\b{end-half}", "\\b", "\\b", "\\w", "\\w+", "\\W", "[a-z]", "[a-z]+", ".", ".*", ".*?", "\xC3\xA9",
        "\xE6\x97\xA5+", "a", "b", " ", "(?:", "(?:", ")", ")?", ")+", "|", "(?-u:\\b)", "(?-u:\\B)", "$", "(?m:^)", "[^a]", "\xE2\x98\x83?", "\\W*"};
    static const char *const any[] = {"(?-u:[\\x80-\\xBF])", "(?-u:.)", "(?-u:\\xC3)", "(?-u:[^a])+", "(?s-u:.)*"};
    static const char *const text[] = {"a", "b", "ab", " ", "-", "_", "\n", "\xC3\xA9", "\xE6\x97\xA5", "\xD1\x81", "\xE2\x98\x83", "\xF0\x9D\x92\x9C", "\xF0\x9F\x98\x80", "\xCC\x81", "\xE2\x80\x8D",
        "\xC3", "\xA9", "\xE6\x97", "\xF0\x9D\x92", "\xED\xA0\x80", "\xFF", "\xC0\xAF"};
    enum { BITS = sizeof bit / sizeof *bit, ANY = sizeof any / sizeof *any, TEXTS = sizeof text / sizeof *text, VALID = TEXTS - 7, MOST = 6 };
    static char pat[MOST][160];
    rx_str str[MOST];
    size_t wrong = 0, tried = 0, matches = 0;
    for (int round = 0; round < 4000 && tried < 700; round++) {
        const size_t n = round % 3 ? 1 : 1 + rnd(MOST);
        const bool bytes = round % 2;
        for (size_t i = 0; i < n; i++) {
            size_t len = 0;
            int open = 0;
            for (uint32_t k = 2 + rnd(7); k-- > 0;) {
                const char *b = bytes && !rnd(6) ? any[rnd(ANY)] : bit[rnd(BITS)];
                if (*b == ')' && !open) continue;
                open += !strcmp(b, "(?:") - (*b == ')');
                len += (size_t)snprintf(pat[i] + len, sizeof pat[i] - len, "%s", b);
            }
            while (open-- > 0) pat[i][len++] = ')';
            str[i] = (rx_str){pat[i], len};
        }
        const uint32_t all = round % 5 == 4 ? RX_MATCH_ALL : 0, flags = all | (bytes ? RX_BYTES : 0) | (bytes && round % 4 == 1 ? RX_EMPTY_ANYWHERE : 0);
        rx_regex *re, *vm;
        const rx_options fast = {.flags = flags, .dfa_cache = round % 3 == 2 ? (size_t)1 << (9 + rnd(7)) : 0}, slow = {.flags = flags | RX_PIKE_ONLY};
        if (rx_compile_set(str, n, &fast, &re, NULL)) continue;
        if (rx_compile_set(str, n, &slow, &vm, NULL)) { rx_free(re); CHECK(!"both or none"); continue; }
        tried++;
        rx_cache *c = rx_cache_new(re), *cv = rx_cache_new(vm);
        for (int k = 0; k < 24; k++) {
            char hay[400];
            size_t len = 0;
            const size_t want = rnd(k % 8 ? 24 : 380);
            while (len < want) { const char *t = text[rnd(k % 2 ? TEXTS : VALID)]; memcpy(hay + len, t, strlen(t)); len += strlen(t); }
            rx_input in = rx_input_of(hay, len);
            if (k % 3 == 2) { in.start = rnd((uint32_t)len + 1); in.end = in.start + rnd((uint32_t)(len - in.start) + 1); }
            in.anchored = k % 7 == 6;
            uint8_t w1[MOST], w2[MOST];
            wrong += rx_which(re, c, &in, w1) != rx_which(vm, cv, &in, w2) || (all && memcmp(w1, w2, n));
            wrong += rx_is_match(re, c, hay, len) != rx_is_match(vm, cv, hay, len);
            const bool literal = !strcmp(rx_describe(re).strategy, "literal");     /* that only knows whole matches, as upstream */
            size_t e1 = 0, e2 = 0;
            wrong += rx_shortest_match(re, c, &in, &e1) != rx_shortest_match(vm, cv, &in, &e2) || (e1 != e2 && !(literal && e1 > e2));
            rx_iter i1 = {in, RX_NONE, 0}, i2 = i1;
            for (int j = 0; j < 60; j++) {
                rx_match m1 = {0}, m2 = {0};
                const bool f1 = rx_next(re, c, &i1, &m1), f2 = rx_next(vm, cv, &i2, &m2);
                const bool same = f1 == f2 && (!f1 || (m1.start == m2.start && m1.end == m2.end && m1.pattern == m2.pattern));
                wrong += !same;
                if (!same || !f1) break;
                matches++;
            }
        }
        rx_cache_free(c); rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
    CHECK(!wrong);
    CHECK(matches > 5000);
    if (getenv("RX_TEST_VERBOSE")) printf("wide: %zu wrong, %zu sets, %zu matches\n", wrong, tried, matches);
}
#endif

/* The same for the DFA that goes backwards, which searches seldom come to: from every end, whether there is a match, and the
 * first place it can start. */
#if RX_WITH_LAZY_DFA && RX_WITH_UNICODE_WORD_BOUNDARY && RX_WITH_UNICODE_PERL
static void backwards(void)
{
    static const char *const pats[] = {"\\b\\w+", "\\w+\\b", "\\b.+\\b", "\\B.", ".\\B", "\\b{start}\\w*", "\\W+\\b{end-half}", "\\b{start-half}[^a]*", "a\\b.*", "(?-u:.)\\b", "\\b(?s-u:.)", "(?s-u:.)\\B", "\\B(?s-u:.){1,3}\\b", "\\b", "(?s-u:.)*",
        "\\b\xD1\x81+", "(?-u:[\\x80-\\xBF]+)\\b", "\\b(?-u:[\\xC0-\\xFF])", "\\w\\b{end}(?s-u:.)?"};
    static const char *const text[] = {"a", "b", " ", "-", "\xC3\xA9", "\xE6\x97\xA5", "\xD1\x81", "\xE2\x98\x83", "\xF0\x9D\x92\x9C", "\xF0\x9F\x98\x80", "\xC3", "\xA9", "\xE6\x97", "\xF0\x9D\x92", "\xFF"};
    size_t wrong = 0, matches = 0;
    for (size_t i = 0; i < sizeof pats / sizeof *pats; i++) {
        const rx_str p = {pats[i], strlen(pats[i])};
        const rx_options o = {.flags = RX_BYTES | RX_EMPTY_ANYWHERE};
        rx_nfa *f, *r = NULL;
        rx_vm *vm;
        CHECK(!rx_nfa_new(&p, 1, &o, false, &f, NULL) && !rx_nfa_new(&p, 1, &o, true, &r, NULL) && !rx_vm_new(f, RX_VM_PIKE, &(rx_vm_options){.all = true}, &vm));
        rx_dfa *d = rx_dfa_new(NULL, r, i % 2 ? 0 : 1 << 20, true, false, NULL, true);
        CHECK(d != NULL);
        for (int k = 0; k < 60; k++) {
            char hay[64];
            size_t len = 0;
            while (len < 14) { const char *t = text[rnd(k % 2 ? 10 : 15)]; memcpy(hay + len, t, strlen(t)); len += strlen(t); }
            rx_input in = rx_input_of(hay, len);
            in.start = k % 3 ? rnd(6) : 0;
            for (size_t end = in.start; end <= len; end++) {
                size_t start = RX_NONE, want = RX_NONE;
                uint32_t which;
                rx_input part = in;
                part.anchored = true;
                part.end = end;
                for (; want == RX_NONE && part.start <= end; part.start++) {
                    rx_match m;
                    if (rx_vm_search(vm, &part, &m, NULL, 0) == RX_MATCH && m.end == end) want = part.start;
                }
                const int got = rx_dfa_rev(d, &in, end, RX_INF, RX_NONE, &start, &which);
                if (got == DFA_GAVE_UP) { rx_dfa_reset(d); continue; }      /* the small caches do */
                wrong += got != (want != RX_NONE) || (got && start != want);
                matches += got == DFA_MATCH;
            }
        }
        rx_dfa_free(d);
        rx_vm_free(vm);
        rx_nfa_free(f); rx_nfa_free(r);
    }
    CHECK(!wrong);
    CHECK(matches > 1500);
    if (getenv("RX_TEST_VERBOSE")) printf("backwards: %zu wrong, %zu matches\n", wrong, matches);
}
#endif

/* ---- many matches at once --------------------------------------------------------------------- */

/* rx_next and rx_next_captures, which find some matches ahead, against vm: two iterators that share a cache, and all that can come in
 * between. Then the same memory gets another text, which nothing that was found in the first may be mistaken for. */
static bool same_one_by_one(const rx_regex *re, const rx_regex *vm, const char *text, size_t len)
{
    enum { N = 6 };
    char *const hay = malloc(len + !len);
    rx_cache *const c = rx_cache_new(re), *const cv = rx_cache_new(vm);
    rx_match m, s;
    rx_span g[N], want[N];
    bool ok = true;
#if RX_BATCH
    rx_ahead_after = 1 + rnd(3);
#endif
    for (int round = 0; ok && round < 3; round++) {
        const size_t cut = round == 1 && len ? rnd((uint32_t)len) : 0;
        memcpy(hay, text + cut, len - cut);             /* the second time from elsewhere on */
        memcpy(hay + len - cut, text, cut);
        rx_iter it[2] = {rx_iter_of(hay, len), rx_iter_of(hay, len)}, slow[2] = {it[0], it[1]}, was = it[0], slow_was = it[0];
        const uint32_t trouble = rnd(3) ? 0 : 3 + rnd(40);      /* how often something else is done, or never */
        bool more[2] = {true, true};
        while (ok && (more[0] || more[1])) {
            const uint32_t k = more[1] && trouble && !rnd(trouble) ? 1 : !more[0], act = trouble && !rnd(trouble) ? 1 + rnd(8) : 0, n = rnd(N + 1);
            rx_iter *const i = &it[k], *const j = &slow[k];
            if (!more[k]) continue;
            if (act == 1) { was = *i; slow_was = *j; }  /* a copy, and back to it, but not for ever */
            else if (act == 2 && was.in.end == i->in.end && !rnd(3)) { *i = was; *j = slow_was; }
            else if (act == 3 && i->in.start < i->in.end) { i->in.start += rnd((uint32_t)(i->in.end - i->in.start < 40 ? i->in.end - i->in.start : 40) + 1); j->in.start = i->in.start; }
            else if (act == 4 && i->in.start <= len) { i->in.end = i->in.start + rnd((uint32_t)(len - i->in.start) + 1); j->in.end = i->in.end; }
            else if (act == 5) { const bool a = rx_next_half(re, c, i, &(rx_half){0}), b = rx_next_half(vm, cv, j, &(rx_half){0}); ok = a == b; more[k] = a; continue; }
            else if (act == 6) { rx_match few[5]; const size_t got = rx_next_batch(re, c, i, few, 5, NULL, 0); for (size_t z = 0; ok && z < got; z++) ok = rx_next(vm, cv, j, &s) && s.start == few[z].start && s.end == few[z].end; if (got < 5) j->in.start = i->in.start; if (got || !ok) continue; }     /* at the end it has tried once more, one further */
            else if (act == 7) rx_is_match(re, c, "error 12 a=b", 12);
            const bool groups = rnd(2), r = groups ? rx_next_captures(re, c, i, &m, g, n) : rx_next(re, c, i, &m);
            more[k] = rx_next_captures(vm, cv, j, &s, want, N);
            ok = r == more[k] && (!r || (m.start == s.start && m.end == s.end && !m.pattern && i->last_end == m.end && (!groups || !memcmp(g, want, n * sizeof *g))));
        }
        if (round == 1 && rnd(2)) ok = ok && rx_cache_reset(c, re);
    }
#if RX_BATCH
    rx_ahead_after = 8;
#endif
    rx_cache_free(c); rx_cache_free(cv);
    free(hay);
    return ok;
}

/* rx_next_batch against the Pike VM: every shape, with and without AVX2, and patterns that only look like one. */
static void batches(void)
{
    enum { P = 1, W = 2 };                      /* needs the tables for \w and \d; or those for others */
    static const struct { const char *shape, *pat; int needs; } pats[] = {
        {"run", "[a-z]+", 0}, {"run", "(?-u)\\w+", 0}, {"run", "\\w+", P}, {"run", "((\\w+))", P}, {"run", "\\S+", P}, {"run", "\\s+", P}, {"run", "\\d+", P}, {"run", "\\W+", P}, {"run", "[^,]+", 0}, {"run", "(?-u)[^,]+", 0}, {"run", "a+", 0},
        {"run", "(?s).+", 0}, {"run", ".+", 0}, {"run", "[\\x00-\\x1F]+", 0}, {"run", "[a-z\xC3\xA9]+", 0}, {"run", "[\xD0\xB0-\xD1\x8F]+", 0}, {"run", "[\xF0\x9D\x92\x9C-\xF0\x9F\x98\x80]+", 0}, {"run", "\\p{Lu}+", W},
        {"word", "[A-Za-z_][A-Za-z0-9_]*", 0}, {"word", "([a-z])(\\w*)", P}, {"word", "aa*", 0}, {"word", "([_a])[^,]*", 0},
        {"between", "\"[^\"]*\"", 0}, {"between", "\"([^\"]*)\"", 0}, {"between", "'[^'\\n]*'", 0}, {"between", "\\{[^{}]*\\}", 0}, {"between", "<([^>]*)>", 0}, {"between", "<([^>]*?)(>)", 0}, {"between", "\"[a-z ]*\"", 0}, {"between", "(?-u)\"[^\"]*\"", 0},
        {"between", "(?-u)<[^<>\\n]*>", 0}, {"between", "a[^b]*b", 0}, {"between", "\"[a-z<]*\"", 0}, {"between", "(?-u)\"[a-z\\n]*\"", 0},
        {"fixed", "(\\d{4})-(\\d{2})-(\\d{2})", P}, {"fixed", "(?-u)\\d\\d", 0}, {"fixed", "[a-f0-9]{8}", 0}, {"fixed", "([a-z])([a-z])([0-9])", 0}, {"fixed", "[a-c]{32}", 0}, {"fixed", "[a-f]{9}[ -]", 0}, {"fixed", "[a-f]{10}", 0}, {"fixed", "[a-f]{5}([a-z -]{2})", 0}, {"fixed", "([a-c])[0-9][ -][a-z]", 0}, {"fixed", "[a-f]{6}[ -][a-z0-9][a-z0-9]", 0}, {"fixed", "\\d{2}-\\d{2}", P}, {"none", "([a-z]()[<>\\n]){2}?=", 0},
        {"pair", "([a-z]+) ([a-z]+)", 0}, {"pair", "(\\w+)=(\\w+)", P}, {"pair", "((\\w+?) \\w+)", P}, {"pair", "[^,]+,[^,]+", 0},
        {"none", "[a-z]+?", 0}, {"none", "[a-z]*", 0}, {"run", "[a-z]{2,}", 0}, {"run", "[a-z]{3,}", 0}, {"run", "([a-z]{2,5})", 0}, {"run", "[a-z]{1,3}", 0}, {"run", "\\w{2,}", P}, {"run", "\\w{3,}", P}, {"run", "\\w{2,4}", P}, {"run", "[^,]{7,}", 0}, {"run", "[^,]{30,33}", 0}, {"run", "(?-u)[^,]{40,}", 0},
        {"run", "[a-c]{34}", 0}, {"run", "[^=]{64,}", 0}, {"none", "[^=]{65,}", 0}, {"run", " +", 0}, {"none", "[a-z]{0,3}", 0}, {"none", "[a-z]{2,}?", 0}, {"none", "([a-z]){2,}", 0},
        {"word", "[A-Z][a-z]+", 0}, {"word", "([a-c])([b-z]*)", 0}, {"word", "[a-c]([b-z]+)", 0}, {"word", "[ab]\\w+", P}, {"word", "[=-]\\w*", P}, {"word", "[=-]\\w{3,}", P}, {"word", " [a-z]{2,}", 0}, {"word", "-[^-]*", 0}, {"word", "[a-z][a-z]+", 0}, {"chain", "[a-c][b-z]{2,}", 0}, {"none", "[A-Z][a-z]{2,5}", 0}, {"none", "[A-Z][a-z]*?", 0},
        {"between", "\"[^\"]+\"", 0}, {"between", "\"([^\"\\n]+)\"", 0}, {"between", "<\\w+>", P}, {"between", "'([a-z\xC3\xA9]*)'", 0}, {"between", "(?-u)<[^>]+>", 0}, {"between", "<[a-z]+>", 0}, {"chain", "<[a-z]{2,}>", 0},
        {"fixed", "\\w\\s\\w", P}, {"fixed", "[a-z].[a-z]", 0}, {"fixed", "\\d[a-z\xC3\xA9][\xD0\xB0-\xD1\x8F ]", P}, {"chain", "\"[^x]*\"", 0}, {"word", "[A-Z][a-z]*", 0}, {"chain", "[a-z]+ [a-z]+?", 0}, {"none", "[a-z]+a[a-z]+", 0}, {"chain", "[a-z]+ \\w+", P}, {"chain", "\\w+=(?-u:\\w)+", P}, {"none", "[a-z]+|-", 0}, {"fixed", "\\w\\d", P}, {"words", "[ab]", 0}, {"words", "[ab][bc][cd][de]", 0}, {"none", "([a-z]()[<>]){2}?", 0}, {"fixed", "\\d-([a-z])", P}, {"fixed", "[a-z][0-9]([xyz])", 0},
        {"none", "^[a-z]+", 0}, {"words", "[ab][bc][cd][de][ef]", 0}, {"chain", "[ab][bc][cd][de][ef][fg][gh]", 0}, {"run", "[a-c]{33}", 0}, {"none", "\xC3\xA9+", 0}, {"between", "\"\\w*\"", P}, {"none", "\\w\\w*", P}, {"fixed", "a.c", 0}, {"fixed", "[\xD0\xB0-\xD1\x80" "a][\xD0\x80-\xD3\xBF]", 0}, {"none", "(?:ab)+", 0}, {"fixed", "[^\"]\"", 0}, {"none", "", 0}, {"fixed", "\\d\\S", P},
        {"parts", "(\\d+)(\\.\\d+)?", P}, {"parts", "-?\\d+(?:\\.(\\d+))?%?", P}, {"parts", "[0-9]{1,2}:([0-9]{2})(?::([0-9]{2}))?", 0}, {"parts", "\\d{1,2}:(\\d{2})(?::(\\d{2}))?", P}, {"parts", "([0-9]{1,3})(?:,[0-9]{3})+", 0}, {"parts", "(\\+[0-9]{1,2} )?\\(?([0-9]{3})\\)?[ -]?([0-9]{3})-([0-9]{4})", 0},
        {"parts", "v?([0-9]+)\\.([0-9]+)(\\.[0-9]+)?", 0}, {"parts", "[a-z]+(?:-[a-z]+)*", 0}, {"none", "[a-z]+(?:-[a-z]+)*?", 0}, {"none", "[a-z]+(?:-([a-z]+))*", 0}, {"none", "[a-z]+(?:[a-c]-)?", 0}, {"none", "(?:-[0-9-]+x)?[0-9]+", 0}, {"chain", "=[a-z=]*!(?:x)?", 0}, {"none", "x(?:a{2}b[ab]?)*c", 0}, {"none", "(?:[a-c][0-9]{1,2} )?[0-9]+", 0}, {"parts", "(x[a-]{3})?a-", 0}, {"none", "(?:-[0-9]+)?", 0}, {"none", "[0-9]?[0-9]\\.(?:[0-9]{2})?", 0},
        {"lines", "(?m)^[a-z]+", 0}, {"lines", "(?m)^(\\S+)", P}, {"lines", "(?m)^([a-z]+) ([a-z]+)(-[0-9]+)?$", 0}, {"lines", "(?m)\\s+$", P}, {"lines", "(?m)([ab]+)$", 0}, {"lines", "(?m)[ab]{2,3}$", 0}, {"lines", "(?m)^\\s*-\\s*(\\w+)", P}, {"lines", "(?m)^(\\s*)([-])", P}, {"lines", "(?m)^(?:(ab) )?[a-z]+ (-?)([a-z]+)", 0},
        {"lines", "(?m)^.*abc.*$", 0}, {"lines", "(?m)^.*(?:zebra|dead).*", 0}, {"lines", ".*abc.*", 0}, {"lines", ".*abc.*(?m:$)", 0}, {"lines", "(?m-u)^.*abc.*$", 0}, {"lines", "(?m)^([^a]+)a([^-]*)-", 0}, {"none", "(?m)^[a-z]*", 0}, {"none", "(?m)^\\s*\\w+", P}, {"none", "(?mR)^[a-z]+", 0}, {"none", "(?m)^.*(abc).*$", 0}, {"none", "(?m)^[a-z]+a", 0}, {"none", "(?m)\\s{2,}$", P}, {"none", "(?m)^[a-z]+?", 0}, {"none", "(?m)^[^1\\n]*(?:b1|aa)[^1\\n]*", 0}, {"lines", "(?m)^(a[^-]*-)?([ab])", 0}};
    static const char *const text[] = {"a", "b", "ab", "abc", "zebra", "q", " ", " ", "-", "=", ",", "\"", "\"", "'", "<", ">", "{", "}", "0", "7", "42", "2026-07-01", "2026-12-1234-56-78", "Az_9", "_", "\n", "\t", "deadbeef", "aabbaaccbbaaccbbaaccaabbaaccbbaaccbb",
        "\xC3\xA9", "\xD1\x81\xD0\xB5", "\xD9\xA3", "\xE6\x97\xA5", "\xE3\x80\x80", "\xE2\x80\x94", "\xF0\x9D\x92\x9C", "\xF0\x9F\x98\x80", "\xC3\x89", "\xEE\x80\x80", "\xED\x9F\xBF", "\xF4\x8F\xBF\xBF",      /* from here on not UTF-8: */
        "\xC3", "\xA9", "\xE6\x97", "\xF0\x9D\x92", "\xED\xA0\x80", "\xFF", "\xC0\x80", "\xC1\xA1", "\xE0\x81\xA1", "\xE0\x9F\xBF", "\xF0\x8F\xBF\xBF", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xE6\x97\xA5\xA5"};
    enum { ASCII = 29, VALID = 41, ALL = sizeof text / sizeof *text, NG = 4 };
    size_t wrong = 0, shapes = 0, matches = 0, mixed = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (size_t i = 0; i < sizeof pats / sizeof *pats; i++) {
        if (((pats[i].needs & P) && !RX_WITH_UNICODE_PERL) || ((pats[i].needs & W) && !RX_WITH_UNICODE_GENCAT)) continue;
        rx_regex *re = make(pats[i].pat, RX_BYTES), *vm = make(pats[i].pat, RX_BYTES | RX_PIKE_ONLY);
        const char *const shape = rx_describe(re).batch;
        const bool as_it_should = !strcmp(shape, RX_BATCH ? pats[i].shape : "none");
        shapes += as_it_should;
        CHECK(as_it_should || !RX_WITH_PREFILTER || !RX_WITH_LAZY_DFA);     /* those decide which words are found fast */
        if (!as_it_should) printf("%s is %s, not %s\n", pats[i].pat, shape, pats[i].shape);
        CHECK(!strcmp(rx_describe(vm).batch, "none"));
        rx_cache *c = rx_cache_new(re), *cv = rx_cache_new(vm);
        for (int k = 0; k < 400; k++) {
            char tmp[8000];
            size_t len = 0;
            const size_t want = rnd(k % 20 ? 300 : 2100);
            uint32_t gaps = k % 8 == 5 ? 3 : 0;         /* long stretches without a match: the search may jump over them */
            const uint32_t kinds = k % 4 == 0 ? ASCII : k % 4 < 3 ? VALID : ALL, few = 1 + rnd(kinds), from = rnd(kinds - few + 1);
            while (len < want) { const char *t = text[k % 3 ? rnd(kinds) : from + rnd(few)]; memcpy(tmp + len, t, strlen(t)); len += strlen(t);
                if (gaps && !rnd(12)) { gaps--; const char fill = ". xQ"[rnd(4)]; for (uint32_t z = 500 + rnd(1300); z--;) tmp[len++] = rnd(200) ? fill : "\n\xA9"[rnd(2)]; } }
            if (k % 4 == 2 && len) tmp[rnd((uint32_t)len)] = (char)0xFF;        /* just one */
            char *const hay = malloc(len + !len);
            memcpy(hay, tmp, len);
            rx_iter it = rx_iter_of(hay, len);
            if (k % 5 == 4) { it.in.start = rnd((uint32_t)len + 1); it.in.end = it.in.start + rnd((uint32_t)(len - it.in.start) + 1); }
            if (k % 50 == 49) it.in.anchored = true;
            rx_iter slow = it;
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = k % 2 ? 1 : before;
#endif
            const size_t cap = k % 3 ? 1 + rnd(k % 7 ? 80 : 400) : 64 + rnd(300), n = rnd(NG + 1);
            const bool with = k % 3 != 1;
            rx_match *const m = malloc(cap * sizeof *m);
            rx_span *const g = malloc(cap * (n + !n) * sizeof *g);
            for (bool ok = true, more = true; ok && more;) {
                const bool one = !rnd(6);               /* and now and then rx_next instead */
                const size_t got = one ? rx_next_captures(re, c, &it, m, g, n) : rx_next_batch(re, c, &it, m, cap, with ? g : NULL, n);
                more = got > 0;
                ok = got <= cap;
                mixed += one;
                for (size_t j = 0; ok && j < (got ? got : 1); j++) {
                    rx_match s = {0};
                    rx_span want_g[NG];
                    ok = rx_next_captures(vm, cv, &slow, &s, want_g, n) == (got > 0);
                    if (ok && got) ok = s.start == m[j].start && s.end == m[j].end && !m[j].pattern && (!(one || with) || !memcmp(want_g, g + j * n, n * sizeof *g));
                    matches += got > 0;
                }
                if (ok && got) ok = it.in.start >= slow.in.start && it.last_end == slow.last_end;     /* it may have looked further, for an empty one */
                if (!ok && !wrong++) printf("%s: cap %zu, n %zu, text %d of %zu bytes\n", pats[i].pat, cap, n, k, len);
            }
            if (k % 4 == 1 && !same_one_by_one(re, vm, hay, len) && !wrong++) printf("%s: one by one, text %d of %zu bytes\n", pats[i].pat, k, len);
            free(m); free(g); free(hay);
        }
        rx_cache_free(c); rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    CHECK(!wrong);
    CHECK(matches > 100000 && mixed > 1000);
    if (getenv("RX_TEST_VERBOSE")) printf("batches: %zu wrong, %zu shapes as expected, %zu matches, %zu by rx_next\n", wrong, shapes, matches, mixed);
    /* sets, and an empty cap */
    rx_regex *set;
    CHECK(!rx_compile_set((rx_str[2]){{"[a-z]+", 6}, {"[0-9]+", 6}}, 2, NULL, &set, NULL) && !strcmp(rx_describe(set).batch, "none"));
    rx_cache *c = rx_cache_new(set);
    rx_iter it = rx_iter_of("ab 12 c", 7);
    rx_match m[4];
    CHECK(rx_next_batch(set, c, &it, m, 0, NULL, 0) == 0 && it.in.start == 0);
    CHECK(rx_next_batch(set, c, &it, m, 4, NULL, 0) == 3 && m[1].pattern == 1 && m[1].start == 3 && m[2].pattern == 0 && m[2].end == 7);
    CHECK(rx_next_batch(set, c, &it, m, 4, NULL, 0) == 0);
    rx_cache_free(c);
    rx_free(set);
}

/* All matches of re in batches, against those of vm. */
static bool same_in_batches(const rx_regex *re, const rx_regex *vm, const char *text, size_t len, size_t cap, bool with)
{
    enum { N = 6 };
#if RX_BATCH
    static uint32_t turn;                       /* every other time as much as can be by masks */
    rx_masks_after = turn++ & 1 ? 1 : 16;
#endif
    char *const hay = malloc(len + !len);
    rx_match *const m = malloc(cap * sizeof *m), s;
    rx_span *const g = malloc(cap * N * sizeof *g), want[N];
    rx_cache *const c = rx_cache_new(re), *const cv = rx_cache_new(vm);
    memcpy(hay, text, len);
    rx_iter it = rx_iter_of(hay, len), slow = it;
    bool ok = true;
    for (size_t got = 1; ok && got;) {
        got = rx_next_batch(re, c, &it, m, cap, with ? g : NULL, N);
        for (size_t j = 0; ok && j < got; j++)
            ok = rx_next_captures(vm, cv, &slow, &s, want, N) && s.start == m[j].start && s.end == m[j].end && (!with || !memcmp(want, g + j * N, sizeof want));
    }
    ok = ok && !rx_next(vm, cv, &slow, &s) && same_one_by_one(re, vm, text, len);
    rx_cache_free(c); rx_cache_free(cv);
    free(m); free(g); free(hay);
#if RX_BATCH
    rx_masks_after = 16;
#endif
    return ok;
}

/* What other seeds have found. A word that can be a shorter one, then a run that has to give a character back only after the shorter one. */
static void found_by_chance(void)
{
    static const struct { const char *p, *text; } v[] = {{"(?:ab|a)[a-z]*[a-z]+ \\.", "ab ."}, {"(?:ab|a)b*[^.]+\\. ", "ab. "}, {"(?:ab|a|abc)[a-z]*[^ ]+ \\.", "abc . ab . a ."}, {"(ab|a)([a-z]*)([a-z]+) \\.", "xab . ab abc . ab ."},
        /* and one that begins where the match before ended within a character */
        {"[\\x{e9}a]+(b)(?-u:[^b]){1,3}", "abca\xC3\xA9" "b  \xC3\xA9" "ab a\xC3\xA9\xC3\xA9" "ab"},
        {"(x[a-]{3})?a-", "xa-aa-  xa-a- a-xa-aa- "}, {"(?:[a-c]([0-9]{1,2}) )?[0-9]+", "a12 345 6 b7 c8 9 "}, {"x(?:a{2}b[ab]?)*c", "xaabaabc xaabbaabac xc "},
        /* lines: a word that the runs cannot have all of, so that a later one is taken; and an optional part that is longer than an attempt may be */
        {"(?m)^[^1\\n]*(?:b1|aa)[^1\\n]*", "aab1 aa\nb1aab1\n"}, {"(?m)^(a[^-]*-)?([ab])", "a                                                        -b-\nb\nab\n"}};
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        rx_regex *re = make(v[i].p, RX_BYTES), *vm = make(v[i].p, RX_BYTES | RX_PIKE_ONLY);
        for (int k = 0; k < 40; k++) {              /* over and over, as masks are only used after a block */
            char text[4000];
            size_t len = 0;
            const size_t one = strlen(v[i].text);
            for (int n = k < 20 ? 1 : 30; n--; len += one) memcpy(text + len, v[i].text, one);
#if RX_BATCH
            const uint32_t line = rx_long_line;
            if (k & 1) rx_long_line = 30;
#endif
            CHECK(same_in_batches(re, vm, text, len, 1 + rnd(20), k & 2));
#if RX_BATCH
            rx_long_line = line;
#endif
        }
        rx_free(re); rx_free(vm);
    }
}
/* What random texts seldom have, at every place in a block: something that is not UTF-8 by itself, and matches right after a long gap. */
static void batch_places(void)
{
    enum { P = 1 };
    static const char *const piece[] = {"\xC3", "\xA9", "\xC0\x80", "\xC1\xBF", "\xE6\x97", "\xE0\x80\x80", "\xE0\x9F\xBF", "\xED\xA0\x80", "\xED\xBF\xBF", "\xF0\x9D\x92", "\xF0\x80\x80\x80", "\xF0\x8F\xBF\xBF",
        "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF", "\xC3\xA9\xA9", "\xE6\x97\xA5\x80", /* and that is: */ "\xC2\x80", "\xE0\xA0\x80", "\xED\x9F\xBF", "\xEE\x80\x80", "\xF0\x90\x80\x80", "\xF4\x8F\xBF\xBF"};
    static const struct { const char *pat, *gap, *then; int needs; } after[] = {
        {"[a-z]+=[a-z]+", "ab. ", "key=val x", 0}, {"[a-z]+=[a-z]+", "ab. ", "key=val", 0}, {"[a-z]+=[a-z]+", "", "key=val", 0}, {"[a-z]+", "", "key", 0}, {"z+", "ab ", "zz", 0}, {"[a-z]{3,}", "", "ab                                                                                                                                cd", 0}, {"[A-Z][a-z]{3,}", "", "Abc                                                                                                                                de", 0},
        {"[\xD0\xB0-\xD1\x80" "a][\xD0\x80-\xD3\xBF]", "", "- a\xD1\x81", 0},
        {"\"[a\xE4\xB8\x80-\xE9\xBF\xBF]*\"", "", "\"a\"          \xE6\x97\xA5                                                              \"\xA9\" \"a\"", 0}, {"z+", "ab ", "zz.z", 0}, {"x[a-z]+", "ab ", "xab x", 0}, {"x([a-z]*)", "ab ", "xx-xa", 0}, {"[A-Z][a-z]{2,}", "ab Ab ", "ABcdEfg", 0}, {"[A-Z][a-z]{2,}", "", "Abc", 0}, {"[A-Z][a-z]*", "", "AAbA", 0},
        {"[a-z]{4,}", "abc abcd ", "abcd", 0}, {"[a-z]{3,4}", "ab abcdefghijk ", "abcdefg", 0}, {"[a-z.]{64,}", "", "-abc", 0}, {"\\w{3,}", "\xC3\xA9\xC3\xA9 a\xC3\xA9\xD1\x81 ", "\xE6\x97\xA5\xE6\x97\xA5 \xE6\x97\xA5\xE6\x97\xA5\xE6\x97\xA5", P}, {"\\w{2,3}", "\xE6\x97\xA5\xD1\x81" "ab ", "\xD1\x81\xD1\x81\xD1\x81\xD1\x81", P},
        {"\"\\w+\"", "\"\xE2\x80\x94\" ", "\"\xE6\x97\xA5\"\"\"a\"", P}, {"<[a-z]+>", "ab ", "<><<a><a", 0}, {"\\w\\d", "\xE6\x97\xA5" "a. ", "\xE6\x97\xA5" "1a2", P}, {"\\w\\d", ".- ", "\xE6\x97\xA5" "1a2 b3", P}, {"\\d{2}-\\d{2}", "", "20-26", P}, {"[a-z]+", "ab. ", "key", 0}, {"\\d{2}-\\d{2}", "1 a", "20-26", P}, {"\\w+=\\w+", "ab. ", "\xC3\xA9t\xC3\xA9=\xE6\x97\xA5 x", P}, {"\\w+=\\w+", "a\xC3\xA9 .", "=b c=d", P},
        {"(\\d{4})-(\\d{2})", "1 a", "2026-07-01", P}, {"\\d{4}-\\d{2}", ". a", "\xD9\xA3\xD9\xA3\xD9\xA3\xD9\xA3-07 2026-08", P}, {"\\d{4}-\\d{2}", ". a", "2\xD9\xA3" "26-07", P},
        {"\\{([^{}]*)\\}", "a} ", "{b}{{c}", 0}, {"\"[^\"]*\"", "ab ", "\"a\"\"b\" \"", 0}, {"[\xCE\xB1-\xCF\x89]+", "\xE6\x97\xA5.", "\xCE\xB1\xCE\xB2\xE6\x97\xA5\xCF\x89", 0}};
    static const char *const quoted[] = {"\"[^\"]*\"", "\"[^\"\\n]*\"", "<([^>]*)>"};
    size_t wrong = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
    for (int wide = 0; wide < 2; wide++) {
        rx_avx2_known = wide ? before : 1;
#endif
        for (size_t q = 0; q < 3; q++) {
            rx_regex *re = make(quoted[q], RX_BYTES), *vm = make(quoted[q], RX_BYTES | RX_PIKE_ONLY);
            for (size_t b = 0; b < sizeof piece / sizeof *piece; b++) for (int pad = 0; pad < 68; pad++) {
                char text[160];
                const char o = q == 2 ? '<' : '"', c = q == 2 ? '>' : '"';
                const int len = snprintf(text, sizeof text, "%*s%cab%scd%c %cef%c", pad, "", o, piece[b], c, o, c);
                if (!same_in_batches(re, vm, text, (size_t)len, 64, q == 2) && !wrong++) printf("%s: piece %zu after %d\n", quoted[q], b, pad);
            }
            rx_free(re); rx_free(vm);
        }
        for (size_t i = 0; i < sizeof after / sizeof *after; i++) {
            if ((after[i].needs & P) && !RX_WITH_UNICODE_PERL) continue;
            rx_regex *re = make(after[i].pat, RX_BYTES), *vm = make(after[i].pat, RX_BYTES | RX_PIKE_ONLY);
            for (size_t pad = 0; pad < 68; pad++) {
                char text[1200];
                size_t len = 0;
                memset(text, '.', pad);
                for (len = pad; *after[i].gap && len < pad + 1000; len += strlen(after[i].gap)) memcpy(text + len, after[i].gap, strlen(after[i].gap));
                memcpy(text + len, after[i].then, strlen(after[i].then));
                len += strlen(after[i].then);
                if (!same_in_batches(re, vm, text, len, 64 + pad, pad & 1) && !wrong++) printf("%s: after a gap, %zu\n", after[i].pat, pad);
            }
            rx_free(re); rx_free(vm);
        }
#if RX_BATCH && RX_WITH_AVX2
    }
    rx_avx2_known = before;
#endif
    /* where the engines take over after a character that is not ASCII, and stop again */
    rx_regex *re = make("[a-z\xC3\xA9][0-9]", 0), *vm = make("[a-z\xC3\xA9][0-9]", RX_PIKE_ONLY);
    for (size_t at = 2; at < 1100; at++) {
        char text[1200];
        memset(text, '-', sizeof text);
        memcpy(text, "\xC3\xA9", 2);
        memcpy(text + at, "a1", 2);
        if (!same_in_batches(re, vm, text, sizeof text, 64, at & 1) && !wrong++) printf("after the engines: %zu\n", at);
    }
    rx_free(re); rx_free(vm);
    /* more at once than it keeps the middles of */
    char many[4 * 1500];
    for (size_t i = 0; i < sizeof many; i++) many[i] = "a=b "[i & 3];
    re = make("([a-z]+)=([a-z]+)", 0), vm = make("([a-z]+)=([a-z]+)", RX_PIKE_ONLY);
    CHECK(same_in_batches(re, vm, many, sizeof many, 1000, true));
    rx_free(re); rx_free(vm);
    /* from an HIR that is gone by then */
    static const char greek[] = "[\xCE\xB1-\xCF\x89]+";
    rx_syntax *s;
    CHECK(!rx_syntax_parse(greek, strlen(greek), NULL, &s, NULL));
    const rx_hir *h = rx_syntax_hir(s);
    CHECK(!rx_compile_hir(&h, 1, NULL, &re, NULL));
    rx_syntax_free(s);
    vm = make(greek, RX_PIKE_ONLY);
    CHECK(same_in_batches(re, vm, "\xCE\xB1\xCE\xB2 \xCF\x89\xE6\x97\xA5", 10, 64, false));
    rx_free(re); rx_free(vm);
    static const char row[] = "[\xCE\xB1-\xCF\x89]+-[\xCE\xB1-\xCF\x89]+=";
    CHECK(!rx_syntax_parse(row, strlen(row), NULL, &s, NULL));
    h = rx_syntax_hir(s);
    CHECK(!rx_compile_hir(&h, 1, NULL, &re, NULL));
    rx_syntax_free(s);
    char *const again = malloc(4000);           /* most likely where that was */
    memset(again, 0xFF, 4000);
    vm = make(row, RX_PIKE_ONLY);
    CHECK(same_in_batches(re, vm, "\xCE\xB1\xCE\xB2-\xCF\x89\xCF\x89= \xCE\xB1-\xCF\x89=", 17, 64, false));
    free(again);
    rx_free(re); rx_free(vm);
    CHECK(!wrong);
}

/* ---- memory --------------------------------------------------------------------------------- */

/* Caches start small and grow with what the text asks for, but not beyond what they may have. */
static void sizes(void)
{
    char text[20000];
    for (size_t i = 0; i < sizeof text; i++) text[i] = "abcdefgh0123 .\n"[rnd(15)];
    static const struct { const char *p; size_t cache, before, after; } v[] = {
        {"foo", 0, RX_WITH_PREFILTER ? 6000 : 40000, RX_WITH_PREFILTER ? 6000 : 60000}, {"[0-9]+", 0, 40000, 60000}, {"[a-z]+ing", 0, 40000, 60000}, {"[a-h]*c[a-h0-9]{12}x", 0, 40000, 5 << 20}, {"[a-h]*c[a-h0-9]{12}x", 30000, 40000, 100000},
        {"[a-h]*c[a-h0-9]{6}x", 0, 40000, 200000}};       /* some hundred states, so more if any are there twice */
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        rx_regex *re;
        CHECK(!rx_compile(v[i].p, strlen(v[i].p), &(rx_options){.dfa_cache = v[i].cache}, &re, NULL));
        rx_cache *c = rx_cache_new(re);
        const size_t before = rx_cache_memory(re, c);
        all_matches(re, c, text, sizeof text);
        CHECK(before < v[i].before && rx_cache_memory(re, c) < v[i].after && rx_cache_memory(re, c) >= before);
        rx_cache_free(c);
        rx_free(re);
    }
    /* more alternatives at once than the backtracker has room for at first */
    char p[2000];
    size_t n = 0;
    for (int i = 0; i < 150; i++) n += (size_t)snprintf(p + n, sizeof p - n, "%s[ab]%d[c-e]?", i ? "|" : "", i);
    rx_regex *back = make(p, RX_NO_DFA | RX_NO_ONEPASS), *pike = make(p, RX_PIKE_ONLY);
    rx_cache *c = rx_cache_new(back), *cp = rx_cache_new(pike);
    for (size_t i = 0; i < 200; i++) {
        char hay[8];
        const size_t len = (size_t)snprintf(hay, sizeof hay, "%c%u%c", (int)('a' + rnd(3)), rnd(160), (int)('b' + rnd(3)));
        CHECK(all_matches(back, c, hay, len) == all_matches(pike, cp, hay, len));
    }
    rx_cache_free(c); rx_cache_free(cp);
    rx_free(back); rx_free(pike);
}

#ifdef RX_GUARD
/* When memory runs out, compiling says so or does without, and searches find the same some other way. */
static void out_of_memory(void)
{
    static const struct { const char *p; uint32_t flags; } v[] = {
        {"[a-h]*c[a-h0-9]{5}x?", 0}, {"[0-9]+foo", 0}, {"foo|bar", 0}, {"([0-9]+)-([0-9]+)", 0}, {"(a|ab)(c|bcd)*", RX_NO_ONEPASS}, {"(a*)(a|b|c|d)*(b?)", RX_NO_DFA}, {"[a-z]+foo[0-9]+", 0},
        {"\\w+\\s+\\w", 0}, {"(?i)session|b[^a]*c", 0}, {"a[b-d]+|ab|[0-9]+b", RX_MATCH_ALL}, {"[a-c]+[0-9]", RX_FULL_DFA}, {"\\w{2}\\b", RX_SHRINK}, {"[a-h]*[a-z -]{90,200}x", 0}, {"[a-h]*c[a-h0-9]{3}[^c]*x?", 0}};
    char hay[1500];
    for (size_t i = 0; i < sizeof hay; i++) hay[i] = "abcdefgh0123 -\n"[rnd(15)];
    memcpy(hay + 700, "abcfoo12 12foo", 14);
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        rx_regex *re = make(v[i].p, v[i].flags);
        rx_cache *c = rx_cache_new(re);
        const size_t want = all_matches(re, c, hay, sizeof hay);
        rx_cache_free(c);
        size_t bad_search = 0, bad_compile = 0, failed = 0;
        for (guard_all = 0; guard_all < 2; guard_all++) {
            for (long n = 0;; n++) {                    /* until there are no more allocations than that */
                c = rx_cache_new(re);
                guard_left = n;
                bad_search += all_matches(re, c, hay, sizeof hay) != want;
                const bool more = guard_all ? guard_left == 0 : guard_left < 0;
                guard_left = -1;
                bad_search += all_matches(re, c, hay, sizeof hay) != want;     /* and it can still be used */
                rx_cache_free(c);
                if (!more) break;
                failed++;
            }
            for (long n = 0;; n++) {
                rx_regex *other = NULL;
                const long live = guard_live();
                guard_left = n;
                const rx_status e = rx_compile(v[i].p, strlen(v[i].p), &(rx_options){.flags = v[i].flags}, &other, NULL);
                c = e ? NULL : rx_cache_new(other);
                const bool more = guard_all ? guard_left == 0 : guard_left < 0;
                guard_left = -1;
                bad_compile += e && e != RX_E_NOMEM;
                if (c) bad_compile += all_matches(other, c, hay, sizeof hay) != want;
                rx_cache_free(c);
                if (!e) rx_free(other);
                bad_compile += guard_live() != live;
                if (!more) break;
                failed++;
            }
        }
        guard_all = 0;
        CHECK(!bad_search && !bad_compile && failed > 10);
        if (bad_search || bad_compile) printf("  %s: %zu searches, %zu compiles\n", v[i].p, bad_search, bad_compile);
        rx_free(re);
    }
    /* a set that is dealt into groups in the middle of a search */
    static const char *const set[] = {"a.*b", "b.*c", "c.*d", "d.*e", "e.*f", "f.*g", "g.*h", "h.*a", "0.*1", "(1).*2", "2.*3", "a.{3}0"};
    enum { N = sizeof set / sizeof *set };
    rx_str str[N];
    for (size_t i = 0; i < N; i++) str[i] = (rx_str){set[i], strlen(set[i])};
    for (int all = 0; all < 2; all++) {
        rx_regex *re;
        uint8_t w[N];
        const rx_input in = rx_input_of(hay, sizeof hay);
        CHECK(!rx_compile_set(str, N, &(rx_options){.flags = all ? RX_MATCH_ALL : 0, .dfa_cache = 4096}, &re, NULL));
        rx_cache *c = rx_cache_new(re);
#define ASK() (all ? rx_which(re, c, &in, w) : all_matches(re, c, hay, sizeof hay))
        const size_t want = ASK();
        CHECK(want && (!RX_WITH_LAZY_DFA || rx_cache_groups(c)));
        rx_cache_free(c);
        size_t wrong = 0, failed = 0;
        const long live = guard_live();
        for (guard_all = 0; guard_all < 2; guard_all++)
            for (long n = 0;; n++) {
                c = rx_cache_new(re);
                guard_left = n;
                wrong += ASK() != want;
                const bool more = guard_all ? guard_left == 0 : guard_left < 0;
                guard_left = -1;
                wrong += ASK() != want;
                rx_cache_free(c);
                if (!more) break;
                failed++;
            }
#undef ASK
        guard_all = 0;
        CHECK(!wrong && guard_live() == live && (!RX_WITH_LAZY_DFA || failed > 60));
        rx_free(re);
    }
}
#endif

/* ---- escaping ------------------------------------------------------------------------------- */

static void escaping(void)
{
    /* with the tables, and without */
    static const struct { const char *raw, *full, *bare; } v[] = {
        {"a b\t\x01\x1B'", "a b\\t\\x01\\u{1b}\\'", "a b\\t\\x01\\u{1b}\\'"},
        {"\xC2\x80", "\\u{80}", "\\u{80}"},                             /* a control character */
        {"\xC3\xA9", "\xC3\xA9", "\\u{e9}"},
        {"e\xCC\x81", "e\\u{301}", "e\\u{301}"},                        /* a combining accent */
        {"\xC2\xA0", "\\u{a0}", "\\u{a0}"},                             /* a space, but not the space */
        {"\xE2\x80\x8B\xEF\xBB\xBF", "\\u{200b}\\u{feff}", "\\u{200b}\\u{feff}"},
        {"\xE2\x80\xA8", "\\u{2028}", "\\u{2028}"},
        {"\xE3\x85\xA4\xEF\xBE\x9E", "\\u{3164}\xEF\xBE\x9E", "\\u{3164}\\u{ff9e}"},      /* a filler that shows nothing; a mark that has its own place */
        {"\xEE\x80\x80", "\\u{e000}", "\\u{e000}"},                     /* private use */
        {"\xCD\xB8", "\\u{378}", "\\u{378}"},                           /* not assigned */
        {"\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80", "\\u{1f600}"},
        {"\xF4\x8F\xBF\xBF", "\\u{10ffff}", "\\u{10ffff}"},
        {"\xF0\x9F\x98", "\\xf0\\x9f\\x98", "\\xf0\\x9f\\x98"}};
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        rx_buf b = {0};
        const char *want = RX_WITH_UNICODE_GENCAT && RX_WITH_UNICODE_BOOL ? v[i].full : v[i].bare;
        CHECK(rx_show_bytes(v[i].raw, strlen(v[i].raw), &b) && b.len == strlen(want) + 2 && b.ptr[0] == '"' && !memcmp(b.ptr + 1, want, b.len - 2) && b.ptr[b.len - 1] == '"');
        free(b.ptr);
    }
}

/* ---- what no longer comes from the C library, or a table ------------------------------------ */

static int order(const rx_literal *a, const rx_literal *b)
{
    const int c = memcmp(a->ptr, b->ptr, a->len < b->len ? a->len : b->len);
    return c ? c : a->len != b->len ? (a->len < b->len ? -1 : 1) : a->exact - b->exact;
}
static void own(void)
{
    for (size_t round = 0; round < 300; round++) {
        rx_seq *s = rx_seq_new();
        size_t n = round % 40, before[2] = {0}, after[2] = {0};
        for (size_t i = 0; i < n; i++) {
            char text[4];
            for (size_t k = 0; k < 4; k++) text[k] = (char)('a' + rnd(3));
            CHECK(rx_seq_push(s, text, rnd(5), rnd(2)));
        }
        n = s->n;                       /* neighbours that are the same count once */
        for (size_t i = 0; i < n; i++) { before[0] += s->v[i].len * 7 + s->v[i].exact; for (size_t k = 0; k < s->v[i].len; k++) before[1] += s->v[i].ptr[k] * (k + 1); }
        rx_seq_sort(s);
        bool sorted = s->n == n;
        for (size_t i = 0; i < n; i++) {
            after[0] += s->v[i].len * 7 + s->v[i].exact;
            for (size_t k = 0; k < s->v[i].len; k++) after[1] += s->v[i].ptr[k] * (k + 1);
            sorted = sorted && (!i || order(&s->v[i - 1], &s->v[i]) <= 0);
        }
        CHECK(sorted && before[0] == after[0] && before[1] == after[1]);
        rx_seq_free(s);
    }
    /* what (?x) skips is what has White_Space */
    rx_ranges r = {0};
    size_t wrong = 0, i = 0;
    if (!RX_WITH_UNICODE_BOOL) return;
    CHECK(!rx_unicode_class("White_Space", NULL, &r) && r.n == 10 && r.v[r.n - 1].hi == 0x3000);
    for (uint32_t cp = 0x80; cp < 0x3100; cp++) {
        while (i < r.n && r.v[i].hi < cp) i++;
        const bool space = i < r.n && r.v[i].lo <= cp;
        char p[8] = "a";
        size_t n = 1;
        if (cp < 0x800) p[n++] = (char)(0xC0 | cp >> 6);
        else { p[n++] = (char)(0xE0 | cp >> 12); p[n++] = (char)(0x80 | (cp >> 6 & 63)); }
        p[n++] = (char)(0x80 | (cp & 63));
        rx_syntax *s;
        const bool ok = !rx_syntax_parse(p, n, &(rx_options){.flags = RX_EXTENDED}, &s, NULL);
        wrong += !ok || (rx_syntax_hir(s)->minlen == 1) != space;
        rx_syntax_free(s);
    }
    CHECK(!wrong);
    free(r.v);
}

/* ---- messages ------------------------------------------------------------------------------- */

typedef struct { char text[20000]; size_t n, debug, trace; } heard;
static void hear(void *user, rx_log_level level, const char *message)
{
    heard *h = user;
    if (level == RX_LOG_DEBUG) h->debug++; else h->trace++;
    h->n += (size_t)snprintf(h->text + h->n, h->n < sizeof h->text ? sizeof h->text - h->n : 0, "%s\n", message);
}

static void messages(void)
{
    static heard h;
    const bool there = rx_set_logger(hear, &h, RX_LOG_DEBUG);
    CHECK(there == RX_WITH_LOGGING);
    rx_regex *re = make("[0-9]+foo", 0);
    rx_cache *c = rx_cache_new(re);
    rx_input in = rx_input_of("a 7foo", 6);
    rx_match m;
    CHECK(rx_find(re, c, &in, &m) && m.start == 2);
    CHECK(there ? h.debug > 3 && !h.trace : !h.debug && !h.trace);
    if (there) {
        CHECK(strstr(h.text, "pattern 0: [0-9]+foo\n") && strstr(h.text, "forward NFA compiled: ") && strstr(h.text, "using the ") && strstr(h.text, "cache made: "));
        if (RX_WITH_PREFILTER && RX_WITH_LAZY_DFA) CHECK(strstr(h.text, "using the reverse suffix strategy, prefilter: memmem, DFA: lazy\n") != NULL);
        rx_set_logger(hear, &h, RX_LOG_TRACE);
        const size_t before = h.debug;
        CHECK(rx_find(re, c, &in, &m) && h.trace > 0 && h.debug == before && strstr(h.text, "searching 0..6 "));
        rx_regex *none;
        char pattern[3000];
        memset(pattern, 'a', sizeof pattern);
        pattern[2999] = '(';
        h.n = 0;
        CHECK(rx_compile(pattern, sizeof pattern, NULL, &none, NULL) == RX_E_GROUP_UNCLOSED && h.n > 1000 && h.n < 1300 && strstr(h.text, "failed: unclosed group\n"));
        CHECK(strstr(h.text, "pattern 0: ") && strcspn(strstr(h.text, "pattern 0: "), "\n") == 11 + 1000);       /* cut there */
        h.n = 0;
        CHECK(!rx_compile("ab|cdNOT THIS", 5, NULL, &none, NULL) && strstr(h.text, "pattern 0: ab|cd\n"));
        rx_free(none);
        rx_set_logger(hear, &h, RX_LOG_OFF);
        const size_t all = h.debug + h.trace;
        CHECK(rx_find(re, c, &in, &m) && h.debug + h.trace == all);
        rx_set_logger(NULL, NULL, RX_LOG_TRACE);
        CHECK(rx_find(re, c, &in, &m) && h.debug + h.trace == all);
    }
    rx_cache_free(c);
    rx_free(re);
}

/* Groups found in one pass, sets with literals to look for, and whether there is a match at all: against the Pike VM. */
static size_t some_text(char *hay, size_t cap, const char *const *bits, size_t nbits)
{
    const size_t want = rnd((uint32_t)cap - 40);
    size_t n = 0;
    while (n < want) {
        const char *b = bits[rnd((uint32_t)nbits)];
        for (size_t k = rnd(4) ? 1 : 1 + rnd(40); k > 0 && n < want; k--) { memcpy(hay + n, b, strlen(b)); n += strlen(b); }
    }
    return n;
}
static void groups_and_sets(void)
{
    static const char *const caps[] = {"([a-z]+)=([a-z]*)", "(\\d{2})-(\\d+)", "\"([^\"]*)\"", "(x)?(y)z", "([a-z]+) ([a-z]+)", "\\b(q+)(x|y)\\b", "(?m)^([a-z]+)$", "^(x*)([a-z]*)", "(x+)(?:\\d(y))?", "(a)|(b)c|(\\d+)$",
                                       "zq([^z]*)z", "([xy]{3,})(\\d)", "(x|\\d*)y(q)?", "(?-u:([a-z]{2}))\\B", "(\\d+)(?:-(\\d+))?(?:-(\\d+))?\\b", "([a-z\\d ]+)=", "([^ ]) ", "\\b(error|warn)\\b", "(x*)(y)?"};
    static const char *const bits[] = {"q", "x", "y", "z", "a", "b", "c", "=", "-", " ", "\n", "1", "27", "\"", "zq", "xy", "\xC3\xA9", "timeout", "error", "warn"};
    static const char *const sets[][5] = {{"timeout", "error[a-z]*x", "warn(ing)?", "zq.*z"}, {"zqx", "timeouty"}, {"x[^y]*y", "y[^z]*z", "zq"}, {"\\bwarn\\b", "error\\b.*q", "q\\B."}, {"error|warn", "timeout$", "(?m)warn$"},
                                          {"[a-z]+=", "\\d+-", "x*", "warn"}, {"x?", "[^x]{3,}y"}, {"^x", "^timeout.*y", "^[a-z]+$"}, {"\xC3\xA9+x", "\xC3\xA9.*y", "\"[^\"]*\""}, {"q", "qq+", "q.q", "qx*\\d"}, {"\\bwarn\\b", "timeout\\b", "\\Berror"}};
    char hay[640];
    size_t wrong = 0, found = 0, set_hits = 0;
    for (size_t i = 0; i < 2 * sizeof caps / sizeof *caps; i++) {
        rx_regex *re[2] = {NULL, NULL};
        const uint32_t flags = i % 2 ? RX_BYTES | RX_NO_UNICODE : 0;
        const char *p = caps[i / 2];
        if (rx_compile(p, strlen(p), &(rx_options){.flags = flags}, &re[0], NULL) || rx_compile(p, strlen(p), &(rx_options){.flags = flags | RX_PIKE_ONLY}, &re[1], NULL)) { rx_free(re[0]); continue; }
        rx_cache *c[2] = {rx_cache_new(re[0]), rx_cache_new(re[1])};
        for (size_t t = 0; t < 500; t++) {
            const size_t n = some_text(hay, t % 3 ? 80 : sizeof hay, bits, sizeof bits / sizeof *bits);
            if (t % 40 == 0) { rx_cache_free(c[0]); c[0] = rx_cache_new(re[0]); }       /* it may have stopped trying */
            rx_iter it[2] = {rx_iter_of(hay, n), rx_iter_of(hay, n)};
            if (t % 5 == 0) for (int k = 0; k < 2; k++) { it[k].in.start = n / 6; it[k].in.end = n - n / 5; it[k].in.anchored = t % 10 == 0; }
            for (;;) {
                rx_match m[2];
                rx_span g[2][4];
                const bool r = rx_next_captures(re[1], c[1], &it[1], &m[1], g[1], 4);
                if (rx_next_captures(re[0], c[0], &it[0], &m[0], g[0], 4) != r || (r && (m[0].start != m[1].start || m[0].end != m[1].end || memcmp(g[0], g[1], sizeof g[0])))) {
                    if (!wrong++) printf("%s, flags %u, text %zu\n", p, (unsigned)flags, t);
                    break;
                }
                if (!r) break;
                found++;
            }
            wrong += rx_is_match(re[0], c[0], hay, n) != rx_is_match(re[1], c[1], hay, n);
        }
        for (int k = 0; k < 2; k++) { rx_cache_free(c[k]); rx_free(re[k]); }
    }
    CHECK(!wrong && found > 10000);
    for (size_t i = 0; i < 4 * sizeof sets / sizeof *sets; i++) {
        rx_str p[5];
        size_t np = 0;
        for (; np < 5 && sets[i / 4][np]; np++) p[np] = (rx_str){sets[i / 4][np], strlen(sets[i / 4][np])};
        const uint32_t flags = RX_MATCH_ALL | (i % 2 ? RX_BYTES | RX_NO_UNICODE : 0);
        rx_regex *re[2] = {NULL, NULL};
        if (rx_compile_set(p, np, &(rx_options){.flags = flags, .dfa_cache = i % 4 / 2}, &re[0], NULL) || rx_compile_set(p, np, &(rx_options){.flags = flags | RX_PIKE_ONLY}, &re[1], NULL)) { rx_free(re[0]); continue; }
        rx_cache *c[2] = {rx_cache_new(re[0]), rx_cache_new(re[1])};
        for (size_t t = 0; t < 700; t++) {
            const size_t n = some_text(hay, t % 3 ? 60 : sizeof hay, bits, sizeof bits / sizeof *bits);
            rx_input in = rx_input_of(hay, n);
            uint8_t w[2][5] = {{0}};
            if (t % 5 == 0) { in.start = n / 6; in.end = n - n / 5; in.anchored = t % 10 == 0; }
            const size_t k0 = rx_which(re[0], c[0], &in, w[0]), k1 = rx_which(re[1], c[1], &in, w[1]);
            if (k0 != k1 || memcmp(w[0], w[1], np)) { if (!wrong++) printf("set %zu, flags %u, text %zu\n", i / 4, (unsigned)flags, t); }
            set_hits += k1;
            in.earliest = true;                         /* any one will do */
            const size_t any = rx_which(re[0], c[0], &in, w[0]);
            uint8_t w1[5];
            wrong += (any > 0) != (k1 > 0) || (rx_which(re[1], c[1], &in, w1) > 0) != (k1 > 0);
            for (size_t k = 0; k < np; k++) wrong += w[0][k] && !w[1][k];
        }
        for (int k = 0; k < 2; k++) { rx_cache_free(c[k]); rx_free(re[k]); }
    }
    CHECK(!wrong && set_hits > 10000);
    /* one empty match, and that inside a codepoint: it does not count */
    for (int k = 0; k < 2; k++) {
        const rx_str p[2] = {{"(?-u:\\B)", 8}, {"zzz", 3}};
        const uint32_t flags = k ? RX_PIKE_ONLY : 0;
        rx_regex *re = make("(?-u:\\B)", flags), *set;
        CHECK(!rx_compile_set(p, 2, &(rx_options){.flags = flags | RX_MATCH_ALL}, &set, NULL));
        rx_cache *c = rx_cache_new(re), *cs = rx_cache_new(set);
        uint8_t w[2];
        rx_input in = rx_input_of("a\xC3\xA9" "a", 4);
        CHECK(!rx_is_match(re, c, in.hay, 4) && !rx_which(set, cs, &in, w));
        in.end = 2;
        CHECK(!rx_which(set, cs, &in, w));
        CHECK(rx_is_match(re, c, "a\xC3\xA9", 3) && rx_is_match(re, c, "aa", 2));
        rx_cache_free(c); rx_cache_free(cs);
        rx_free(re); rx_free(set);
    }
    /* `earliest` stops at the first */
    for (int k = 0; k < 2; k++) {
        const rx_str p[3] = {{"warn", 4}, {"timeout", 7}, {"q+", 2}};
        rx_regex *set;
        CHECK(!rx_compile_set(p, 3, &(rx_options){.flags = RX_MATCH_ALL | (k ? RX_PIKE_ONLY : 0)}, &set, NULL));
        rx_cache *c = rx_cache_new(set);
        uint8_t w[3];
        rx_input in = rx_input_of("ab timeout warn qq", 18);
        CHECK(rx_which(set, c, &in, w) == 3);
        in.earliest = true;
        CHECK(rx_which(set, c, &in, w) == 1 && !w[0] && w[1] && !w[2]);
        rx_cache_free(c);
        rx_free(set);
    }
}

/* A few words: every place in a block, with what decides between them and the letters that (?i) adds. */
enum { ONLY_WORDS, PHRASES, CHAINS };
static void words_and(const char *shape, int kind)
{
    const bool phrases = kind != ONLY_WORDS;
    typedef struct { const char *pat; bool is; int needs; } example;
    enum { P = 1, B = 2, F = 4 };                       /* as in teams() */
    static const example words[] = {
        {"ab", 1, 0}, {"aba", 1, 0}, {"a", 1, 0}, {"(ab)", 1, 0}, {"((aba|b))", 1, 0}, {"a|ab|b", 1, 0}, {"ab|a|bab", 1, 0}, {"foo|foobar", 1, 0}, {"foobar|foo", 1, 0}, {"abs?", 1, 0}, {"abs??", 1, 0}, {"(?:ab)?a", 1, 0}, {"(?:ab){2}", 1, 0},
        {"abab|bab|ab|bbb|aaa|sa|ka|k_", 1, 0}, {"a[bs]k", 1, 0}, {"[ab][sk]a", 1, 0}, {"aaaaaaaaaaaaaaaa", 1, 0}, {"aaaaaaaaaaaaaaaaa", 1, 0}, {"a{32}", 1, 0}, {"a{31}b|ab", 1, 0}, {"\xC3\xA9", 1, 0}, {"a\xC3\xA9|\xC3\xA9", 1, 0}, {" a|- ", 1, 0},
        {"\\bab\\b", 1, B}, {"\\bab", 1, B}, {"ab\\b", 1, B}, {"(?-u:\\b)ab(?-u:\\b)", 1, 0}, {"(?-u:\\b)a\\b", 1, B}, {"\\b(?:foo|foobar)\\b", 1, B}, {"\\b(foobar|foo|a)\\b", 1, B}, {"\\babs?\\b", 1, B}, {"\\babs??\\b", 1, B},
        {"(?i)ab", 1, F}, {"(?i)ask", 1, F}, {"(?i)s", 1, F}, {"(?i)k", 1, F}, {"(?i)ab|sab|k", 1, F}, {"(?i)abs|ab", 1, F}, {"(?i)ab|abs", 1, F}, {"(?i)\\bas\\b", 1, F | B}, {"(?i)\\b(?:a|ask|b)\\b", 1, F | B}, {"(?i-u)ask|b", 1, 0}, {"a(?i)s_-", 1, F}, {"(?i)a{16}s", 1, F}, {"(?i)s?a", 1, F}, {"a\\x00|b", 1, 0}, {"b\\x00", 1, 0}, {"(?i)as?|b", 1, F}, {"[aA\xC5\xBF]", 0, 0}, {"(?i)b[k-]", 0, F},
        {"\\bab\\B", 0, B}, {"\\b-ab", 0, B}, {"ab-\\b", 0, B}, {"\\b\\bab", 0, B}, {"^ab", 0, 0}, {"ab$", 0, 0}, {"a?", 0, 0}, {"a|", 0, 0}, {"a{33}", 0, 0}, {"[a-i]a", 0, 0}, {"a(b)", 0, 0}, {"(a)|b", 0, 0}, {"aa|ab|ac|ad|ae|af|ag|ah|ai", 1, 0}, {"[a-h][a-h]", 1, 0}, {"(?i)a|ab|abs|abk|sab|kab|ks|sk|bk|bs", 1, F}, {"\\b(?:a|ab|abs|s|sa|b|ba|bab|k|foo)\\b", 1, B}, {"(?i)\xC3\xA9", 0, F}, {"[s\xC5\xBF]", 0, 0}};
    static const example chains[] = {
        {"ab=(\\w+) b=(\\w+)", 1, P}, {"(\\w+)<(\\w+)>", 1, P}, {"\\w+<\\w+>ab", 1, P}, {"[ab]+-[ab]+-[0-9]+", 1, 0}, {"[0-9]{2}-[0-9]{2} ab", 1, 0}, {"\\w{2}-\\w{2,3}-", 1, P}, {"ab[a-c]{2,}", 1, 0}, {"ab\\w{2,5}-", 1, P}, {"a(\\w{2})(\\w+)-", 1, P}, {"ab(?s:.{3})-*", 1, 0},
        {"\\bab (\\w+) (?:ab|b)", 1, B | P}, {"(?:ab|a)[s-t ]+[a-c]+-", 1, 0}, {"(ab|b) ([a-z]+)<", 1, 0}, {"([a-c]+)-(a|ab)", 1, 0}, {"\\w+?-\\w+?", 1, P}, {"a [a-c]*[0-9]* b", 1, 0}, {"a<([^>]*)><([^>]*)>", 1, 0}, {"<[^<]*<[^>]*>", 1, 0}, {"\"a\": \"([^\"]*)\"-", 1, 0}, {"(ab)( )(\\w+)( )(\\w+)", 1, P},
        {"(?-u:[^a]+)ab-", 1, 0}, {"[\\x{e9}ab]+-[\\x{e9}ab]{2}", 1, 0}, {"\\w*-\\w*<", 1, P}, {"(?-u:\\xC3)([^\"]{2})(?-u:\\w)", 1, 0}, {"a[^>]*>[0-9]?-", 1, 0}, {"foobar-?[a-z]{1,3}<", 1, 0},
        {"ab-(?i)as\\w*-", 0, P | F}, {"ab-(?i)as\\w*-a", 1, P | F}, {"(?i)as[- ]+(k|ab)[- ]", 1, F}, {"(?i)as-(?-i:[0-9])", 0, F}, {"[a-c]+-(?i:sk)", 1, F}, {"[a-c]+-(?i:s|abk)<", 1, F}, {"(?i)k<[^>]*>s", 1, F}, {"\\w+-(?i:s)", 1, P | F},
        {"ab[a-z]+-(?i:a(s))", 0, F}, {"[a-c]+-(?i-u:s)(?i:k)", 0, F}, {"(?i)[0-9]+s<", 0, F | P}, {"ab[^>]*(?i:s)", 0, F}, {"ab.*ab", 1, 0}, {"ab.*?ab", 1, 0},
        {"ab(.*)(foo|s)", 1, 0}, {"(ab|abs|b|ba|foo|k|s|sa|_|-a)-([a-z]+)<", 1, 0}, {"[ab]+-(?:ab|_|b|k|foo|7|=<|-|x|s)[0-9]*", 1, 0}, {"ab.*(?:foo|s|k|7|_|bab|bb|<|>|42)", 1, 0}, {"(ab)(.+?)(b)", 1, 0}, {"ab.*foo.*?s", 1, 0}, {"ab.*b[a-c]{3,}-", 1, 0}, {"a(?s:.*)b([ab]{4,})[^ab]*7", 1, 0}, {"a[^>]*b[^<]*?ab", 1, 0}, {"ab(?s:.*)foo([a-z]*)", 1, 0}, {"ab(?s:.*?)foobar[^a]*", 1, 0}, {"(ab|b) .*?(s|_)-", 1, 0}, {"[a-c]+-.*ab", 1, 0}, {"\\bab.*foo", 1, B}, {"(?i)ab.*foo", 1, F}, {"ab.{3,}a", 1, 0}, {"ab.{12,}?b", 1, 0}, {"a(?s-u:.)*b", 1, 0}, {"a(?-u:[^s])*?ab ", 1, 0},
        {"ab.{13,}a", 0, 0}, {"ab.{0,9}a", 0, 0}, {".*ab", 0, 0}, {"ab.*(?i:as)", 0, F}, {"ab.*[ab]+", 1, 0}, {"[a-c]+ *-", 1, 0}, {"[a-c]+ +[a-c]+ *=", 1, 0}, {"[a-c]+-* *[a-c]+=", 0, 0}, {"- *[^;]+;", 1, 0}, {"- *[^;]*;", 0, 0}, {"- *[^; ]+ ", 1, 0}, {"[a-c]\\w* *-", 1, P}, {"\\w+\\s*-", 1, P}, {"ab.*-?ab", 1, 0}, {"ab.*(?:b|ba)-", 1, 0}, {"ab.*(?:b|ba)[0-9]", 0, 0}, {"ab.*foo.*[a-c]*ab", 0, 0}, {"[a-c]+ab", 0, 0}, {"ab[a-c]+?", 1, 0}, {"[a-c]+[0-9]+", 0, 0}, {"\\b[a-c]+-", 1, B}, {"ab-[a-c]+\\b", 0, B}, {"ab[a-c]+(?:-|-a)[0-9]", 0, 0}, {"ab[a-c]+(a|b)?", 0, 0}, {"(?:[a-c]-)+", 0, 0}, {"[a-c]+-|ab", 0, 0},
        {"ab[0-9]+\\x00", 0, 0}, {"ab[0-9]+-[a-c]*\\x00", 1, 0}, {"_ *(?:\\x00|=)", 1, 0}, {"ab-* +[ab]+", 1, 0}, {"[ab]+ {2,}[ab]{1,3}_*", 1, 0}, {"([ab]+)( +)([a-z]+)", 1, 0}, {"([ab]+)(-+?)([0-9]{1,2})", 1, 0}, {"ab( {1,3})([ab]*)-{2,3}", 1, 0}, {"ab {33,}[ab]+", 1, 0}, {"(ab)( +)([0-9]+)", 1, 0}, {"(?:(z){0})ab-([a-c]+)=[0-9]*", 1, 0}, {"(?:(z){0})ab-([ab]+) ([a-z]*)", 1, 0}, {"7[a-c]*(?-i:s)(?i:k)", 1, F}, {"(?i)ab[0-9]+-[0-9]", 1, F},
        {"ab[^sS]+(?i:sa)", 0, F}, {"ab[\\x{e9}0-9]+[\\x{e9}a-c]+-", 1, 0}, {"[a-c]{2}ab[0-9]+", 0, 0}, {"ab[a-c]+[b-d]*-", 0, 0}, {"7-*(?:a\xC5\xBF" "b|(?i:as))[0-9b]+", 0, F}, {"7-*(?:a\xC5\xBF" "b|(?i:as))[0-9b]*", 0, F}, {"7-(?:a\xC5\xBF" "b|(?i:as))[0-9b]+", 0, F}};
    static const example more[] = {
        {"ab\\w+", 1, P}, {"ab\\w*", 1, P}, {"ab(\\w+)", 1, P}, {"(ab)(\\w+)", 1, P}, {"((ab)[a-z]*)", 1, 0}, {"(a)(b[a-z]+)", 1, 0}, {"a [a-z]+", 1, 0}, {"\"a\": \"([^\"]*)\"", 1, 0}, {"(\"a\": )(\"[^\"]*\")", 1, 0}, {"ab.*", 1, 0}, {"(ab)(.+)", 1, 0},
        {"\\bab_[ab]+", 1, B}, {"(?-u:\\b)ab[a-c]+", 1, 0}, {"(\\bab)(\\w+)", 1, B | P}, {"(?:ab|a)[s_]+", 1, 0}, {"(?:ab|a)[0-9]+", 1, 0}, {"(?:a|ab)[b-c]+-", 1, 0}, {"(?:ab|a)[^b]*b", 1, 0}, {"(ab|b)([s_ ]*)-", 1, 0}, {"(?:foo|foobar)[^r]*r", 1, 0},
        {"ab[^>]*>", 1, 0}, {"ab<([^<>]+)>", 1, 0}, {"abs? \\w+", 1, P}, {"aa[a]*", 1, 0}, {"ab(?-u:[^b]+)", 1, 0}, {"ab(?s-u:.)*", 1, 0}, {"ab[\\x{e9}a-c]+-", 1, 0}, {"(?-u:\\xC3)\\w+", 1, P}, {"(?-u:\\xC3|b)[^-]*-", 0, 0}, {"(?-u:\\xC3b?)[^-]*-", 1, 0}, {"\xC3\xA9\\w+", 1, P},
        {"(?i)ab-\\w+", 1, P | F}, {"(?i)as\\w+", 1, P | F}, {"(?i)(abs|k)([a-z]*)", 1, F}, {"(?i)\\bk[^k-]*-", 1, B | F}, {"(?i)as(?-i:[^-]*-)", 1, F}, {"a{31}b\\w*", 1, P},
        {"ab\\w+?", 0, P}, {"ab\\w+\\b", 1, P | B}, {"ab[a-z]{2,}", 0, 0}, {"ab[^>]*>>", 0, 0}, {"ab[^>]*>a", 0, 0}, {"ab[a-z]+-[0-9]", 0, 0}, {"ab[a-z]+-\\w+", 0, P}, {"ab[a-z]*b", 0, 0}, {"(a(b))[s-t]+|c", 0, 0}, {"(ab)+s", 0, 0}, {"(a|b)(a|ab)[s]+", 0, 0}, {"(a|ab)(b|s)[-]+", 0, 0}, {"\\Bab[a-z]+", 0, B}, {"ab\\b[- ]+", 1, B}, {"a{33}b+", 0, 0}};
    static const char *const text[] = {"a", "b", "ab", "A", "B", "s", "S", "k", "K", "_", " ", "-", "aba", "abs", "foo", "foobar", "aaaaaaaaaaaaaaaaa", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "                                                                          ",
        "\xC3\xA9", "\xD1\x81", "\xE2\x80\x94", "\xC5\xBF", "\xE2\x84\xAA", "\xE2\x84\xA2", /* and not UTF-8: */ "\xC5", "\xE2\x84", "\xBF", "\xFF"};
    static const char *const other[] = {"a", "b", "ab", "ab-", "s", "a \"", "\"a\": \"", "\"", "<", ">", "_", " ", "-", "ab<", "ab_", "foo", "foobar", "7", "42", "k", "AB", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab", "\n", "                                                                                                                                ",
        "\xC3\xA9", "\xD1\x81", "\xE2\x80\x94", "\xC5\xBF", "\xE2\x84\xAA", "\xD9\xA3", /* and not UTF-8: */ "\xC3", "\xA9", "\xE2\x84", "\xFF"};
    enum { ASCII2 = 24, VALID2 = 30, ALL2 = sizeof other / sizeof *other };
    enum { ASCII = 19, VALID = 25, ALL = sizeof text / sizeof *text };
    size_t wrong = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
#ifdef RX_GUARD
    const int rounds = 150;
#else
    const int rounds = 600;
#endif
    const example *const list = kind == CHAINS ? chains : phrases ? more : words;
    const size_t count = kind == CHAINS ? sizeof chains / sizeof *chains : phrases ? sizeof more / sizeof *more : sizeof words / sizeof *words;
    for (size_t p = 0; p < count; p++) {
        const char *const pat = list[p].pat;
        const int needs = list[p].needs;
        const bool should = list[p].is && RX_BATCH;
        if (((needs & P) && !RX_WITH_UNICODE_PERL) || ((needs & B) && !RX_WITH_UNICODE_WORD_BOUNDARY) || ((needs & F) && !RX_WITH_UNICODE_CASE)) continue;
        rx_regex *re = make(pat, RX_BYTES), *vm = make(pat, RX_BYTES | RX_PIKE_ONLY);
        const bool is = !strcmp(rx_describe(re).batch, shape);
        CHECK(is == should);
        if (is != should) printf("%s is %s\n", pat, rx_describe(re).batch);
        size_t bad_here = 0;
        for (int k = 0; k < rounds; k++) {
            char hay[1700];
            size_t len = 0;
            const size_t want = rnd(k % 4 ? 300 : 1500);
            const uint32_t kinds = k % 3 == 0 ? (phrases ? ASCII2 : ASCII) : k % 3 == 1 ? (phrases ? VALID2 : VALID) : phrases ? ALL2 : ALL, few = 1 + rnd(kinds), from = rnd(kinds - few + 1);
            while (len < want) { const char *t = (phrases ? other : text)[k % 2 ? rnd(kinds) : from + rnd(few)]; memcpy(hay + len, t, strlen(t)); len += strlen(t); }
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = k & 4 ? 1 : before;
#endif
            bad_here += !same_in_batches(re, vm, hay, len, k % 5 ? 1 + rnd(300) : 1 + rnd(4), k & 8);
        }
        rx_cache *c = rx_cache_new(re), *cv = rx_cache_new(vm);
        for (int k = 0; k < rounds; k++) {          /* parts of a text: a word may go on past the end, and what is there counts for \\b */
            static const char *const some[] = {"abs", "ab\xC5\xBF", ("ab\xC5\xBF" "abs"), "a\xC5\xBF\xE2\x84\xAA", "foobar", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab", " ab ", "ab"};
            char hay[700];
            memset(hay, " -.b"[k & 3], sizeof hay);
            const size_t at = (size_t)k % 330;
            memcpy(hay + at, some[k % 8], strlen(some[k % 8]));
            memcpy(hay + at + 100 + k % 200, some[k / 8 % 8], strlen(some[k / 8 % 8]));
            rx_iter i1 = rx_iter_of(hay, sizeof hay);
            i1.in.start = k % 3 ? 0 : rnd((uint32_t)at + 2);
            i1.in.end = k % 2 ? at + rnd(40) : sizeof hay - rnd(200);
            if (i1.in.end < i1.in.start) i1.in.end = i1.in.start;
            rx_iter i2 = i1;
            rx_match m[80], w;
            bool ok = true;
            for (size_t got; ok && (got = rx_next_batch(re, c, &i1, m, 80, NULL, 0));)
                for (size_t j = 0; ok && j < got; j++) ok = rx_next(vm, cv, &i2, &w) && w.start == m[j].start && w.end == m[j].end;
            bad_here += !ok || rx_next(vm, cv, &i2, &w);
        }
        rx_cache_free(c); rx_cache_free(cv);
        if (bad_here) printf("%s: %zu wrong\n", pat, bad_here);
        wrong += bad_here;
        rx_free(re); rx_free(vm);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    CHECK(!wrong);
}

static bool same_by_team(rx_team *t, const rx_regex *vm, rx_cache *cv, const char *hay, size_t len);
/* Patterns of runs, some of them optional or repeated, alone or in groups: what is taken for "parts" must have only one way to match, too. */
static void random_parts(void)
{
    static const char *const atom[] = {"a", "b", "-", " ", "\\.", ":", "1", "[a-c]", "[0-9]", "[ab]", "[.-]", "[^-]", "[^a ]", "[bB]", "(?-u:[^:])", "(?-u:[0-9b])", "[\\x{e9}a]", "[\\x{660}-\\x{669}1]", "ab", "-1",
#if RX_WITH_UNICODE_CASE
        "(?i:k)", "(?i:b)",
#endif
#if RX_WITH_UNICODE_PERL
        "\\d", "\\d", "\\d", "\\w", "\\s",
#endif
        }, *const many[] = {"", "", "", "", "?", "+", "+", "*", "{2}", "{1,2}", "{1,3}", "{0,2}", "{2,}", "{3}"},
        *const group[] = {"(?:%s)?", "(?:%s)?", "(%s)?", "(?:%s)*", "(?:%s)+", "(?:%s){2}", "(?:%s){2,}", "(%s)", "(?:%s)??", "((%s)?)", "(?:(%s)-)?", "(?:%s(-))?"};
    static const char *const text[] = {"a", "b", "ab", "-", " ", ".", ":", "1", "11", "123", "1.1", "-1", "1-1", "a-", "c", "B", "K", "1111111111111111111111111111111111111", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "\n", "          ",
        "\xC3\xA9", "\xD9\xA1", "\xD9\xA1\xD9\xA2", "\xE2\x84\xAA", "\xE2\x80\x94", "\xC3", "\xA9", "\xFF"};
    enum { VALID = 26, ALL = sizeof text / sizeof *text };
#ifdef RX_GUARD
    const int patterns = 4000;
#else
    const int patterns = 16000;
#endif
    size_t wrong = 0, taken = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (int p = 0; p < patterns; p++) {
        char pat[600] = "";
        for (uint32_t k = 1 + rnd(4); k; k--) {
            char some[200] = "", one[300];
            for (uint32_t i = 1 + rnd(3); i; i--) { strcat(some, atom[rnd(sizeof atom / sizeof *atom)]); if (some[strlen(some) - 1] != 'b' || strlen(some) < 2) strcat(some, many[rnd(sizeof many / sizeof *many)]); }
            if (rnd(2)) {
                const char *const g = group[rnd(sizeof group / sizeof *group)], *const at = strstr(g, "%s");
                sprintf(one, "%.*s%s%s", (int)(at - g), g, some, at + 2);
            } else strcpy(one, some);
            strcat(pat, one);
        }
        const uint32_t flags = rnd(2) ? RX_BYTES : 0;
        rx_regex *re;
        if (rx_compile(pat, strlen(pat), &(rx_options){.flags = RX_BYTES}, &re, NULL)) continue;
        if (!strcmp(rx_describe(re).batch, "parts")) {
            rx_regex *vm = make(pat, RX_BYTES | RX_PIKE_ONLY);
            rx_cache *cv = rx_cache_new(vm);
            rx_team *t = rx_team_new(re, 3);
            size_t bad_here = 0;
            for (int k = 0; k < 16; k++) {
                char hay[4000];
                size_t len = 0, pick[8];
                const size_t want = rnd(k % 4 ? 200 : 1800);
                const uint32_t kinds = flags && k % 3 ? ALL : VALID, few = 1 + rnd(8);
                for (int j = 0; j < 8; j++) pick[j] = rnd(kinds);
                if (k % 4 == 2) { len = 1000 + rnd(700); memset(hay, 'z', len); }         /* nothing for a while */
                for (const size_t to = len + want; len < to;) { const char *b = text[k % 4 == 1 ? rnd(kinds) : pick[rnd(few)]]; memcpy(hay + len, b, strlen(b)); len += strlen(b); }
#if RX_BATCH && RX_WITH_AVX2
                rx_avx2_known = k & 4 ? 1 : before;
#endif
                bad_here += !same_in_batches(re, vm, hay, len, k % 5 ? 1 + rnd(300) : 1 + rnd(4), k & 1);
                if (k % 8) continue;
                rx_team_tune(t, 40 + rnd(500), rnd(700));
                bad_here += !same_by_team(t, vm, cv, hay, len);
            }
            if (bad_here) printf("%s: %zu wrong\n", pat, bad_here);
            wrong += bad_here;
            taken++;
            rx_team_free(t);
            rx_cache_free(cv);
            rx_free(vm);
        }
        rx_free(re);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    CHECK(!wrong);
    CHECK(!RX_BATCH || taken > (size_t)patterns / 50);
}
/* Lines without a match for long, and then one: the search goes to a byte that a match needs, but not past where one can begin. */
static void line_jumps(void)
{
    static const struct { const char *p, *idle, *then; int run; } v[] = {
        {"(?m)^(?:[^-]{2})?b", "yyy\n", "y\nb\n", 0}, {"(?m)^(([^-])?)(ab)", "yyy\n", "\nab\n", 0}, {"(?m)^(?:[^-]{2})?b", "yyyyy", "\ny\nb\n", 0},     /* it begins a line before the one that the byte is in */
        {"(?m)^[w-z]+b", "ccc\n", "b\n", 700}, {"(?m)^[w-z]+b$", "c", "b", 700}, {"(?m)^[w-z]+b", "zy\n", "b\n", 700},          /* the byte is far, in the line that begins here */
        {"(?m)[!;]+$", "yyy\n", ";\n", 0}, {"(?m)[!;]+$", "y", ";", 0}, {"(?m)^[a-c][^\"]*\"", "yyy\n", "a\n\n\"\n", 0}};
    size_t wrong = 0;
    static char hay[8000];
#if RX_BATCH
    const uint32_t idle = rx_lines_idle;
#endif
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        rx_regex *const re = make(v[i].p, 0), *const vm = make(v[i].p, RX_PIKE_ONLY);
        for (size_t n = 0; n < 160; n++) for (int k = 0; k < 2; k++) {
            const size_t u = strlen(v[i].idle), z = strlen(v[i].then);
            size_t len = 0;
            for (size_t j = 0; j < (k ? 1024 / u : 0) + n; j++, len += u) memcpy(hay + len, v[i].idle, u);
            memset(hay + len, 'z', (size_t)v[i].run);
            len += (size_t)v[i].run;
            memcpy(hay + len, v[i].then, z);
            len += z;
#if RX_BATCH
            rx_lines_idle = n & 1 ? idle : 1;
#endif
            wrong += !same_in_batches(re, vm, hay, len, 1 + rnd(4), k & 1);
        }
        if (wrong) { printf("%s: %zu wrong after a jump\n", v[i].p, wrong); CHECK(!wrong); wrong = 0; }
        rx_free(re); rx_free(vm);
    }
#if RX_BATCH
    rx_lines_idle = idle;
#endif
    CHECK(!wrong);
}
/* The lazy DFA stops skipping in states where that does not pay, as in many short texts, and tries again in long ones. Neither may change what is found,
 * also if the cache is cleared in between. */
static void skipping_again(void)
{
    static const char *const pats[] = {"[^.!? \\n][^.!?]*[.!?]", "\"([a-z]+)\":[ \\n]*(?:\"[^\"]*\"|[^,}\\]]+)", "(?:a|b[^z]*c)[^.]*\\.", "<[^>]*>|x[^y]*y"};
    static const char *const text[] = {"a.", "b c.", "\"k\": \"v\",", "\"k\": 12}", "<a>", "x y", "!", "zzz", ". ", "bc", "\n"};
    static char hay[40000];
    for (size_t p = 0; p < sizeof pats / sizeof *pats; p++) for (int small = 0; small < 2; small++) {
        rx_regex *re = NULL, *const vm = make(pats[p], RX_PIKE_ONLY);
        const rx_status e = rx_compile(pats[p], strlen(pats[p]), &(rx_options){.dfa_cache = small ? 9000 : 0}, &re, NULL);
        CHECK(!e);
        if (e) { rx_free(vm); continue; }
        rx_cache *const c = rx_cache_new(re), *const cv = rx_cache_new(vm);
        size_t wrong = 0;
        for (int round = 0; round < 40; round++) {
            for (int k = 0; k < 300; k++) {                 /* short ones: skipping loses */
                size_t len = 0;
                for (uint32_t i = 1 + rnd(12); i; i--) { const char *const b = text[rnd(11)]; memcpy(hay + len, b, strlen(b)); len += strlen(b); }
                rx_match a, b;
                const rx_input in = rx_input_of(hay, len);
                const bool is = rx_find(re, c, &in, &a);
                wrong += is != rx_find(vm, cv, &in, &b) || (is && (a.start != b.start || a.end != b.end));
            }
            size_t len = 0;                                 /* a long one, with long runs */
            while (len < 6000) {
                if (rnd(4)) { const char *const b = text[rnd(11)]; memcpy(hay + len, b, strlen(b)); len += strlen(b); }
                else { const size_t n = rnd(900); memset(hay + len, "qa \xC3"[rnd(3)], n); len += n; }
            }
            rx_iter i = rx_iter_of(hay, len), j = i;
            rx_match a, b;
            for (bool more = true; more;) {
                more = rx_next(re, c, &i, &a);
                if (more != rx_next(vm, cv, &j, &b) || (more && (a.start != b.start || a.end != b.end))) { wrong++; break; }
            }
        }
        CHECK(!wrong);
        rx_cache_free(c); rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
}
/* The same with ^ and $ of lines, and some that only such have. What attempts may look at is little, so that the engines often have to go on. */
static void random_lines(void)
{
    static const char *const atom[] = {"a", "b", "-", " ", "1", "[a-c]", "[0-9]", "[ab]", "[^-]", "[^a ]", "[^\\n]", ".", "[bB]", "(?-u:[^:])", "[\\x{e9}a]", "[\\x{660}-\\x{669}1]", "ab", "\\n", "[ \\n]", "[a\\n]",
#if RX_WITH_UNICODE_CASE
        "(?i:k)", "(?i:b)",
#endif
#if RX_WITH_UNICODE_PERL
        "\\d", "\\w", "\\s", "\\S",
#endif
        }, *const many[] = {"", "", "", "?", "+", "+", "+", "*", "*", "{2}", "{1,2}", "{0,2}", "{2,}"},
        *const group[] = {"(?:%s)?", "(%s)?", "(?:%s)*", "(?:%s){2}", "(%s)", "(%s)", "((%s)?)", "(?:(%s)-)?", "(?:%s(-))?"},
        *const whole[] = {".*ab.*", ".*ab.*", ".*(?:ab|1-).*", "(?-u:.*b-.*)", "[^\\n1]*-a[^\\n1]*", "(?i:.*ab.*)", "[ \\n]*-", "[ \\n]*-[ab]*", "([ \\n]+)([-])a?", "[^a]*a", "[ \\n]+", "([^a]+)", "[ab]{1,3}", "[^b]"};
    static const char *const text[] = {"\n", "\n", "\n", "a", "b", "ab", "-", " ", "1", "11", "a-", "c", "K", "\n\n", " \n", "\n -a", "ab -1\n", "\r\n", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "          ",
        "\xC3\xA9", "\xD9\xA1", "\xE2\x84\xAA", "\xE2\x80\x94", "\xC2\x85", "\xC3", "\xA9", "\xFF"};
    enum { VALID = 25, ALL = sizeof text / sizeof *text };
#ifdef RX_GUARD
    const int patterns = 2500;
#else
    const int patterns = 10000;
#endif
    size_t wrong = 0, taken = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
#if RX_BATCH
    const uint32_t line = rx_long_line, idle = rx_lines_idle;
#endif
    for (int p = 0; p < patterns; p++) {
        char pat[700] = "(?m)";
        const uint32_t ends = rnd(8);                       /* mostly ^ */
        if (ends) strcat(pat, "^");
        if (!rnd(4)) strcat(pat, whole[rnd(sizeof whole / sizeof *whole)]);
        else for (uint32_t k = 1 + rnd(4); k; k--) {
            char some[200] = "";
            for (uint32_t i = 1 + rnd(2); i; i--) { const char *const a = atom[rnd(sizeof atom / sizeof *atom)]; strcat(some, a); if (strcmp(a, "ab")) strcat(some, many[rnd(sizeof many / sizeof *many)]); }
            if (rnd(3)) { strcat(pat, some); continue; }
            const char *const g = group[rnd(sizeof group / sizeof *group)], *const at = strstr(g, "%s");
            sprintf(pat + strlen(pat), "%.*s%s%s", (int)(at - g), g, some, at + 2);
        }
        if (!ends || ends < 3) strcat(pat, "$");
        const uint32_t flags = rnd(2) ? RX_BYTES : 0;
        rx_regex *re;
        if (rx_compile(pat, strlen(pat), &(rx_options){.flags = RX_BYTES}, &re, NULL)) continue;
        if (!strcmp(rx_describe(re).batch, "lines")) {
            rx_regex *vm = make(pat, RX_BYTES | RX_PIKE_ONLY);
            rx_cache *cv = rx_cache_new(vm);
            rx_team *t = rx_team_new(re, 3);
            size_t bad_here = 0;
            for (int k = 0; k < 16; k++) {
                char hay[4000];
                size_t len = 0, pick[8];
                const size_t want = rnd(k % 4 ? 200 : 1800);
                const uint32_t kinds = flags && k % 3 ? ALL : VALID, few = 1 + rnd(8);
                for (int j = 0; j < 8; j++) pick[j] = rnd(kinds);
                if (k % 4 == 2) { len = 1000 + rnd(700); memset(hay, 'z', len); if (k & 4) for (size_t j = 20 + rnd(60); j < len; j += 20 + rnd(60)) hay[j] = '\n'; }
                size_t gap = k % 4 == 1 ? rnd(200) : 0;     /* lines without anything, in the middle too */
                for (const size_t to = len + want; len < to;) {
                    const char *b = text[k % 4 == 1 ? rnd(kinds) : pick[rnd(few)]];
                    memcpy(hay + len, b, strlen(b));
                    len += strlen(b);
                    if (gap && len > gap) { gap = 0; for (uint32_t j = 300 + rnd(1200); j--;) hay[len++] = rnd(30) ? 'z' : '\n'; }
                }
#if RX_BATCH && RX_WITH_AVX2
                rx_avx2_known = k & 4 ? 1 : before;
#endif
#if RX_BATCH
                rx_long_line = k % 5 < 3 ? line : 20 + rnd(200);
                rx_lines_idle = k % 3 ? 1 : idle;
#endif
                bad_here += !same_in_batches(re, vm, hay, len, k % 5 ? 1 + rnd(300) : 1 + rnd(4), k & 1);
                /* a part of the text, as what is around it matters */
                const size_t from = rnd((uint32_t)len + 1), to = from + rnd((uint32_t)(len - from) + 1);
                rx_cache *const c = rx_cache_new(re);
                rx_iter it = rx_iter_of(hay, len);
                it.in.start = from; it.in.end = to;
                rx_iter slow = it;
                rx_match m[3], s;
                bool ok = true;
                for (size_t got; ok && (got = rx_next_batch(re, c, &it, m, 3, NULL, 0)) != 0;) for (size_t j = 0; ok && j < got; j++) ok = rx_next(vm, cv, &slow, &s) && s.start == m[j].start && s.end == m[j].end;
                bad_here += !(ok && !rx_next(vm, cv, &slow, &s));
                rx_cache_free(c);
                if (k % 8) continue;
                rx_team_tune(t, 40 + rnd(500), rnd(700));
                bad_here += !same_by_team(t, vm, cv, hay, len);
            }
            if (bad_here) printf("%s: %zu wrong\n", pat, bad_here);
            wrong += bad_here;
            taken++;
            rx_team_free(t);
            rx_cache_free(cv);
            rx_free(vm);
        }
        rx_free(re);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
#if RX_BATCH
    rx_long_line = line;
    rx_lines_idle = idle;
#endif
    CHECK(!wrong);
    CHECK(!RX_BATCH || taken > (size_t)patterns / 10);
    if (getenv("RX_SEED")) printf("lines: %zu of %d\n", taken, patterns);
}
/* Patterns made of random parts: what is taken for a chain must have only one way to match. */
static void random_chains(void)
{
    static const char *const word[] = {"a", "ab", "b", "-", " ", "=", "\\.", "@", "<", "(?:ab|a)", "(?:a|b)", "(?:a|ab)", "b?", "\"", "(?i-u:ab)", "\xC3\xA9", "(?-u:\\xC3)",
#if RX_WITH_UNICODE_CASE
        "(?i:as)", "(?i:k)", "(?i:s|ab)",
#endif
        }, *const class[] = {"[a-c]", ".", "[^>]", "[^\"]", "[^-]", "[a-z]", "(?-u:[^b])", "(?-u:\\w)", "[\\x{e9}a]", "[0-9]", "[s-z]", "[^\\n -]",
#if RX_WITH_UNICODE_PERL
        "\\w", "\\d", "\\s", "\\S",
#endif
        }, *const many[] = {"+", "*", "", "{2}", "{2,}", "{1,3}", "+?", "+", "+", "{3}", "*?", "{0,2}"};
    static const char *const text[] = {"a", "b", "ab", "ab=", "-", " ", "=", "7", "42", ".", "@", "<", ">", "\"", "as", "k", "ab ", "abc", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "\n", "AB", "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
        "\xC3\xA9", "\xD1\x81", "\xD9\xA3", "\xE2\x80\x94", "\xC5\xBF", "\xE2\x84\xAA", "\xC3", "\xA9", "\xFF"};
    enum { VALID = 28, ALL = sizeof text / sizeof *text };
#ifdef RX_GUARD
    const int patterns = 1500;
#else
    const int patterns = 6000;
#endif
    size_t wrong = 0, taken = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (int p = 0; p < patterns; p++) {
        char pat[400] = "";
        for (uint32_t k = 2 + rnd(5); k; k--) {
            const bool group = !rnd(3);
            if (group) strcat(pat, "(");
            if (rnd(2)) strcat(pat, word[rnd(sizeof word / sizeof *word)]);
            else { strcat(pat, class[rnd(sizeof class / sizeof *class)]); strcat(pat, many[rnd(sizeof many / sizeof *many)]); }
            if (group) strcat(pat, ")");
        }
        rx_regex *re;
        if (rx_compile(pat, strlen(pat), &(rx_options){.flags = RX_BYTES}, &re, NULL)) { CHECK(!pat[0]); continue; }
        if (!strcmp(rx_describe(re).batch, "chain")) {
            rx_regex *vm = make(pat, RX_BYTES | RX_PIKE_ONLY);
            rx_cache *cv = rx_cache_new(vm);
            rx_team *t = rx_team_new(re, 3);
            size_t bad_here = 0;
            for (int k = 0; k < 16; k++) {
                char hay[2000];
                size_t len = 0, pick[8];
                const size_t want = rnd(k % 4 ? 300 : 1800);
                const uint32_t kinds = k % 3 ? VALID : ALL, few = 1 + rnd(8);
                for (int j = 0; j < 8; j++) pick[j] = rnd(kinds);
                while (len < want) { const char *s = text[k % 4 == 1 ? rnd(kinds) : pick[rnd(few)]]; memcpy(hay + len, s, strlen(s)); len += strlen(s); }
#if RX_BATCH && RX_WITH_AVX2
                rx_avx2_known = k & 4 ? 1 : before;
#endif
                bad_here += !same_in_batches(re, vm, hay, len, k % 5 ? 1 + rnd(300) : 1 + rnd(4), k & 1);
                if (k % 4) continue;
                rx_team_tune(t, 40 + rnd(500), rnd(700));
                bad_here += !same_by_team(t, vm, cv, hay, len);
            }
            if (bad_here) printf("%s: %zu wrong\n", pat, bad_here);
            wrong += bad_here;
            taken++;
            rx_team_free(t);
            rx_cache_free(cv);
            rx_free(vm);
        }
        rx_free(re);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    CHECK(!wrong);
    CHECK(!RX_BATCH || taken > (size_t)patterns / 10);
}

/* Text that has no match for long: a letter that (?i) adds must be seen while that is skipped, also where only a later letter of the word is one. */
#if RX_WITH_UNICODE_CASE
static void quiet_text(void)
{
    static const struct { const char *pat, *hit; } v[] = {{"(?i)sa", "\xC5\xBF" "a"}, {"(?i)session", "se\xC5\xBF" "sion"}, {"(?i)session", "\xC5\xBF" "ession"}, {"(?i)ka", "\xE2\x84\xAA" "a"}, {"(?i)ask", "a\xC5\xBF\xE2\x84\xAA"}, {"(?i)ask", "as\xE2\x84\xAA"},
        {"(?i)sa[a-z]+", "\xC5\xBF" "axx"}, {"(?i)session [a-z]+", "sessi" "on xx"}, {"(?i)session [a-z]+", "\xC5\xBF" "ession xx"}, {"(?i)sa[b-z]+ [a-z]+", "\xC5\xBF" "axx yy"}, {"(?i)aeskqjz", "ae\xC5\xBF" "kqjz"}, {"(?i)aeskqjz", "aes\xE2\x84\xAA" "qjz"}, {"(?i)aeskqjz [a-z]+-", "ae\xC5\xBF" "kqjz foo-"}, {"(?i)aeskqjz.*foo", "ae\xC5\xBF" "kqjz foo"}, {"(?i)ea1|eb2|ec3|ed4|ee5|ef6|eg7|eh8|ei9", "Ei9"}, {"ea1|eb2|ec3|ed4|ee5|ef6|eg7|eh8|ei9", "ei9"}, {"e(?i:a1|b2|c3|d4|e5|f6|g7|h8|s9)", "e\xC5\xBF" "9"}, {"(?i)sa.*foo", "\xC5\xBF" "a foo"}, {"(?i)sa.*?b", "\xC5\xBF" "a b"}, {"(?i)(?:sa|kb)", "\xE2\x84\xAA" "b"}};
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    size_t wrong = 0;
    for (size_t p = 0; p < sizeof v / sizeof *v; p++) {
        rx_regex *re = make(v[p].pat, 0);
        rx_cache *c = rx_cache_new(re);
        const size_t n = strlen(v[p].hit);
        for (size_t at = 0; at < 1500; at++) {
            char hay[2000];
            memset(hay, '.', sizeof hay);
            memcpy(hay + at, v[p].hit, n);
            for (int how = 0; how < 2; how++) {
#if RX_BATCH && RX_WITH_AVX2
                rx_avx2_known = how ? 1 : before;
#endif
                rx_iter it = rx_iter_of(hay, sizeof hay);
                rx_match m[4];
                wrong += rx_next_batch(re, c, &it, m, 4, NULL, 0) != 1 || m[0].start != at || m[0].end != at + n;
            }
        }
        rx_cache_free(c);
        rx_free(re);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    CHECK(!wrong);
}
#endif

/* What fails must not be searched again and again: each of these took minutes with that. */
static void long_gaps(void)
{
    static const struct { const char *pat, *text; } v[] = {{"ab(?s:.*)ab(?s:.*)aa", "abcab"}, {"a[a-c]*aa[a-c]*[zq]?z[^x]*?b", "a"}, {"bab[^z]*(ab|c)[a-c]*(?:z|q)", "ab"}, {"(ab|c)[^z]*ab[a-c]*(ab|c).+z", "abcab"}, {"error.*timeout.*\\n.*zzz", "error timeout "},
        {"a.*b", "a"}, {"a.*?b.*?c.*?d", "abc"}, {"a.*b.*c.*d", "abc"}, {"ab(?s:.*?)c", "ab"},
        {"=[^=]+ error", "error error "}, {"[0-9][^0-9]+ error", "a error "}, {"-[a-z ]+-[a-z ]+ error", "x error"}, {"[^ ]+=[^=]+ error", " error"}};
    enum { LEN = 1 << 20 };
    char *const hay = malloc(LEN);
    const clock_t begin = clock();
    for (size_t p = 0; p < sizeof v / sizeof *v; p++) {
        const size_t n = strlen(v[p].text);
        for (size_t i = 0; i < LEN; i++) hay[i] = v[p].text[i % n];
        rx_regex *re = make(v[p].pat, 0);
        rx_cache *c = rx_cache_new(re);
        for (int end = 0; end < 2; end++) {     /* also with what it needs, but before all the rest */
            rx_iter it = rx_iter_of(hay, LEN);
            rx_match m[4];
            CHECK(!rx_next_batch(re, c, &it, m, 4, NULL, 0));
            memcpy(hay, "zqd\n", 4);
        }
        rx_cache_free(c);
        rx_free(re);
    }
    const double s = (double)(clock() - begin) / CLOCKS_PER_SEC;
    if (s > 20) printf("long gaps took %.1f s\n", s);
    CHECK(s <= 20);
    free(hay);
}

/* A match that begins with a long run, in which the engines take over: its beginning was lost. */
static void long_starts(void)
{
    static const struct { const char *pat, *in, *end; } v[] = {{"[a-z]+ error", "error", " error"}, {"[a-z]* error", "error", " error"}, {"[^ ]+ error", "\xC3\xA9" "error", " error"}, {"([^ ]+) error [a-z]+", "-error", " error x"},
        {"[a-z]+-timeout", "timeout", "-timeout"},
#if RX_WITH_UNICODE_CASE
        {"[a-z]+ (?i:session)", "a", " \xC5\xBF" "ession"}, {"[^ ]+ (?i:session)", "\xC3\xA9", " se\xC5\xBF" "sion"}, {"[a-z]+-(?i:task)", "ab", "-tas\xE2\x84\xAA"},
        {"[0-9]+(?i:passed)", "7", "pa\xC5\xBF" "sed"}, {"[0-9]+(?i:task)", "42", "tas\xE2\x84\xAA"},
#endif
        };
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    size_t wrong = 0;
    for (size_t p = 0; p < sizeof v / sizeof *v; p++) {
        rx_regex *re = make(v[p].pat, 0), *vm = make(v[p].pat, RX_PIKE_ONLY);
        CHECK(!RX_BATCH || !strcmp(rx_describe(re).batch, "chain"));
        for (size_t times = 1; times < 200; times++) {
            char hay[2000] = "1 ";
            size_t len = 2;
            for (size_t i = 0; i < times; i++) { memcpy(hay + len, v[p].in, strlen(v[p].in)); len += strlen(v[p].in); }
            memcpy(hay + len, v[p].end, strlen(v[p].end));
            len += strlen(v[p].end);
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = times & 1 ? 1 : before;
#endif
            wrong += !same_in_batches(re, vm, hay, len, 5, times & 2);
        }
        rx_free(re); rx_free(vm);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    CHECK(!wrong);
}

/* Runs and words, and at last a longer word, which is what is looked for if attempts fail close together. */
static void random_tails(void)
{
    static const char *const part[] = {"[0-9]{2}", "[0-9]+", "[a-z]+", "([a-z]+)", "[a-c]{2,3}", "[a-z]*", "[^ ]+", "[0-9]{2}-[0-9]{2}", "(?:ab|abc)", "(?:a|ba)", "x?", "[ab]{4}", "[a-e ]{5}", "[^-]*", "[^ ]{70}", "[^=]+",
#if RX_WITH_UNICODE_PERL
        "\\w+", "(\\w+)", "\\S+", "\\d{2}",
#endif
#if RX_WITH_UNICODE_CASE
        "(?i:sa)",
#endif
        "\xC3\xA9"}, *const gap[] = {" ", " ", "-", ": ", "=", "", ", ", "<"}, *const last[] = {"error", "error", "ab error", "(?:error|failed)", "eee", "timeout", "rere",
#if RX_WITH_UNICODE_CASE
        "(?i:error)", "(?i:ask)",
#endif
        }, *const noise[] = {" ", "-", "=", ": ", "12", "7", "ab", "abc", "a", "ba", "error", "error", "eee", "failed", "ERROR", "timeout", "\n", "x", "\xC3\xA9", "\xC5\xBF", "\xFF", ", ", " error", "-error", "rere", "sa", "<", "12-34 ",
        "........................................................................."};
#define ANY(a) a[rnd(sizeof a / sizeof *a)]
#ifdef RX_GUARD
    const int patterns = 250;
#else
    const int patterns = 2000;
#endif
    enum { TEXT = 4000 };
    size_t wrong = 0, chains = 0;
    char *const hay = malloc(TEXT + 100);
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (int p = 0; p < patterns; p++) {
        char pat[300] = "";
        for (uint32_t i = 1 + rnd(4); i-- > 0;) { strcat(pat, ANY(part)); strcat(pat, ANY(gap)); }
        strcat(pat, ANY(last));
        if (!rnd(3)) strcat(pat, ANY(part));
        rx_regex *re = make(pat, 0), *vm = make(pat, RX_PIKE_ONLY);
        rx_cache *cv = rx_cache_new(vm);
        rx_team *t = rx_team_new(re, 3);
        size_t bad_here = 0;
        chains += !strcmp(rx_describe(re).batch, "chain");
        for (int k = 0; k < 6; k++) {
            const char *few[6];
            for (int i = 0; i < 6; i++) few[i] = ANY(noise);
            const size_t want = rnd(k % 3 ? 500 : TEXT);
            const bool from_few = rnd(3);
            size_t len = 0;
            while (len < want) {
                const char *const b = from_few ? few[rnd(6)] : ANY(noise);
                memcpy(hay + len, b, strlen(b));
                len += strlen(b);
            }
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = k & 1 ? 1 : before;
#endif
            bad_here += !same_in_batches(re, vm, hay, len, 1 + rnd(100), k & 2);
            if (k) continue;
            rx_team_tune(t, 40 + rnd(500), rnd(700));
            bad_here += !same_by_team(t, vm, cv, hay, len);
        }
        if (bad_here) printf("%s: %zu wrong\n", pat, bad_here);
        wrong += bad_here;
        rx_team_free(t);
        rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
#undef ANY
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    free(hay);
    CHECK(!wrong);
    CHECK(!RX_BATCH || chains > (size_t)patterns / 4);
}

/* The same with texts made for the pattern: most of it has all but the last word, so that attempts fail and that word is looked for, and then some
 * that match or nearly do, also with more before the word than the search goes back over. */
static void made_tails(void)
{
    static const struct { const char *pat, *like[3]; } part[] = {{"[0-9]{2}", {"12", "07", "345"}}, {"(?:ba|a)", {"a", "ba", "ba"}}, {"[a-e]{2}", {"ab", "ae", "ce"}}, {"[a-z]+", {"ab", "error", NULL}}, {"([a-z]+)", {"x", "eeee", NULL}}, {"[a-z]*", {"", "a", NULL}}, {"[^ ]+", {"a-b", "\xC3\xA9", NULL}}, {"[^=]+", {"a b", "- error", NULL}},
        {"(?:a|ba)", {"a", "ba", "ba"}}, {"(?:ab|abc)", {"ab", "abc", "ab"}}, {"[ab]{4}", {"abab", "aaaaa", "bbbb"}}, {"[a-c]{2,3}", {"ab", "abc", "abca"}}, {"[a-z\\x{e9}]{70}", {"a", NULL, NULL}},
#if RX_WITH_UNICODE_CASE
        {"(?i:sa)", {"SA", "\xC5\xBF" "a", "sa"}}, {"(?i:k)", {"k", "\xE2\x84\xAA", "K"}},
#endif
        }, last[] = {{"error", {"error", "error", "erro"}}, {"(?:error|failed)", {"error", "failed", "faile"}}, {"eeee", {"eeee", "eeeee", "eeeeee"}}, {"aba", {"aba", "ababa", "abaaba"}},
#if RX_WITH_UNICODE_CASE
        {"(?i:error)", {"ERROR", "error", "Error"}}, {"(?i:ask)", {"ask", "a\xC5\xBFk", "AS\xE2\x84\xAA"}},
#endif
        };
    static const char *const gap[] = {" ", "-", "=", ": ", "", ""};
    enum { PARTS = sizeof part / sizeof *part, LASTS = sizeof last / sizeof *last, TEXT = 12000 };
#ifdef RX_GUARD
    const int patterns = 400;
#else
    const int patterns = 4000;
#endif
    size_t wrong = 0, chains = 0;
    char *const hay = malloc(TEXT + 4000);
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (int p = 0; p < patterns; p++) {
        char pat[300] = "";
        uint32_t n = 1 + rnd(3), a[3], g[3];
        uint32_t end = rnd(LASTS);
        for (uint32_t i = 0; i < 3; i++) { a[i] = rnd(PARTS); g[i] = rnd(6); }
        if (p % 40 == 0) { n = 3; a[0] = a[2] = 0; a[1] = 1; g[0] = g[1] = 4; g[2] = 0; }      /* words of different lengths between runs */
        if (p % 40 == 1) { n = 2; a[0] = 0; a[1] = 2; g[0] = 1; g[1] = 4; end = 2; }           /* the last word, and again one byte further on */
        for (uint32_t i = 0; i < n; i++) { strcat(pat, part[a[i]].pat); strcat(pat, gap[g[i]]); }
        strcat(pat, last[end].pat);
        rx_regex *re = make(pat, 0), *vm = make(pat, RX_PIKE_ONLY);
        chains += !strcmp(rx_describe(re).batch, "chain");
        for (int k = 0; k < 4; k++) {
            const size_t want = 500 + rnd(k ? 2500 : TEXT - 500);
            const uint32_t seldom = 2 + rnd(60);
            size_t len = 0;
            while (len < want) {
                const bool full = len > 400 && !rnd(seldom);
                for (uint32_t i = 0; i < n; i++) {
                    const char *b = part[a[i]].like[rnd(3)];
                    if (!b) {                   /* a long one, at times about as long as the search goes back */
                        const size_t l = !full || rnd(2) ? rnd(6) : rnd(3) ? 200 + rnd(100) : rnd(600);
                        for (size_t j = 0; j < l; j++) hay[len++] = "aeb"[rnd(3)];
                    } else { memcpy(hay + len, b, strlen(b)); len += strlen(b); }
                    b = gap[g[i]];
                    memcpy(hay + len, b, strlen(b)); len += strlen(b);
                }
                const char *const b = full ? last[end].like[rnd(3)] : rnd(2) ? " " : "; ";
                memcpy(hay + len, b, strlen(b)); len += strlen(b);
                if (rnd(2)) hay[len++] = "\n .-"[rnd(4)];
            }
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = k & 1 ? 1 : before;
#endif
            const bool ok = same_in_batches(re, vm, hay, len, 1 + rnd(100), k & 2);
            if (!ok) printf("%s: wrong\n", pat);
            wrong += !ok;
        }
        rx_free(re); rx_free(vm);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    free(hay);
    CHECK(!wrong);
    CHECK(!RX_BATCH || chains > (size_t)patterns / 5);
}

/* What masks have trouble with: runs longer than what they keep, characters that go on in the next block, digits that are not ASCII, and going from
 * the other search to them and back, where some match has begun. */
static void by_masks(void)
{
    static const struct { const char *pat, *fail, *run, *end; } v[] = {{"([a-z]+) ([a-z]+) error", "ab cd ", "ab", " error"}, {"[a-z]+ error", "ab ", "error", " error"}, {"[a-z ]{3}-[a-z ]+-error", "ab -", "a -error", "-error"}, {"[a-z]+ [a-z]+ error", "ab cd ", "x", " a error"}, {"[a-z]* [a-z]* [a-z]*;", "ab cd -", "x", " a ;"},
        {"([a-z]+)=([^;]*);", "ab =c ", "x y", ";"}, {"\"([a-z]+)\": ([0-9]+)", "\"ab\": \"cd\", ", " ", "\"ab\": 12"}, {"[0-9]{2}-[0-9]{2} [a-z]+ x", "12-34 ab ", "ab", "12-34 ab x"}, {"[^ ]+ [^ ]+ error", "ab cd ", "\xC3\xA9", " \xE2\x82\xAC error"},
        {"([^=]+)=([^=]*)==", "a=b ", "\xF0\x9F\x98\x80", "=x=="}, {"[a-z\\x{e9}]+ [a-z\\x{e9}]+-", "ab cd ", "a\xC3\xA9", " \xC3\xA9-"}, {"-[a-z]{3,}-[a-z]+-", "-ab-c", "abc", "-abc-d-"}, {"[a-z]+ [a-z]+ (?:error|failed)", "ab cd ", "a", " b failed"},
#if RX_WITH_UNICODE_PERL
        {"\\w+ \\w+ error", "ab cd ", "\xD0\x96", " \xD0\x96z error"}, {"\\d{2}-\\d{2} \\w+ x", "12-34 ab ", "7", "-\xD9\xA3\xD9\xA4 ab x"}, {"\\d{2}-\\d{2} \\w+ x", "12-34 ab ", ".", "\xD9\xA3\xD9\xA4-12 ab x"}, {"\\d+ \\d+ x", "1 2 ", "\xD9\xA3", " 1 x"}, {"\\w+ \\w+ \\w+", "ab ", "a", " b c"},
#endif
        };
    static const size_t around[] = {0, 1, 63, 64, 65, 500, 4000, 4096, 4200, 8192, 13000};
    enum { ROOM = 3 * (4300 + 12000 + 13100 + 100) };
    char *const hay = malloc(ROOM);
    size_t wrong = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (size_t p = 0; p < sizeof v / sizeof *v; p++) {
        rx_regex *re = make(v[p].pat, 0), *vm = make(v[p].pat, RX_PIKE_ONLY);
        const size_t nf = strlen(v[p].fail), nr = strlen(v[p].run), ne = strlen(v[p].end);
#ifdef RX_GUARD
        for (int k = 0; k < 20; k++) {
#else
        for (int k = 0; k < 120; k++) {
#endif
            size_t len = 0;
            for (uint32_t part = 1 + rnd(3); part-- > 0;) {
                for (size_t n = around[rnd(8)] + rnd(70), i = 0; i < n; i += nf) { memcpy(hay + len, v[p].fail, nf); len += nf; }
                if (!rnd(3)) for (size_t n = rnd(12000); n-- > 0;) hay[len++] = '.';        /* quiet */
                if (rnd(4)) for (size_t n = around[rnd(11)] + rnd(70), i = 0; i < n; i += nr) { memcpy(hay + len, v[p].run, nr); len += nr; }
                if (rnd(4)) { memcpy(hay + len, v[p].end, ne); len += ne; }
            }
            if (!rnd(4)) len -= rnd(6) % (len + 1);
            if (len > ROOM) abort();
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = k & 2 ? 1 : before;
#endif
            const bool ok = same_in_batches(re, vm, hay, len, k % 5 ? 300 : 1 + rnd(5), k & 4);
            if (!ok) printf("%s: wrong\n", v[p].pat);
            wrong += !ok;
        }
        rx_free(re); rx_free(vm);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    free(hay);
    CHECK(!wrong);
}

/* Patterns with \b, which is often left out or looked at only after a match is found: from any start to any end, also within a word or a
 * character, with what is not UTF-8, words longer than a block, and with several threads. */
static void word_bounds(void)
{
    static const char *const whole[] = {"\\b\\w+\\b", "\\b\\w{5,8}\\b", "\\b\\w{1,3}\\b", "\\b[A-Z]\\w*\\b", "\\b[a-c_]\\w*\\(", "\\b[A-Za-z_]\\w*\\(", "\\b([A-Z_a-z]\\w*)=(\\w+)", "\\b(([A-Zb-z])\\w*)=", "\\b(\\w+)=", "\\b(\\w*)=", "\\b0[xX][0-9a-f]+\\b", "\\b(?:\\d{1,3}\\.){3}\\d{1,3}\\b", "#[0-9a-f]{3}\\b", "\\b(ab|c)\\b(.*)", "\\b(\\w+)\\.(\\w+)\\b", "\\b\\d{2}-\\d{2}\\b",
        "\\d{1,2}:\\d{2}\\b", "\\b([a-c]\\w*)=\\w+", "\\b[a-c]+\\b", "\\b[a-c]{2,4}\\b", "\\w+\\b", "\\b\\w{2,}\\b", "[a-c]\\w*\\b", " {2,}", "a{3,}", "\\b\\w+=\\w+", "\\b\\w+=a", "\\b(\\w+) (\\w+)\\b", "\\b[A-Z][a-c]+\\b", "\\b\\d+\\b", "\\bab\\w+\\b", "ab[a-c]+\\b", "\\b(\\w+)@(\\w+)\\.(\\w{2,4})\\b", "\\b\\w* a", "\\b\\d{1,3}(?:ab|c)\\b"};
    /* and those with several runs before the first word, or one that shares members with the next */
    static const char *const calls[] = {"\\b\\w+\\s*\\(", "\\b[A-Za-z_]\\w*\\s*\\(", "[A-Za-z_]\\w*\\s*\\(", "([a-c]\\w*)\\s*=", "[A-Z]\\w* *=", "(\\w+)\\s*=\\s*(\\w+)", "\\b(\\w+)\\s*=\\s*([^;]+);", "(\\w+)\\s*=\\s*([^;\\n]+)", "(\\w+) *= *([^;\\n]+)", "(\\w+)\\s*=\\s*(.+)", "(\\w+)\\s+(\\w+)\\s*\\(", "(\\w+) +(\\w+) *\\(", "(\\w+)\\s+(\\w+)\\s*=\\s*([^;]+);",
        "\\w+\\s+a", "\\w+ +ab\\w*", "=\\s*(.+)", "=\\s+([^;]+)", "=[ab]*([^;]+);", "a\\s*[^=]+=", "\\w{2,3}\\s*=", "\\w*\\s*=", "\\w+\\s?=", "\\w+ *-*=", "\\d+\\s*[a-c]+\\s*=", "\\w+(?-u:\\s)*\\(", "(?-u:\\w)+\\s*\\(", "\\w+\\s*(?:=|:)\\s*\\w+", "\\b\\w+\\s*=\\s*\\w+\\b", "[^\\s=]+\\s*=\\s*[^\\s;]+", "=\\s*[^;]+\\b", "\\w+\\s*\\(\\s*\\)", "\\w+\\s*=\\s*ab", "\\s*=\\s*",
        "[ -]+\\w{2}[a-z]+=", "[ -]+\\w+ab", "(\\w+)\\s+(\\w+)\\s*=\\s*([^;\\n]+);", "(\\w+)\\s*=\\s*(\\w+)\\s*;", "(\\w+)=(\\w+);", "ab\\w*=[a-c]+#", "a[^ ]*([a-c]+)\\b", "(?u:[\\x{e9}\\x{e8}]+)\\w+="};
    static const char *const edge[] = {"\\b", "\\b", "\\b", "", "(?-u:\\b)"}, *const cls[] = {"\\w", "\\w", "[a-c]", "\\d", "[a-c_1]", "[A-Z]", "(?-u:\\w)", "[\\w.-]", "[^\\W\\d]", "\\s", "[^ ]", "[^;]", "[ab]", "."},
        *const times[] = {"+", "+", "*", "{2}", "{2,}", "{1,3}", "{2,5}", "", "+?", "?", "{40}"}, *const word[] = {"a", "ab", "0x", " ", "=", "(?:ab|c)", "(?:a|ab)", "(ab|1)", "-", "\\.", "@", "\\s*", "1"},
        *const bits[] = {"a", "b", "c", "ab", "ab", "1", "12", "_", "A", "AB", "X", " ", " ", "  ", "=", "(", ".", "-", "@", "#", "0x", ":", "\n", "; ", "abc", "\xC2\xA0", "\xE2\x80\x83", "\t", "\xC3\xA9", "\xD9\xA3", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "\xCC\x81", "\xC5\xBF", "\xC3", "\xA9", "\xFF", "\xE2\x82", "c\xA9="};      /* the last: \b holds before the = */
#define ONE_OF(v) v[rnd(sizeof v / sizeof *v)]
    enum { N = 5, ROOM = 7000, CAP = 256 };
#ifdef RX_GUARD
    const int patterns = 800;
#else
    const int patterns = 8000;
#endif
    size_t wrong = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (int p = 0; p < patterns; p++) {
        char pat[400], tmp[ROOM];
        size_t k = (size_t)sprintf(pat, "%s", RX_WITH_UNICODE_PERL && RX_WITH_UNICODE_WORD_BOUNDARY && rnd(8) ? "" : "(?-u)");
        if (rnd(5) < 2) k += (size_t)sprintf(pat + k, "%s", ONE_OF(calls));
        else if (rnd(3)) k += (size_t)sprintf(pat + k, "%s", ONE_OF(whole));
        else {
            k += (size_t)sprintf(pat + k, "%s", ONE_OF(edge));
            for (uint32_t i = 1 + rnd(6); i-- > 0;) { if (rnd(3)) { const char *const c = ONE_OF(cls); k += (size_t)sprintf(pat + k, "(%s%s)", c, ONE_OF(times)); } else k += (size_t)sprintf(pat + k, "%s", ONE_OF(word)); }
            k += (size_t)sprintf(pat + k, "%s", ONE_OF(edge));
        }
        rx_regex *re = make(pat, RX_BYTES), *vm = make(pat, RX_BYTES | RX_PIKE_ONLY);
        rx_cache *const c = rx_cache_new(re), *const cv = rx_cache_new(vm);
        rx_team *t = rx_team_new(re, 3);
        size_t bad_here = 0;
        for (int round = 0; round < 6; round++) {
            const char *some[7];
            for (int i = 0; i < 7; i++) some[i] = ONE_OF(bits);
            const size_t want = rnd(round ? 300 : 5000);
            size_t len = 0;
            while (len < want) { const char *const s = round & 1 ? some[rnd(7)] : ONE_OF(bits); const size_t l = strlen(s); for (size_t n = rnd(60) ? 1 : 1 + rnd(300); n-- > 0 && len + l <= ROOM; len += l) memcpy(tmp + len, s, l); }
            char *const hay = malloc(len + !len);
            memcpy(hay, tmp, len);
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = rnd(3) ? before : 1;
#endif
#if RX_BATCH
            rx_masks_after = rnd(2) ? 1 : rnd(2) ? 16 : 1000000;
            rx_far_off = rnd(3) ? 1 + rnd(60) : 4096;
#endif
            rx_iter it = rx_iter_of(hay, len), slow;
            if (rnd(2)) it.in.start = rnd((uint32_t)len + 1);
            if (!rnd(3)) it.in.end = it.in.start + rnd((uint32_t)(len - it.in.start) + 1);
            slow = it;
            rx_match m[CAP], one;
            rx_span g[CAP * N], span[N];
            const size_t cap = rnd(3) ? CAP : 1 + rnd(90);
            const bool with = rnd(2);
            bool ok = true;
            for (size_t got = 1; ok && got;) {
                got = rx_next_batch(re, c, &it, m, cap, with ? g : NULL, N);
                for (size_t j = 0; ok && j < got; j++) ok = rx_next_captures(vm, cv, &slow, &one, span, N) && one.start == m[j].start && one.end == m[j].end && (!with || !memcmp(span, g + j * N, sizeof span));
            }
            bad_here += !(ok && !rx_next(vm, cv, &slow, &one));
            if (round % 4 == 1) bad_here += !same_one_by_one(re, vm, hay, len);
            if (round < 2) { rx_team_tune(t, 40 + rnd(500), rnd(700)); bad_here += !same_by_team(t, vm, cv, hay, len); }
            free(hay);
        }
        if (bad_here) printf("%s: %zu wrong\n", pat, bad_here);
        wrong += bad_here;
        rx_team_free(t);
        rx_cache_free(c); rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
#undef ONE_OF
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
#if RX_BATCH
    rx_masks_after = 16;
    rx_far_off = 4096;
#endif
    CHECK(!wrong);
}

/* Lists of up to 64 words and some more, by themselves and with something around them. */
static void random_lists(void)
{
    static const char *const after[] = {"", "", "", "=[a-z]+", "[0-9]+", " [a-z]*,", ".*z", "([a-z]*)-([a-z]+)", "[^z]*z"
#if RX_WITH_UNICODE_WORD_BOUNDARY
        , "\\b"
#endif
        }, *const noise[] = {" ", "=", "-", "7", "z", ",", "\n", "S", "K", "\xC5\xBF", "\xE2\x84\xAA", "\xC3\xA9", "\xFF", "................................................................................................"};
    enum { NOISE = sizeof noise / sizeof *noise };
#ifdef RX_GUARD
    const int patterns = 150;
#else
    const int patterns = 1200;
#endif
    size_t wrong = 0, many = 0;
#if RX_BATCH && RX_WITH_AVX2
    const int before = rx_avx2_known;
#endif
    for (int p = 0; p < patterns; p++) {
        char word[70][16], pat[1400];
        const uint32_t n = 2 + rnd(66), letters = 2 + rnd(24), longest = 1 + rnd(10);
        const bool same_first = !rnd(4), quiet = !rnd(3);
        size_t len = (size_t)sprintf(pat, "%s(%s", RX_WITH_UNICODE_CASE && !rnd(4) ? "(?i)" : "", rnd(3) ? "?:" : "");
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t l = 1 + rnd(longest);
            for (uint32_t j = 0; j < l; j++) word[i][j] = (char)('a' + rnd(letters));
            if (same_first) word[i][0] = 'e';
            word[i][l] = 0;
            len += (size_t)sprintf(pat + len, "%s%s", i ? "|" : "", word[i]);
        }
        sprintf(pat + len, ")%s", after[rnd(sizeof after / sizeof *after)]);
        rx_regex *re = make(pat, RX_BYTES), *vm = make(pat, RX_BYTES | RX_PIKE_ONLY);
        rx_cache *cv = rx_cache_new(vm);
        rx_team *t = rx_team_new(re, 3);
        size_t bad_here = 0;
        many += strcmp(rx_describe(re).batch, "none") != 0;
        for (int k = 0; k < 8; k++) {
            char hay[3200];
            const size_t want = rnd(k % 4 ? 400 : 3000);
            const uint32_t mix = 1 + rnd(6);
            len = 0;
            while (len < want) {
                char b[128];
                strcpy(b, quiet && rnd(12) ? noise[NOISE - 1] : rnd(mix) ? noise[rnd(NOISE)] : word[rnd(n)]);
                if (!rnd(6)) for (char *q = b; *q; q++) if (*q >= 'a' && *q <= 'z') *q ^= 0x20;
                memcpy(hay + len, b, strlen(b));
                len += strlen(b);
            }
#if RX_BATCH && RX_WITH_AVX2
            rx_avx2_known = k & 1 ? 1 : before;
#endif
            bad_here += !same_in_batches(re, vm, hay, len, k % 5 ? 1 + rnd(300) : 1 + rnd(4), k & 2);
            if (k % 4) continue;
            rx_team_tune(t, 40 + rnd(500), rnd(700));
            bad_here += !same_by_team(t, vm, cv, hay, len);
        }
        if (bad_here) printf("%s: %zu wrong\n", pat, bad_here);
        wrong += bad_here;
        rx_team_free(t);
        rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
#if RX_BATCH && RX_WITH_AVX2
    rx_avx2_known = before;
#endif
    CHECK(!wrong);
    CHECK(!RX_BATCH || many > (size_t)patterns / 2);
    for (uint32_t n = 63; n < 67; n++) {        /* no two have a common beginning, so that they stay words */
        char pat[400] = "";
        for (uint32_t i = 0; i < n; i++) sprintf(pat + strlen(pat), "%s%c%cx%c", i ? "|" : "", 'a' + i % 26, 'a' + i / 26, 'a' + i % 7);
        rx_regex *re = make(pat, 0);
        CHECK(!strcmp(rx_describe(re).batch, RX_BATCH && n <= 64 ? "words" : "none"));
        rx_free(re);
    }
    for (uint32_t depth = 8; depth < 40; depth++) {     /* (?:(?:a?b)?c)?z and so on: lists are only made of what is not nested too deeply */
        char pat[400] = "", hay[80] = "";
        for (uint32_t i = 0; i < depth; i++) strcat(pat, "(?:");
        for (uint32_t i = 0; i < depth; i++) sprintf(pat + strlen(pat), "%c)?", 'a' + i % 25);
        strcat(pat, "z");
        for (uint32_t i = depth / 2; i < depth; i++) sprintf(hay + strlen(hay), "%c", 'a' + i % 25);
        strcat(hay, "z az");
        rx_regex *re = make(pat, RX_BYTES), *vm = make(pat, RX_BYTES | RX_PIKE_ONLY);
        CHECK(same_in_batches(re, vm, hay, strlen(hay), 8, false));
        rx_free(re); rx_free(vm);
    }
}

/* The engines get a part of the text after a letter that (?i) adds, and a longer word may go on past that part. */
#if RX_WITH_UNICODE_CASE
static void cut_words(void)
{
    rx_regex *re = make("(?i)abs|ab", 0);
    size_t wrong = 0;
    for (size_t d = 200; d < 700; d++) {
        char hay[800];
        memset(hay, ' ', sizeof hay);
        memcpy(hay + 10, "\xC5\xBF", 2);
        memcpy(hay + 10 + d, "abs", 3);
        rx_cache *c = rx_cache_new(re);
        rx_iter it = rx_iter_of(hay, sizeof hay);
        rx_match m[4];
        wrong += rx_next_batch(re, c, &it, m, 4, NULL, 0) != 1 || m[0].start != 10 + d || m[0].end != 13 + d;
        rx_cache_free(c);
    }
    CHECK(!wrong);
    rx_free(re);
    re = make("(?i)(as)([^-]*)-", 0);           /* that may be long, and what does not end is only looked at once */
    for (size_t d = 0; d < 700; d += 7) {
        char hay[900];
        memset(hay, ' ', sizeof hay);
        memcpy(hay + 5, "a\xC5\xBF", 3);
        memcpy(hay + 10 + d, "as", 2);
        rx_cache *c = rx_cache_new(re);
        rx_iter it = rx_iter_of(hay, sizeof hay);
        rx_match m[4];
        rx_span g[12];
        wrong += rx_next_batch(re, c, &it, m, 4, g, 3) != 0;
        if (d > 20) hay[9 + d] = '-';
        hay[850] = '-';
        it = rx_iter_of(hay, sizeof hay);
        const size_t end = d > 20 ? 10 + d : 851;
        size_t n = 0;                           /* together or one by one */
        for (size_t k; n < 4 && (k = rx_next_batch(re, c, &it, m + n, 4 - n, g + 3 * n, 3)); ) n += k;
        wrong += n != (d > 20 ? 2 : 1) || m[0].start != 5 || m[0].end != end || g[1].end != 8 || g[2].start != 8 || g[2].end != end - 1;
        if (d > 20) wrong += m[1].start != 10 + d || m[1].end != 851 || g[5].start != 12 + d;
        rx_cache_free(c);
    }
    CHECK(!wrong);
    rx_free(re);
}
#endif

/* ---- several threads ------------------------------------------------------------------------ */

typedef struct { rx_match *m; uint8_t *times; size_t cap, past; } collected;
static void collect(void *user, size_t first, const rx_match *m, size_t n)
{
    collected *const c = user;          /* no two threads have the same ones */
    if (!n || first > c->cap || n > c->cap - first) { __atomic_add_fetch(&c->past, 1, __ATOMIC_RELAXED); return; }
    memcpy(c->m + first, m, n * sizeof *m);
    for (size_t i = 0; i < n; i++) c->times[first + i]++;
}
static bool same_by_team(rx_team *t, const rx_regex *vm, rx_cache *cv, const char *hay, size_t len)
{
    collected c = {malloc((len + 2) * sizeof(rx_match)), calloc(len + 2, 1), len + 1, 0};      /* empty ones: at most one more than bytes */
    const size_t n = rx_team_find(t, hay, len, collect, &c);
    rx_iter it = rx_iter_of(hay, len);
    rx_match m;
    size_t i = 0;
    bool ok = !c.past;
    while (ok && rx_next(vm, cv, &it, &m)) {
        ok = i < n && c.times[i] == 1 && c.m[i].start == m.start && c.m[i].end == m.end && c.m[i].pattern == m.pattern;
        i++;
    }
    ok = ok && i == n && !c.times[n];
    free(c.m); free(c.times);
    return ok;
}
static void teams(void)
{
    enum { P = 1, B = 2, F = 4 };                       /* needs the tables for \\w; or those for \\b; or case folding */
    static const struct { const char *pat; bool splits, shape; int needs; } pats[] = {
        {"[a-z]+", 1, 1, 0}, {"\\w+", 1, 1, P}, {"[a-z]{3,}", 1, 1, 0}, {"\\w{2,4}", 1, 1, P}, {"[a-z]{1,3}", 1, 1, 0}, {"[^,]+", 1, 1, 0}, {"[^,]{64,}", 1, 1, 0}, {"[A-Za-z_]\\w*", 1, 1, P}, {"[A-Z][a-z]*", 1, 1, 0}, {"[A-Z][a-z]{2,}", 1, 1, 0},
        {"\"[^\"]*\"", 1, 1, 0}, {"\"[^\"\\n]+\"", 1, 1, 0}, {"\"\\w*\"", 1, 1, P}, {"<[^>]*>", 1, 1, 0}, {"\\{[^{}]*\\}", 1, 1, 0}, {"\\d{4}-\\d{2}-\\d{2}", 1, 1, P}, {"[0-9a-f]{8}", 1, 1, 0}, {"a.c", 1, 1, 0},
        {"([a-z]+)=([a-z]+)", 1, 1, 0}, {"[^,]+,[^,]+", 1, 1, 0}, {"[^=]+=[^=]+", 1, 1, 0}, {"ab\\w+", 1, 1, P}, {"a[^>]*>", 1, 1, 0}, {"foo[^>]*>", 1, 1, 0}, {"foobar[^>orb]*>", 1, 1, 0}, {"bar[^>r]*>", 1, 1, 0}, {"\\b(?:foo|zebra)[^,]*,", 1, 1, B}, {"(?i)ab[^\"]*\"", 1, 1, F}, {"(?:a|ab)[^b]*b", 0, 1, 0}, {"(?:foo|foobar)[^r=]+", 1, 1, 0}, {"[a-z]+=[a-z]+ [0-9]+", 1, 1, 0}, {"ab[^>\\n]*>[^<\\n]*<", 1, 1, 0}, {"\\w+-\\w+-", 1, 1, P}, {"(?:foo|foobar) ([a-z]*) ", 1, 1, 0}, {"[a-z]{2,5}=\\w{1,3}", 1, 0, P}, {"a[^>]*>[0-9]", 0, 1, 0}, {"(?i)ab[- ]+k[- ]*", 1, 1, F}, {"foo|foobar", 1, 0, 0}, {"(?:a|ab|foo|zebra|42|7|dead|beef|bar|b)[^<]*<", 0, 1, 0}, {"(?:foo|zebra|42|7|dead|Az|AB|CD|EF|GH)[^<]*<", 1, 1, 0}, {"a|ab|foo|zebra|42|7|dead|beef|bar|b", 1, 0, 0}, {"abc|ab|a", 1, 0, 0}, {"\\bab\\b", 1, 0, B}, {"(?i)\\b(?:zebra|foo|foobar)\\b", 1, 0, B | F}, {"a.{0,20}?b", 1, 0, 0}, {"a.{0,20}b|a", 1, 0, 0}, {"(?m)^.{1,30}$", 1, 0, 0},
        {"[ab]{2,9}c?", 1, 0, 0}, {"(?i)ab|zebra", 1, 0, F}, {"^a", 1, 0, 0}, {"[ab]$", 1, 0, 0}, {"\\b\\w{1,9}\\b,?", 1, 0, P | B},
        {"ab.*foo", 1, 1, 0}, {"ab.*?foo", 1, 1, 0}, {"a.*b.*?[<>]", 1, 1, 0}, {"foo.+zebra [a-z]*", 1, 1, 0}, {"[a-z]+-.*=", 1, 1, 0}, {"ab[^>]*foo", 0, 1, 0},
        {"a*", 0, 0, 0}, {"a?", 0, 0, 0}, {"a.*b|a", 0, 0, 0}, {"[a-z]+?=", 1, 1, 0}, {"", 0, 0, 0}, {"a{4001}", 0, 0, 0}, {"\\b", 0, 0, B}};
    static const char *const text[] = {"a", "b", "ab", "abc", "zebra", " ", " ", "-", "=", ",", "\"", "\"", "<", ">", "{", "}", "7", "42", "2026-07-01", "2026-12-1234-56-78", "Az_9", "\n", "deadbeef", "foobar",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "\xC3\xA9", "\xD1\x81\xD0\xB5", "\xD9\xA3", "\xE6\x97\xA5", "\xF0\x9F\x98\x80", "\xC3", "\xA9", "\xFF"};
    enum { VALID = 30, ALL = sizeof text / sizeof *text, LONG = 200000 };
    size_t wrong = 0;
    char *const big = malloc(LONG);
#ifdef RX_GUARD
    const int rounds = 12;
#else
    const int rounds = 60;
#endif
    for (size_t p = 0; p < sizeof pats / sizeof *pats; p++) {
        if (((pats[p].needs & P) && !RX_WITH_UNICODE_PERL) || ((pats[p].needs & B) && !RX_WITH_UNICODE_WORD_BOUNDARY) || ((pats[p].needs & F) && !RX_WITH_UNICODE_CASE)) continue;
        rx_regex *re = make(pats[p].pat, RX_BYTES), *vm = make(pats[p].pat, RX_BYTES | RX_PIKE_ONLY);
        const bool splits = pats[p].splits && (RX_BATCH || !pats[p].shape || rx_describe(vm).splits);
        CHECK(rx_describe(re).splits == splits);
        rx_cache *c = rx_cache_new(re), *cv = rx_cache_new(vm);
        size_t bad_here = 0;
        for (size_t threads = 1; threads < 8; threads += 2) {
            rx_team *t = rx_team_new(re, threads);
            CHECK(t && rx_team_threads(t) == (splits && RX_WITH_THREADS ? threads : 1));
            for (int k = 0; k < rounds; k++) {
                const uint32_t kinds = k % 3 ? VALID : ALL, few = 1 + rnd(kinds), from = rnd(kinds - few + 1);
                const size_t want = rnd(k % 5 ? 2500 : 6000);
                char tmp[6100];
                size_t len = 0;
                while (len < want) { const char *s = text[k % 2 ? rnd(kinds) : from + rnd(few)]; memcpy(tmp + len, s, strlen(s)); len += strlen(s); }
                char *const hay = malloc(len + !len);
                memcpy(hay, tmp, len);
                rx_team_tune(t, 40 + rnd(500), rnd(700));
                bad_here += !same_by_team(t, vm, cv, hay, len);
                free(hay);
            }
            rx_team_tune(t, 0, 4096);           /* as it is used; against one thread, as the Pike VM is slow */
            for (int k = 0; k < 3; k++) {
                size_t len = 0;
                while (len < LONG - 100) { const char *s = text[rnd(VALID)]; memcpy(big + len, s, strlen(s)); len += strlen(s); }
                if (k == 1) for (size_t i = LONG / 3; i < LONG / 3 * 2; i++) if (strchr(">}\"=,", big[i])) big[i] = "a<{"[i % 3];       /* long without an end */
                bad_here += !same_by_team(t, re, c, big, len);
                CHECK(rx_team_find(t, big, len, NULL, NULL) == rx_team_find(t, big, len, NULL, NULL));
            }
            CHECK(!rx_team_find(t, "", 0, NULL, NULL) == !rx_is_match(re, c, "", 0));
            rx_team_free(t);
        }
        if (bad_here) printf("%s: %zu wrong with several threads\n", pats[p].pat, bad_here);
        wrong += bad_here;
        rx_cache_free(c); rx_cache_free(cv);
        rx_free(re); rx_free(vm);
    }
    free(big);
    CHECK(!wrong);
    rx_team_free(NULL);
    {   /* words across the border of two pieces, with a run that goes on past what the first may look at */
        rx_regex *of = make("foobar[^>orb]*>", 0);
        rx_cache *cf = rx_cache_new(of);
        rx_team *two = rx_team_new(of, 3);
        rx_team_tune(two, 1000, 200);
        size_t missed = 0;
        for (size_t at = 985; at < 1010; at++) {
            char hay[3000];
            memset(hay, ' ', sizeof hay);
            memcpy(hay + at, "foobar", 6);
            hay[2500] = '>';
            missed += !same_by_team(two, of, cf, hay, sizeof hay) || rx_team_find(two, hay, sizeof hay, NULL, NULL) != 1;
        }
        CHECK(!missed);
        rx_team_free(two);
        rx_cache_free(cf);
        rx_free(of);
    }
    static const rx_str set[] = {{"foo", 3}, {"ab?", 3}, {"[0-9]{2}", 8}};
    rx_regex *re;
    CHECK(!rx_compile_set(set, 3, &(rx_options){.flags = RX_BYTES}, &re, NULL) && rx_describe(re).splits);
    rx_cache *c = rx_cache_new(re);
    rx_team *t = rx_team_new(re, 0);            /* as many as there are processors */
    CHECK(t && rx_team_threads(t));
    rx_team_tune(t, 7, 0);
    CHECK(same_by_team(t, re, c, "foo ab a 42 12foo-abfoo123 77 a", 31));
#ifdef RX_GUARD
    rx_team_free(t);
    rx_free(re); rx_cache_free(c);
    re = make("[a-z]+", RX_BYTES);
    c = rx_cache_new(re);
    char hay[9000];
    for (size_t i = 0; i < sizeof hay; i++) hay[i] = "ab "[rnd(3)];
    const long live = guard_live();
    for (long n = 0; n < 12; n++) {             /* no team; or one that has no memory for what it guesses */
        for (guard_all = 0; guard_all < 2; guard_all++) {
            guard_left = n;
            t = rx_team_new(re, 3);
            guard_left = -1;
            if (t) {
                rx_team_tune(t, 700, 100);
                guard_left = guard_all ? 0 : n;
                const size_t found = rx_team_find(t, hay, sizeof hay, NULL, NULL);
                guard_left = -1;
                CHECK(found == rx_team_find(t, hay, sizeof hay, NULL, NULL) && same_by_team(t, re, c, hay, sizeof hay));
                rx_team_free(t);
            } else CHECK(n < 40);
            CHECK(guard_live() == live);
        }
    }
    guard_all = 0;
    t = NULL;
#endif
    rx_team_free(t);
    rx_cache_free(c);
    rx_free(re);
}

int main(void)
{
    unicode();
    engines();
    same_answers();
    options();
    reuse();
    many_patterns();
    in_groups();
    batches();
    found_by_chance();
    batch_places();
    words_and("words", ONLY_WORDS);
    words_and("phrase", PHRASES);
    words_and("chain", CHAINS);
    random_chains();
    random_parts();
    random_lines();
    line_jumps();
    skipping_again();
    long_starts();
    random_tails();
    made_tails();
    by_masks();
    random_lists();
    word_bounds();
#if RX_WITH_UNICODE_CASE
    cut_words();
    quiet_text();
#endif
    long_gaps();
    teams();
#if RX_WITH_UNICODE_PERL && RX_WITH_UNICODE_CASE && RX_WITH_UNICODE_WORD_BOUNDARY
    runs();
#endif
#if RX_WITH_UNICODE_WORD_BOUNDARY && RX_WITH_UNICODE_PERL
    wide();
#if RX_WITH_LAZY_DFA
    backwards();
#endif
#endif
    sizes();
#ifdef RX_GUARD
    out_of_memory();
#endif
    shrink();
#if RX_WITH_PREFILTER
    vectors();
#endif
#if RX_WITH_FULL_DFA
    table_skips();
#endif
#if RX_WITH_LAZY_DFA
    long_runs();
    tight_runs();
    clears();
#endif
    escaping();
    own();
    messages();
    groups_and_sets();
    printf("features: %d checks, %d failed\n", run, bad);
#ifdef RX_GUARD
    if (guard_live()) { printf("%ld allocations not freed\n", guard_live()); return 1; }
#endif
    return bad != 0;
}
