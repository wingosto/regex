/* API-level tests: errors, groups, replacement, limits. Many are ported from upstream's
 * tests/{misc,regression,replace}.rs and the parser's own unit tests. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "rx_automata.h"

static int run, bad;
#define CHECK(x) do { run++; if (!(x)) { bad++; printf("FAIL unit.c:%d: %s\n", __LINE__, #x); } } while (0)

static rx_status try_flags(const char *p, uint32_t flags, rx_error *e)
{
    rx_regex *re;
    rx_options o = {.flags = flags};
    rx_status s = rx_compile(p, strlen(p), &o, &re, e);
    rx_free(re);
    return s;
}
static void err_at(int line, const char *p, uint32_t flags, rx_status want, size_t start, size_t end)
{
    rx_error e;
    rx_status s = try_flags(p, flags, &e);
    run++;
    if (s == want && (s == RX_OK || (e.start == start && e.end == end))) return;
    bad++;
    printf("FAIL unit.c:%d: %s: got '%s' at %zu..%zu, want '%s' at %zu..%zu\n", line, p, rx_strerror(s), e.start, e.end, rx_strerror(want), start, end);
}
#define ERR(p, code, s, e) err_at(__LINE__, p, 0, code, s, e)
#define OKAY(p) err_at(__LINE__, p, 0, RX_OK, 0, 0)

static void replace_is(int line, const char *p, const char *hay, size_t limit, const char *with, bool expand, const char *want)
{
    rx_regex *re;
    rx_buf b = {0};
    run++;
    if (rx_compile(p, strlen(p), NULL, &re, NULL) != RX_OK) { bad++; printf("FAIL unit.c:%d: does not compile\n", line); return; }
    rx_cache *c = rx_cache_new(re);
    bool ok = rx_replace(re, c, hay, strlen(hay), limit, with, strlen(with), expand, &b);
    if (!ok || b.len != strlen(want) || memcmp(b.ptr, want, b.len)) { bad++; printf("FAIL unit.c:%d: got '%.*s', want '%s'\n", line, (int)b.len, b.ptr, want); }
    free(b.ptr);
    rx_cache_free(c);
    rx_free(re);
}
#define REPL(p, hay, limit, with, want) replace_is(__LINE__, p, hay, limit, with, true, want)

static bool matches(const char *p, uint32_t flags, const char *hay, size_t n)
{
    rx_regex *re;
    rx_options o = {.flags = flags};
    if (rx_compile(p, strlen(p), &o, &re, NULL) != RX_OK) { printf("does not compile: %s\n", p); return false; }
    rx_cache *c = rx_cache_new(re);
    bool r = rx_is_match(re, c, hay, n);
    rx_cache_free(c);
    rx_free(re);
    return r;
}
#define MATCH(p, hay) matches(p, 0, hay, strlen(hay))

static void errors(void)
{
    ERR("(", RX_E_GROUP_UNCLOSED, 0, 1);            ERR("a)", RX_E_GROUP_UNOPENED, 1, 2);
    ERR("(a", RX_E_GROUP_UNCLOSED, 0, 1);           ERR("(a|b", RX_E_GROUP_UNCLOSED, 0, 1);
    ERR("(*)", RX_E_REP_MISSING, 1, 1);             ERR("(?:?)", RX_E_REP_MISSING, 3, 3);
    ERR("(?)", RX_E_REP_MISSING, 1, 1);             ERR("*", RX_E_REP_MISSING, 0, 0);
    ERR("(?m){1,1}", RX_E_REP_MISSING, 4, 4);       ERR("a|*", RX_E_REP_MISSING, 2, 2);
    ERR("a{", RX_E_REP_COUNT_UNCLOSED, 1, 2);       ERR("a{}", RX_E_REP_COUNT_EMPTY, 2, 2);
    ERR("a{9", RX_E_REP_COUNT_UNCLOSED, 1, 3);      ERR("a{2,1}", RX_E_REP_COUNT_INVALID, 1, 6);
    ERR("a{9999999999}", RX_E_DECIMAL_INVALID, 2, 12); ERR("a{,5}", RX_E_REP_COUNT_EMPTY, 2, 2);
    ERR("[a", RX_E_CLASS_UNCLOSED, 0, 1);           ERR("[z-a]", RX_E_CLASS_RANGE_INVALID, 1, 4);
    ERR("[a-\\d]", RX_E_CLASS_RANGE_LITERAL, 3, 5); ERR("[\\b]", RX_E_CLASS_ESCAPE_INVALID, 1, 3);
    ERR("\\", RX_E_ESCAPE_EOF, 0, 1);               ERR("\\y", RX_E_ESCAPE_UNRECOGNIZED, 0, 2);
    ERR("\\1", RX_E_BACKREFERENCE, 0, 2);           ERR("(?=a)", RX_E_LOOKAROUND, 0, 3);
    ERR("(?<!a)", RX_E_LOOKAROUND, 0, 4);           ERR("\\x{}", RX_E_ESCAPE_HEX_EMPTY, 2, 4);
    ERR("\\x{D800}", RX_E_ESCAPE_HEX_INVALID, 3, 7); ERR("\\xG", RX_E_ESCAPE_HEX_DIGIT, 2, 3);
    ERR("(?i-", RX_E_FLAG_EOF, 4, 4);               ERR("(?i-)", RX_E_FLAG_DANGLING_NEGATION, 3, 4);
    ERR("(?ii)", RX_E_FLAG_DUPLICATE, 3, 4);        ERR("(?--i)", RX_E_FLAG_REPEATED_NEGATION, 3, 4);
    ERR("(?a)", RX_E_FLAG_UNRECOGNIZED, 2, 3);      ERR("(?P<", RX_E_GROUP_NAME_EOF, 4, 4);
    ERR("(?P<>a)", RX_E_GROUP_NAME_EMPTY, 4, 4);    ERR("(?P<5>a)", RX_E_GROUP_NAME_INVALID, 4, 5);
    ERR("(?P<a>.)(?P<a>.)", RX_E_GROUP_NAME_DUPLICATE, 12, 13);
    ERR("\\pG", RX_E_PROPERTY_NOT_FOUND, 0, 3);     ERR("\\p{sc:Nope}", RX_E_PROPERTY_VALUE_NOT_FOUND, 0, 11);
    ERR("\\b{foo}", RX_E_WORD_UNRECOGNIZED, 3, 6);  ERR("\\b{start", RX_E_WORD_UNCLOSED, 2, 8);
    ERR("(?-u)\\pL", RX_E_UNICODE_NOT_ALLOWED, 5, 8); ERR("(?-u)\\xFF", RX_E_INVALID_UTF8, 5, 9);
    ERR("(?-u).", RX_E_INVALID_UTF8, 5, 6);         ERR("(?-u)\\W", RX_E_INVALID_UTF8, 5, 7);
    CHECK(try_flags("(?-u)\\xFF.\\W[^a]", RX_BYTES, NULL) == RX_OK);
    CHECK(try_flags("\xFF", 0, NULL) == RX_E_PATTERN_UTF8);
    ERR(" {2147483516}{2147483416}{5}", RX_E_TOO_BIG, 0, 0);
    ERR("\\w{10000}", RX_E_TOO_BIG, 0, 0);
    ERR("(((((((((x{100}){100}){100}){100}){100}){100}){100}){100}){100})", RX_E_TOO_BIG, 0, 0);
    OKAY("(((?x)))"); OKAY("(){4294967294}"); OKAY("^.{1,2500}"); OKAY("[^\\x{0}-\\x{D7FF}\\x{E000}-\\x{10FFFF}]");
    OKAY("(\\d+\\s?(years|year|y))?\\s?(\\d+\\s?(months|month|m))?\\s?(\\d+\\s?(weeks|week|w))?\\s?(\\d+\\s?(days|day|d))?");
    OKAY("(?<named>a)(?P<n\xC3\xA9\x31.x[0]>b)"); OKAY("\\<a\\>\\b{start-half}\\b{2}\\ \\-\\/\\!"); OKAY("[[:alpha:][:^digit:]--[aeiou]&&\\p{Greek}~~b]");

    /* nest limit, counted as upstream counts it */
    static const struct { const char *p; uint32_t limit; bool ok; } nest[] = {
        {"a", 1, true}, {"a+", 1, true}, {"(a)+", 1, false}, {"(a)+", 2, true}, {"a+*", 1, false}, {"ab", 1, true},
        {"a|b", 1, true}, {"ab*", 1, false}, {"ab*", 2, true}, {"[a]", 1, true}, {"[ab]", 1, false}, {"[ab]", 2, true},
        {"[ab[cd]]", 3, false}, {"[ab[cd]]", 4, true}, {"[a--b]", 1, false}, {"[a--b]", 2, true}, {"[a--bc]", 2, false}, {"[a--bc]", 3, true},
    };
    for (size_t i = 0; i < sizeof nest / sizeof *nest; i++) {
        rx_regex *re;
        rx_options o = {.nest_limit = nest[i].limit};
        bool ok = rx_compile(nest[i].p, strlen(nest[i].p), &o, &re, NULL) == RX_OK;
        if (ok != nest[i].ok) printf("nest %s limit %u: %d\n", nest[i].p, nest[i].limit, ok);
        CHECK(ok == nest[i].ok);
        rx_free(re);
    }
    enum { DEEP = 100000 };
    char *p = malloc(DEEP + 1);
    p[DEEP] = 0;
    memset(p, '(', DEEP); CHECK(try_flags(p, 0, NULL) == RX_E_NEST_LIMIT);
    memset(p, '[', DEEP); CHECK(try_flags(p, 0, NULL) == RX_E_NEST_LIMIT);
    memset(p, '*', DEEP); p[0] = 'a'; CHECK(try_flags(p, 0, NULL) == RX_E_NEST_LIMIT);
    memset(p, '|', DEEP); CHECK(try_flags(p, 0, NULL) == RX_OK);
    free(p);
}

static void groups(void)
{
    const char *p = "(.)(?P<a>a)?(.)(?P<b>.)";
    rx_regex *re;
    CHECK(rx_compile(p, strlen(p), NULL, &re, NULL) == RX_OK);
    rx_cache *c = rx_cache_new(re);
    rx_input in = rx_input_of("abc", 3);
    rx_match m;
    rx_span g[7];
    CHECK(rx_group_count(re, 0) == 5);
    CHECK(rx_group_name(re, 0, 1).ptr == NULL && rx_group_name(re, 0, 4).len == 1 && *rx_group_name(re, 0, 4).ptr == 'b');
    CHECK(rx_group_index(re, 0, "a", 1) == 2 && rx_group_index(re, 0, "zz", 2) == RX_NONE);
    CHECK(rx_captures(re, c, &in, &m, g, 7));
    CHECK(m.start == 0 && m.end == 3 && g[0].end == 3 && g[2].start == RX_NONE && g[4].start == 2 && g[4].end == 3);
    CHECK(g[5].start == RX_NONE && g[6].end == RX_NONE);
    CHECK(rx_captures(re, c, &in, &m, NULL, 0));
    in.end = 4;                                 /* out of bounds is refused, not read */
    CHECK(!rx_find(re, c, &in, &m));
    in.end = 0; in.start = 1;
    CHECK(!rx_find(re, c, &in, &m));
    rx_cache_free(c);
    rx_free(re);

    /* an empty set matches nothing; a set reports which patterns match */
    CHECK(rx_compile_set(NULL, 0, NULL, &re, NULL) == RX_OK);
    c = rx_cache_new(re);
    CHECK(c && !rx_is_match(re, c, "abc", 3));
    rx_cache_free(c); rx_free(re);
    rx_str set[] = {{"foo", 3}, {"\\d+", 3}, {"o$", 2}};
    rx_options o = {.flags = RX_MATCH_ALL};
    uint8_t hit[3];
    CHECK(rx_compile_set(set, 3, &o, &re, NULL) == RX_OK);
    c = rx_cache_new(re);
    in = rx_input_of("a foo", 5);
    CHECK(rx_which(re, c, &in, hit) == 2 && hit[0] && !hit[1] && hit[2]);
    rx_cache_free(c); rx_free(re);
    rx_str broken[] = {{"a", 1}, {"(", 1}};
    rx_error e;
    CHECK(rx_compile_set(broken, 2, NULL, &re, &e) == RX_E_GROUP_UNCLOSED && e.pattern == 1 && re == NULL);
}

static void unicode(void)
{
    CHECK(MATCH("^\\p{Greek}+$", "\xCE\xB1\xCE\xB2\xCE\xB3"));
    CHECK(MATCH("^\\p{ greek }+$", "\xCE\xB1") && MATCH("^\\p{isGreek}$", "\xCE\xB1") && MATCH("^\\p{sc=Grek}$", "\xCE\xB1"));
    CHECK(!MATCH("\\P{Greek}", "\xCE\xB1") && !MATCH("\\p{sc!=Greek}", "\xCE\xB1"));
    CHECK(MATCH("(?i)^\xCE\xA3$", "\xCF\x82"));                 /* capital sigma, final sigma */
    CHECK(MATCH("(?i)^k$", "\xE2\x84\xAA"));                    /* the Kelvin sign */
    CHECK(MATCH("^\\p{age=3.0}$", "a") && !MATCH("^\\p{age=3.0}$", "\xF0\x9F\x98\x80") && MATCH("^\\p{age=6.1}$", "\xF0\x9F\x98\x80"));
    CHECK(MATCH("^\\p{Emoji}$", "\xF0\x9F\x98\x80") && MATCH("^\\p{gcb=Extend}$", "\xCC\x81") && MATCH("^\\pN$", "\xC2\xBD"));
    CHECK(MATCH("^\\p{cf}$", "\xC2\xAD") && MATCH("^\\p{sc}$", "$") && MATCH("^\\p{any}$", "\xF4\x8F\xBF\xBF"));
    CHECK(!matches("^.$", RX_BYTES, "\xED\xA0\x80", 3) && !matches(".", RX_BYTES, "\xFF", 1));
    /* a range written across the surrogates must not match their (invalid) encodings */
    CHECK(!matches("[\\x{D000}-\\x{F000}]", RX_BYTES, "\xED\xA0\x80", 3) && matches("^[\\x{D000}-\\x{F000}]$", RX_BYTES, "\xEE\x80\x80", 3));
    CHECK(!matches("\\p{any}", RX_BYTES, "\xED\xBF\xBF", 3));
    CHECK(!matches("\\bs(?:[ab])", RX_BYTES, "s\xE4", 2));
    CHECK(!MATCH("(?i:(?:\\b|_)win(?:32|64|dows)?(?:\\b|_))", "ubi-Darwin-x86_64.tar.gz"));
    CHECK(MATCH("(?i:(?:\\b|_)win(?:32|64|dows)?(?:\\b|_))", "ubi-Windows-x86_64.zip"));
}

static void linear(void)
{
    /* a pattern whose DFA has 2^20 states must still finish, by giving up on the DFA */
    enum { N = 100000 };
    char *h = malloc(N + 21);
    for (int i = 0; i < N; i++) h[i] = i % 3 ? '0' : '1';
    h[N] = '1';
    for (int i = 0; i < 20; i++) h[N + 1 + i] = i % 3 ? '0' : '1';
    CHECK(matches("[01]*1[01]{20}$", 0, h, N + 21));
    memset(h, 'a', N);
    CHECK(!matches("(a+)+b", 0, h, N) && !matches("(a*)*(a*)*c", RX_NO_DFA, h, N / 10));
    free(h);
}

static void replacement(void)
{
    REPL("[0-9]", "age: 26", 1, "Z", "age: Z6");
    REPL("[0-9]+", "age: 26", 1, "Z", "age: Z");
    REPL("[0-9]", "age: 26", 0, "Z", "age: ZZ");
    REPL("([^ ]+)[ ]+([^ ]+)", "w1 w2", 1, "$2 $1", "w2 w1");
    REPL("([^ ]+)[ ]+([^ ]+)", "w1 w2", 1, "$2 $$1", "w2 $1");
    REPL("(?P<first>[^ ]+)[ ]+(?P<last>[^ ]+)(?P<space>[ ]*)", "w1 w2 w3 w4", 0, "$last $first$space", "w2 w1 w4 w3");
    REPL("^[ \t]+|[ \t]+$", " \t  trim me\t   \t", 0, "", "trim me");
    REPL("(.)(.)", "ab", 1, "$1-$2", "a-b");
    REPL("([a-z]+) ([a-z]+)", "a b", 0, "$2 $$c $1", "b $c a");
    replace_is(__LINE__, "([^ ]+)[ ]+([^ ]+)", "w1 w2", 1, "$2 $1", false, "$2 $1");
    REPL("foo", "foobar", 0, "", "bar");
    REPL("^", "bar", 1, "foo", "foobar");
    REPL("(.)", "b", 0, "${1}a $1a", "ba ");
    REPL("([0-9])", "age: 1234", 2, "${1}Z", "age: 1Z2Z34");
    REPL("", "abc", 0, "-", "-a-b-c-");
    REPL("b", "abc", 0, "$ ${0} ${ $", "a$ b ${ $c");
    REPL("b", "abc", 0, "[${ ${0}]", "a[]c");      /* a braced name runs to the next }, whatever is in it */
    REPL("x", "abc", 0, "y", "abc");
}

/* Splits and joins the pieces with '|', to compare with one string. limit SIZE_MAX: rx_split_of. */
static void split_is(int line, const char *p, uint32_t flags, const char *hay, size_t limit, const char *want)
{
    static const uint32_t engines[] = {0, RX_PIKE_ONLY};
    for (int e = 0; e < 2; e++) {
        rx_regex *re;
        rx_options o = {.flags = flags | engines[e]};
        rx_buf b = {0};
        rx_span s;
        run++;
        if (rx_compile(p, strlen(p), &o, &re, NULL) != RX_OK) { bad++; printf("FAIL unit.c:%d: does not compile\n", line); return; }
        rx_cache *c = rx_cache_new(re);
        rx_split sp = limit == SIZE_MAX ? rx_split_of(hay, strlen(hay)) : rx_splitn_of(hay, strlen(hay), limit);
        while (rx_next_piece(re, c, &sp, &s) && b.len < 1000) { rx_buf_put(&b, hay + s.start, s.end - s.start); rx_buf_put(&b, "|", 1); }
        if (rx_next_piece(re, c, &sp, &s) || b.len != strlen(want) || (b.len && memcmp(b.ptr, want, b.len))) {
            bad++;
            printf("FAIL unit.c:%d: split gave '%.*s', want '%s'\n", line, (int)b.len, b.ptr ? b.ptr : "", want);
        }
        free(b.ptr);
        rx_cache_free(c);
        rx_free(re);
    }
}
#define SPLIT(p, hay, want) split_is(__LINE__, p, 0, hay, SIZE_MAX, want)
#define SPLITN(p, hay, n, want) split_is(__LINE__, p, 0, hay, n, want)

static void splitting(void)             /* mostly the examples in upstream's documentation */
{
    SPLIT("[ \\t]+", "a b \t  c\td    e", "a|b|c|d|e|");
    SPLIT(" ", "", "|");                        SPLIT("X", "abc", "abc|");
    SPLIT("X", "lionXXtigerXleopard", "lion||tiger|leopard|");
    SPLIT("X", "XXXXaXXbXc", "||||a||b|c|");    SPLIT("/", "(///)", "(|||)|");
    SPLIT("0", "010", "|1||");                  SPLIT(" +", "    a  b c", "|a|b|c|");
    SPLIT("", "rust", "|r|u|s|t||");            SPLIT("", "\xE2\x98\x83", "|\xE2\x98\x83||");
    split_is(__LINE__, "", RX_BYTES, "\xE2\x98\x83", SIZE_MAX, "|\xE2|\x98|\x83||");
    SPLITN("\\W+", "Hey! How are you?", 3, "Hey|How|are you?|");
    SPLITN("X", "", 3, "|");                    SPLITN("X", "lionXXtigerXleopard", 3, "lion||tigerXleopard|");
    SPLITN("::", "lion::tiger::leopard", 2, "lion|tiger::leopard|");
    SPLITN("X", "abcXdef", 1, "abcXdef|");      SPLITN("X", "abcdef", 2, "abcdef|");
    SPLITN("X", "abcXdef", 0, "");              SPLITN("X", "aXb", 9, "a|b|");
}

static void escaping(void)
{
    rx_buf b = {0};
    CHECK(rx_escape("a.b*c", 5, &b) && b.len == 7 && !memcmp(b.ptr, "a\\.b\\*c", 7));
    b.len = 0;
    CHECK(rx_escape("", 0, &b) && b.len == 0);
    /* every ASCII character and some others, escaped, match exactly themselves */
    char all[140];
    size_t n = 0;
    for (int ch = 0; ch < 128; ch++) all[n++] = (char)ch;
    memcpy(all + n, "\xC3\xA9\xE2\x98\x83", 5);
    n += 5;
    rx_regex *re;
    rx_match m;
    CHECK(rx_escape(all, n, &b) && b.len == n + 18);            /* 18 metacharacters */
    CHECK(rx_compile(b.ptr, b.len, NULL, &re, NULL) == RX_OK);
    rx_cache *c = rx_cache_new(re);
    rx_input in = rx_input_of(all, n);
    CHECK(rx_find(re, c, &in, &m) && m.start == 0 && m.end == n);
    rx_cache_free(c);
    rx_free(re);
    for (int ch = 0; ch < 128; ch++) {
        char one = (char)ch;
        b.len = 0;
        CHECK(rx_escape(&one, 1, &b) && rx_compile(b.ptr, b.len, NULL, &re, NULL) == RX_OK);
        c = rx_cache_new(re);
        for (int k = 0; k < 128; k++) { char h = (char)k; if (rx_is_match(re, c, &h, 1) != (k == ch)) { CHECK(!"escaped character matches itself only"); break; } }
        rx_cache_free(c);
        rx_free(re);
    }
    free(b.ptr);
}

static bool upper(void *user, const uint8_t *hay, const rx_match *m, const rx_span *g, size_t n, rx_buf *out)
{
    ++*(int *)user;
    if (n != 3 || g[0].start != m->start || g[0].end != m->end) return false;
    for (size_t i = g[1].start; i < g[1].end; i++) { char ch = (char)(hay[i] - 32); if (!rx_buf_put(out, &ch, 1)) return false; }
    return g[2].start == RX_NONE || rx_buf_put(out, "!", 1);
}
static bool echo(void *user, const uint8_t *hay, const rx_match *m, const rx_span *g, size_t n, rx_buf *out)
{
    (void)user; (void)g; (void)n;
    return rx_buf_put(out, hay + m->start, m->end - m->start);
}
static bool stop_at_2(void *user, const uint8_t *hay, const rx_match *m, const rx_span *g, size_t n, rx_buf *out)
{
    (void)hay; (void)m; (void)g; (void)n; (void)out;
    return ++*(int *)user < 2;
}

static void callbacks(void)
{
    const char *p = "([a-z]+)(\\d)?", *hay = "ab1 cd ef2";
    rx_regex *re;
    rx_buf b = {0};
    int calls = 0;
    CHECK(rx_compile(p, strlen(p), NULL, &re, NULL) == RX_OK);
    rx_cache *c = rx_cache_new(re);
    CHECK(rx_replace_with(re, c, hay, 10, 0, upper, &calls, &b) && calls == 3 && b.len == 10 && !memcmp(b.ptr, "AB! CD EF!", 10));
    b.len = 0; calls = 0;
    CHECK(rx_replace_with(re, c, hay, 10, 1, upper, &calls, &b) && calls == 1 && b.len == 10 && !memcmp(b.ptr, "AB! cd ef2", 10));
    b.len = 0;
    CHECK(rx_replace_with(re, c, hay, 10, 0, echo, NULL, &b) && b.len == 10 && !memcmp(b.ptr, hay, 10));
    b.len = 0; calls = 0;
    CHECK(!rx_replace_with(re, c, hay, 10, 0, stop_at_2, &calls, &b) && calls == 2);
    free(b.ptr);
    rx_cache_free(c);
    rx_free(re);
}

static void octal(void)
{
    for (unsigned i = 0; i < 511; i++) {        /* as upstream's parse_octal test */
        char p[16], h[4];
        size_t n = 1;
        snprintf(p, sizeof p, "^\\%o$", i);
        h[0] = (char)i;
        if (i > 127) { h[0] = (char)(0xC0 | i >> 6); h[1] = (char)(0x80 | (i & 63)); n = 2; }
        CHECK(matches(p, RX_OCTAL, h, n));
    }
    CHECK(matches("^\\778$", RX_OCTAL, "?8", 2) && matches("^\\7777$", RX_OCTAL, "\xC7\xBF" "7", 3));
    CHECK(matches("^[\\141-\\143]+$", RX_OCTAL, "abc", 3) && !matches("[\\141-\\143]", RX_OCTAL, "d", 1));
    CHECK(matches("(?-u)^\\377$", RX_OCTAL | RX_BYTES, "\xC3\xBF", 2));     /* a codepoint, not a byte */
    err_at(__LINE__, "\\8", RX_OCTAL, RX_E_ESCAPE_UNRECOGNIZED, 0, 2);
    ERR("\\141", RX_E_BACKREFERENCE, 0, 2);     ERR("\\8", RX_E_BACKREFERENCE, 0, 2);
}

static void shortest(void)
{
    rx_regex *re;
    size_t end = 0;
    CHECK(rx_compile("a+", 2, NULL, &re, NULL) == RX_OK);
    rx_cache *c = rx_cache_new(re);
    rx_input in = rx_input_of("aaaaa", 5);
    CHECK(rx_shortest_match(re, c, &in, &end) && end == 1);
    in = rx_input_of("bbb", 3);
    CHECK(!rx_shortest_match(re, c, &in, &end));
    rx_cache_free(c); rx_free(re);
    CHECK(rx_compile("\\bchew\\b", 8, NULL, &re, NULL) == RX_OK);
    c = rx_cache_new(re);
    in = rx_input_of("chew", 4);
    CHECK(rx_shortest_match(re, c, &in, &end) && end == 4);
    in = rx_input_of("eschew", 6);
    in.start = 2;                               /* sees the s before it */
    CHECK(!rx_shortest_match(re, c, &in, &end));
    rx_cache_free(c); rx_free(re);
}

static void pattern_text(void)
{
    rx_str set[] = {{"a+", 2}, {"", 0}, {"(?x) \xC3\xA9 # note", 14}};
    rx_regex *re;
    CHECK(rx_compile_set(set, 3, NULL, &re, NULL) == RX_OK && rx_pattern_count(re) == 3);
    for (size_t i = 0; i < 3; i++) {
        rx_str s = rx_pattern(re, i);
        CHECK(s.len == set[i].len && s.ptr != set[i].ptr && !memcmp(s.ptr, set[i].ptr, s.len) && s.ptr[s.len] == 0);
    }
    CHECK(rx_pattern(re, 3).ptr == NULL);
    rx_free(re);
}

static rx_lazy shared = RX_LAZY("\\p{Greek}+\\d");
static HANDLE go;
static DWORD WINAPI lazy_thread(void *out)
{
    WaitForSingleObject(go, INFINITE);
    *(const rx_regex **)out = rx_lazy_get(&shared);
    return 0;
}

static void lazy(void)
{
    static rx_lazy icase = RX_LAZY_FLAGS("abc", RX_ICASE), invalid = RX_LAZY("(");
    const rx_regex *re = rx_lazy_get(&icase);
    CHECK(re && rx_lazy_get(&icase) == re && rx_lazy_get(&invalid) == NULL);
    rx_cache *c = rx_cache_new(re);
    CHECK(rx_is_match(re, c, "xABC", 4));
    rx_cache_free(c);
    rx_free(icase.re);
    /* threads racing to be first all get the same regex */
    enum { T = 8 };
    for (int round = 0; round < 50; round++) {
        const rx_regex *got[T];
        HANDLE h[T];
        go = CreateEventW(NULL, TRUE, FALSE, NULL);
        for (int i = 0; i < T; i++) h[i] = CreateThread(NULL, 0, lazy_thread, &got[i], 0, NULL);
        SetEvent(go);
        WaitForMultipleObjects(T, h, TRUE, INFINITE);
        bool same = got[0] != NULL;
        for (int i = 0; i < T; i++) { same = same && got[i] == got[0]; CloseHandle(h[i]); }
        CHECK(same);
        CloseHandle(go);
        rx_free(shared.re);
        shared.re = NULL;
    }
}

static const char *how(const char *p, uint32_t flags)
{
    rx_regex *re;
    rx_options o = {.flags = flags};
    if (rx_compile(p, strlen(p), &o, &re, NULL)) return "error";
    const char *s = rx_describe(re).strategy;
    rx_free(re);
    return s;
}
#define HOW(p, want) do { run++; if (strcmp(how(p, 0), want)) { bad++; printf("FAIL unit.c:%d: %s is done by '%s'\n", __LINE__, p, how(p, 0)); } } while (0)

static void strategies(void)
{
    HOW("foo", "literal");  HOW("foo|bar|quux", "literal");  HOW("[abc]", "literal");  HOW("(foo)", "core");  HOW("\\bfoo", "core");
    HOW("\\w+$", "reverse anchored");  HOW("^\\w+$", "core");  HOW("(?m)\\w+$", "core");  HOW("a$|b$", "reverse anchored");  HOW("a$|b", "core");
    HOW("[a-z]+ing", "core");                           /* singing: the first ing is not the last */
    HOW("[a-z]+[0-9]Q", "reverse suffix");  HOW("\\d+(Q)", "reverse suffix");  HOW("[0-9]+(?:XY){2}", "reverse suffix");
    HOW("[a-z]+@[a-z]+", "reverse inner");  HOW("(\\w+)(@)(\\w+)", "reverse inner");  HOW("\\w+foo\\w+", "core");
    HOW("[a-z]{5}ing[0-9]", "reverse inner");
    CHECK(!strcmp(how("foo", RX_NO_PREFILTER), "core") && !strcmp(how("\\w+@x", RX_NO_DFA), "core") && !strcmp(how("\\w+$", RX_MATCH_ALL), "core"));

    /* neither may go quadratic: these are all candidates and no matches */
    enum { N = 1 << 20 };
    char *h = malloc(N);
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    memset(h, '@', N);
    CHECK(!matches("[^x]+@[0-9]", RX_BYTES, h, N) && !matches("[a-z]+@", 0, h, N));
    for (int i = 0; i < N; i++) h[i] = i % 2 ? '@' : 'a';
    CHECK(!matches("[a-z]+@[@a]*Z", 0, h, N) && !matches("[a-z][@a]*Q", 0, h, N) && !matches("(?-u:[a-z][^b]*Q$)", RX_BYTES, h, N));
    QueryPerformanceCounter(&t1);
    CHECK((double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart < 5);
    free(h);

    /* a dictionary: 5000 words and nothing else */
    rx_buf b = {0};
    char w[16];
    for (int i = 0; i < 5000; i++) rx_buf_put(&b, w, (size_t)sprintf(w, i ? "|w%dx" : "w%dx", i * 7));
    rx_regex *re;
    rx_options o = {.size_limit = 100u << 20};
    CHECK(!rx_compile(b.ptr, b.len, &o, &re, NULL));
    rx_info d = rx_describe(re);
    CHECK(!strcmp(d.strategy, "literal") && !strcmp(d.prefilter, "aho-corasick") && !d.accelerated && d.memory > 100000);
    rx_cache *c = rx_cache_new(re);
    rx_input in = rx_input_of("w1x w34994x w34993x", 19);
    rx_match m;
    CHECK(rx_find(re, c, &in, &m) && m.start == 12 && m.end == 19);
    in.start = 12; in.anchored = true;
    CHECK(rx_find(re, c, &in, &m) && m.end == 19);
    in.start = 11;
    CHECK(!rx_find(re, c, &in, &m));
    rx_cache_free(c); rx_free(re); free(b.ptr);

    /* a prefilter of one's own */
    rx_prefilter *pf = rx_prefilter_new((rx_str[]){{"x", 1}}, 1);
    o = (rx_options){.prefilter = pf};
    CHECK(!rx_compile("\\w\\d", 4, &o, &re, NULL) && !strcmp(rx_describe(re).prefilter, "memchr"));
    c = rx_cache_new(re);
    in = rx_input_of("a1 x2", 5);
    CHECK(rx_find(re, c, &in, &m) && m.start == 3);     /* it said there is nothing at 0 */
    rx_cache_free(c); rx_free(re); rx_prefilter_free(pf);
}

static void order_and_messages(void)
{
    /* grammar first, then nesting, then meaning; whichever comes first in the pattern */
    ERR("(?-u)\\pL(", RX_E_GROUP_UNCLOSED, 8, 9);   ERR("\\p{Nope}[z-a]", RX_E_CLASS_RANGE_INVALID, 9, 12);
    ERR("(?-u)\\xFF\\pL", RX_E_INVALID_UTF8, 5, 9); ERR("\\p{Nope}\\pG", RX_E_PROPERTY_NOT_FOUND, 0, 8);
    rx_regex *re;
    rx_error e;
    rx_options o = {.nest_limit = 2};
    CHECK(rx_compile("\\pG((a))", 8, &o, &re, &e) == RX_E_NEST_LIMIT && e.start == 4 && e.end == 7);
    CHECK(rx_compile("((((a))))*)", 11, &o, &re, &e) == RX_E_GROUP_UNOPENED && e.start == 10);
    CHECK(rx_compile("x(ab*)", 6, &o, &re, &e) == RX_E_NEST_LIMIT && e.start == 2 && e.end == 5);

    static const struct { const char *p, *want; } msg[] = {
        {"\\\\u{[^}]*}", "regex parse error:\n    \\\\u{[^}]*}\n        ^\nerror: repetition quantifier expects a valid decimal"},
        {"(?<ab>.)\xE2\x98\x83(?<ab>.)", "regex parse error:\n    (?<ab>.)\xE2\x98\x83(?<ab>.)\n       ^^       ^^\nerror: duplicate capture group name"},
        {"(?i-s-i)", "regex parse error:\n    (?i-s-i)\n       ^ ^\nerror: flag negation operator repeated"},
        {"(?imi)", "regex parse error:\n    (?imi)\n      ^ ^\nerror: duplicate flag"},
        {"a\nb)\n", "regex parse error:\n" "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n"
                    "1: a\n2: b)\n    ^\n" "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\nerror: unopened group"},
    };
    for (size_t i = 0; i < sizeof msg / sizeof *msg; i++) {
        rx_buf b = {0};
        CHECK(rx_compile(msg[i].p, strlen(msg[i].p), NULL, &re, &e) != RX_OK && rx_error_print(&e, msg[i].p, strlen(msg[i].p), &b));
        run++;
        if (b.len != strlen(msg[i].want) || memcmp(b.ptr, msg[i].want, b.len)) { bad++; printf("FAIL message:\n%.*s\n--- want\n%s\n", (int)b.len, b.ptr, msg[i].want); }
        free(b.ptr);
    }

    o = (rx_options){.flags = RX_EMPTY_MIN};
    CHECK(rx_compile("^a{,2}$", 7, &o, &re, NULL) == RX_OK);
    rx_cache *c = rx_cache_new(re);
    CHECK(rx_is_match(re, c, "", 0) && rx_is_match(re, c, "aa", 2) && !rx_is_match(re, c, "aaa", 3));
    rx_cache_free(c); rx_free(re);
    CHECK(rx_compile("a{,}", 4, &o, &re, NULL) == RX_E_REP_COUNT_EMPTY);

    static const struct { const char *p; size_t n; } statics[] = {{"a", 1}, {"(a)(b)", 3}, {"(a)|(b)", 2}, {"(a)|b", RX_NONE}, {"(a)?", RX_NONE}, {"(a)+", 2}};
    for (size_t i = 0; i < sizeof statics / sizeof *statics; i++) {
        CHECK(!rx_compile(statics[i].p, strlen(statics[i].p), NULL, &re, NULL) && rx_static_group_count(re) == statics[i].n);
        rx_free(re);
    }
    CHECK(!rx_compile("(?<y>\\d+)-(\\d+)", 15, NULL, &re, NULL));
    c = rx_cache_new(re);
    rx_input in = rx_input_of("on 2010-03", 10);
    rx_match m;
    rx_span g[3];
    rx_buf b = {0};
    CHECK(rx_captures(re, c, &in, &m, g, 3) && rx_expand(re, in.hay, &m, g, "m=$2 y=${y} $$", 14, &b) && b.len == 13 && !memcmp(b.ptr, "m=03 y=2010 $", 13));
    free(b.ptr);
    rx_cache_free(c); rx_free(re);
}

typedef struct { rx_pool *pool; const rx_regex *re; int wrong; } pool_job;
static DWORD WINAPI pool_thread(void *arg)
{
    pool_job *j = arg;
    WaitForSingleObject(go, INFINITE);
    for (int i = 0; i < 20000; i++) {
        rx_cache *c = rx_pool_get(j->pool);
        rx_input in = rx_input_of("..abc7", 6);
        rx_match m;
        /* a cache in use by two threads at once would soon show */
        if (!c || !rx_find(j->re, c, &in, &m) || m.start != 2 || m.end != 6) j->wrong++;
        rx_pool_put(j->pool, c);
    }
    return 0;
}
static int made, dropped;
static void *make_one(void *user) { if (*(int *)user) return NULL; made++; return malloc(1); }
static void drop_one(void *item) { dropped++; free(item); }

static size_t name_index(void *user, const char *name, size_t len) { (void)user; return len == 3 && !memcmp(name, "foo", 3) ? 1 : RX_NONE; }
static bool put_group(void *user, size_t g, rx_buf *out) { const char *const *v = user; return g > 2 || rx_buf_put(out, v[g], strlen(v[g])); }

static void utilities(void)
{
    const char *values[] = {"all", "one", "two"};
    rx_buf t = {0};
    static const char with[] = "$0-$1-${foo}-$foo-$fox-${2}x-$2x-$$1-$9-${}-$ -${";
    CHECK(rx_interpolate(with, sizeof with - 1, name_index, put_group, values, &t));
    CHECK(rx_buf_put(&t, "", 1) && !strcmp(t.ptr, "all-one-one-one--twox--$1---$ -${"));
    free(t.ptr);
    rx_regex *re;
    CHECK(!rx_compile("[a-z]+\\d|\\b\\p{Greek}+", 22, NULL, &re, NULL));
    enum { T = 8 };
    pool_job j[T];
    HANDLE h[T];
    rx_pool *p = rx_cache_pool(re, 3);
    go = CreateEvent(NULL, TRUE, FALSE, NULL);
    for (int i = 0; i < T; i++) { j[i] = (pool_job){p, re, 0}; h[i] = CreateThread(NULL, 0, pool_thread, &j[i], 0, NULL); }
    SetEvent(go);
    WaitForMultipleObjects(T, h, TRUE, INFINITE);
    for (int i = 0; i < T; i++) { CHECK(!j[i].wrong); CloseHandle(h[i]); }
    CloseHandle(go);
    rx_cache *c = rx_pool_get(p);
    CHECK(rx_cache_memory(re, c) > 1000);
    rx_pool_put(p, c);
    rx_pool_free(p);
    rx_free(re);

    int fails = 0;
    p = rx_pool_new(make_one, drop_one, &fails, 2);
    void *a = rx_pool_get(p), *b = rx_pool_get(p), *d = rx_pool_get(p);
    CHECK(made == 3 && a != b && b != d);
    rx_pool_put(p, a); rx_pool_put(p, b); rx_pool_put(p, d); rx_pool_put(p, NULL);
    CHECK(dropped == 1 && rx_pool_get(p) == b && rx_pool_get(p) == a && made == 3);
    fails = 1;
    CHECK(!rx_pool_get(p));
    rx_pool_put(p, a); rx_pool_put(p, b);
    rx_pool_free(p);
    CHECK(dropped == 3);

    void *slot = NULL;
    CHECK(!rx_once(&slot, make_one, drop_one, &fails) && !slot);
    fails = 0;
    void *once = rx_once(&slot, make_one, drop_one, &fails);
    CHECK(once && rx_once(&slot, make_one, drop_one, &fails) == once && made == 4);
    drop_one(once);

    rx_buf out = {0};
    static const struct { uint8_t b; const char *s; } bytes[] = {{0, "\\x00"}, {' ', "' '"}, {'a', "a"}, {'\n', "\\n"}, {'\\', "\\\\"}, {'"', "\\\""}, {0x7F, "\\x7F"}, {0xAB, "\\xAB"}, {'~', "~"}};
    for (size_t i = 0; i < sizeof bytes / sizeof *bytes; i++) {
        out.len = 0;
        CHECK(rx_show_byte(bytes[i].b, &out) && out.len == strlen(bytes[i].s) && !memcmp(out.ptr, bytes[i].s, out.len));
    }
    static const char raw[] = "a\0\t\x02\"\xE2\x98\x83\xE2\x98\xFF\x1B\x7F", shown[] = "\"a\\0\\t\\x02\\\"\xE2\x98\x83\\xe2\\x98\\xff\\u{1b}\\x7f\"";
    out.len = 0;
    CHECK(rx_show_bytes(raw, sizeof raw - 1, &out) && out.len == sizeof shown - 1 && !memcmp(out.ptr, shown, out.len));
    free(out.ptr);

    /* ends only: exact, even where knowing that there is a match takes less */
    static const struct { const char *p, *hay; size_t end; } ends[] = {{"a+", "xaaa", 4}, {"[a-z]+ing[a-z]*", "a singing", 9}, {"foo|foobar", "foobar", 3}, {"a*?", "aa", 0}, {"\\w+@\\w+", "me@home..", 7}, {"[a-z]*xyz", "abxyzcxyz", 9}, {"[0-9]+[a-z]+ing", "x1singing", 9}};
    CHECK(!strcmp(how("[0-9]+[a-z]+ing", 0), "reverse suffix"));
    for (size_t i = 0; i < sizeof ends / sizeof *ends; i++)
        for (int k = 0; k < 3; k++) {
            CHECK(!rx_compile(ends[i].p, strlen(ends[i].p), &(rx_options){.flags = k == 1 ? RX_FULL_DFA : k ? RX_PIKE_ONLY : 0}, &re, NULL));
            c = rx_cache_new(re);
            rx_input in = rx_input_of(ends[i].hay, strlen(ends[i].hay));
            rx_half half;
            CHECK(rx_find_half(re, c, &in, &half) && half.at == ends[i].end && half.pattern == 0);
            rx_cache_free(c);
            rx_free(re);
        }
}

/* ---- shortcuts in compiling: they must not change what comes out ------------------------------ */

bool rx_uni_is_word(uint32_t cp);       /* rx_int.h: a search in the list of ranges, so independent of the states */
typedef struct { size_t n, cap; rx_span *v; } spans;
static spans all_spans(const char *p, uint32_t flags, const char *hay, size_t n)
{
    rx_regex *re;
    spans s = {0};
    CHECK(!rx_compile(p, strlen(p), &(rx_options){.flags = flags}, &re, NULL));
    rx_cache *c = rx_cache_new(re);
    rx_iter it = rx_iter_of(hay, n);
    for (rx_match m; rx_next(re, c, &it, &m);) {
        if (s.n == s.cap) { s.cap = s.cap ? 2 * s.cap : 1024; s.v = realloc(s.v, s.cap * sizeof *s.v); if (!s.v) exit(2); }
        s.v[s.n++] = (rx_span){m.start, m.end};
    }
    rx_cache_free(c);
    rx_free(re);
    return s;
}

/* \w comes from tables, and a class that is there again is copied. In a text of every codepoint. */
static void word_tables(void)
{
    char *hay = malloc(5u << 20);
    size_t n = 0, *at = malloc(0x110001 * sizeof *at), wrong = 0;
    if (!hay || !at) exit(2);
    for (uint32_t cp = 0; cp <= 0x10FFFF; cp++) {
        at[cp] = n;
        if (cp < 0x80) hay[n++] = (char)cp;
        else if (cp < 0x800) { hay[n++] = (char)(0xC0 | cp >> 6); hay[n++] = (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { if (cp >= 0xD800 && cp < 0xE000) continue; hay[n++] = (char)(0xE0 | cp >> 12); hay[n++] = (char)(0x80 | (cp >> 6 & 63)); hay[n++] = (char)(0x80 | (cp & 63)); }
        else { hay[n++] = (char)(0xF0 | cp >> 18); hay[n++] = (char)(0x80 | (cp >> 12 & 63)); hay[n++] = (char)(0x80 | (cp >> 6 & 63)); hay[n++] = (char)(0x80 | (cp & 63)); }
    }
    at[0x110000] = n;
    static const struct { const char *p, *more; bool none; uint32_t other; } like[] = {{"\\w+", "", false, 0}, {"[\\w.-]+", ".-", false, 0}, {"[\\w\\x00-\\x7F]+", NULL, false, 0}, {"[\\w&&[^\\x00-\\x7F]]+", "", true, 0}, {"(?:\\w|\\w)+", "", false, 0},
        /* almost \w: with one codepoint more, or less */
        {"[\\w\\x{80}]+", "", false, 0x80}, {"[\\w&&[^\\x{AA}]]+", "", false, 0xAA}, {"[\\w&&[^\\x{4E00}]]+", "", false, 0x4E00}, {"[\\w&&[^\\x{4E05}]]+", "", false, 0x4E05}, {"[\\w\\x{10FFFF}]+", "", false, 0x10FFFF}};
    for (size_t i = 0; i < sizeof like / sizeof *like; i++)
        for (int k = 0; k < 3; k++) {
            spans s = all_spans(like[i].p, k == 1 ? RX_PIKE_ONLY : k ? RX_SHRINK : 0, hay, n);
            size_t j = 0;
            wrong = 0;
            for (uint32_t cp = 0; cp <= 0x10FFFF; cp++) {
                if (cp >= 0xD800 && cp < 0xE000) continue;
                bool in = rx_uni_is_word(cp) != (cp && cp == like[i].other);
                if (cp < 0x80) in = like[i].none ? false : in || !like[i].more || (cp && strchr(like[i].more, (int)cp));
                while (j < s.n && s.v[j].end <= at[cp]) j++;
                wrong += in != (j < s.n && s.v[j].start <= at[cp]);
            }
            CHECK(!wrong);
            free(s.v);
        }
    static const char *const cls[] = {"\\w", "[\\w.-]", "\\d", "\\p{L}", "[^\\w]", "\\p{Greek}"};
    for (size_t i = 0; i < sizeof cls / sizeof *cls; i++) {
        char p[64];
        snprintf(p, sizeof p, "%s+", cls[i]);
        const spans one = all_spans(p, 0, hay, n);      /* the class once, so nothing is copied */
        snprintf(p, sizeof p, "%s{3}(%s)%s", cls[i], cls[i], cls[i]);
        for (int k = 0; k < 3; k++) {
            const spans five = all_spans(p, k == 1 ? RX_PIKE_ONLY : k ? RX_FULL_DFA : 0, hay, n);
            size_t j = 0;
            wrong = 0;
            for (size_t r = 0; r < one.n; r++) {
                size_t from = one.v[r].start, len = 0;
                for (size_t b = from; b < one.v[r].end; b++) {
                    if (((unsigned char)hay[b] & 0xC0) == 0x80 || ++len % 5) continue;
                    size_t e = b + 1;
                    while (e < n && ((unsigned char)hay[e] & 0xC0) == 0x80) e++;
                    wrong += j >= five.n || five.v[j].start != from || five.v[j].end != e;
                    from = e;
                    j++;
                }
            }
            CHECK(!wrong && j == five.n && j);
            free(five.v);
        }
        free(one.v);
    }
    free(at);
    free(hay);
    /* the size limit holds for these too: too big up to some limit, and fine from there on */
    static const char *const sized[] = {"\\w", "\\w+x\\w", "\\d{4}-\\d{2}", "\\p{L}{3}"};
    for (size_t i = 0; i < sizeof sized / sizeof *sized; i++) {
        bool fits = false;
        for (size_t limit = 64; limit < 1u << 20; limit += limit / 4) {
            rx_regex *re;
            const rx_status e = rx_compile(sized[i], strlen(sized[i]), &(rx_options){.size_limit = limit}, &re, NULL);
            CHECK(e == RX_OK || (e == RX_E_TOO_BIG && !fits));
            fits = e == RX_OK;
            rx_free(re);
        }
        CHECK(fits);
    }
}

/* Against the plain way to do it. */
static void minimizing(void)
{
    uint32_t seed = 7;
    for (int round = 0; round < 3000; round++) {
        rx_seq *s = rx_seq_new();
        uint8_t b[150];
        const uint32_t r = (uint32_t)round, count = r % 50 ? r % 23 : 700, longest = r % 7 ? 5 : 140, letters = 1 + r % 3;
        for (uint32_t i = 0; i < count; i++) {
            seed = seed * 1103515245u + 12345u;
            const uint32_t len = (seed >> 16) % (longest + 1);
            for (uint32_t k = 0; k < len; k++) { seed = seed * 1103515245u + 12345u; b[k] = (uint8_t)('a' + (longest > 5 && k + 3 < len ? 0 : (seed >> 16) % letters)); }
            seed = seed * 1103515245u + 12345u;
            rx_seq_push(s, b, len, seed >> 20 & 1);
        }
        rx_literal *want = malloc((s->n + 1) * sizeof *want);
        if (!want) exit(2);
        size_t w = 0;
        const bool keep = round & 1;
        for (size_t i = 0; i < s->n; i++) {
            rx_literal *hit = NULL;
            for (size_t k = 0; k < w; k++)
                if (want[k].len <= s->v[i].len && (!hit || want[k].len < hit->len) && !memcmp(want[k].ptr, s->v[i].ptr, want[k].len)) hit = &want[k];
            if (!hit) want[w++] = s->v[i];
            else if (!keep) hit->exact = false;
        }
        rx_seq_minimize(s, keep);
        bool same = s->n == w;
        for (size_t i = 0; same && i < w; i++) same = s->v[i].ptr == want[i].ptr && s->v[i].len == want[i].len && s->v[i].exact == want[i].exact;
        CHECK(same);
        free(want);
        rx_seq_free(s);
    }
}

int main(void)
{
    word_tables();
    minimizing();
    errors();
    groups();
    unicode();
    linear();
    replacement();
    splitting();
    escaping();
    callbacks();
    octal();
    shortest();
    pattern_text();
    lazy();
    utilities();
    for (int i = 0; i < RX_E_COUNT; i++) CHECK(strcmp(rx_strerror((rx_status)i), "unknown error"));
    order_and_messages();
    strategies();
    printf("unit: %d checks, %d failed\n", run, bad);
    return bad != 0;
}
