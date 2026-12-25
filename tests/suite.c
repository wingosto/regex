/* Runs rust-lang/regex's own test suite (tests/testdata, converted by tools/gen_suite.py), every test
 * once per engine configuration. Usage: suite [substring of the names to run] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rx.h"

enum { T_COMPILES = 1, T_ANCHORED = 2, T_ICASE = 4, T_UNICODE = 8, T_UTF8 = 16, T_ALL = 32, T_EARLIEST = 64, T_OVERLAPPING = 128 };
typedef struct { const char *s; size_t n; } suite_pat;
typedef struct { ptrdiff_t start, end; } suite_span;
typedef struct { unsigned pattern, span, nspans; } suite_match;
typedef struct {
    const char *name;
    unsigned pat, npat;
    const char *hay;
    size_t len, start, end;
    unsigned match, nmatches;
    int limit;
    unsigned char term;
    unsigned flags;
} suite_test;
#include "suite_data.h"

enum { MAXG = 64 };
static int passed, failed, skipped, left_out;

/* Whether a pattern does not compile only because this build is without some tables (src/rx_config.h). */
static bool is_left_out(rx_status e)
{
    const bool all = RX_WITH_UNICODE_AGE && RX_WITH_UNICODE_BOOL && RX_WITH_UNICODE_GENCAT && RX_WITH_UNICODE_SCRIPT && RX_WITH_UNICODE_SEGMENT;
    return e == RX_E_PERL_UNAVAILABLE || e == RX_E_CASE_UNAVAILABLE || e == RX_E_WORD_UNAVAILABLE || (!all && e == RX_E_PROPERTY_NOT_FOUND);
}

static void report(const suite_test *t, const char *cfg, const char *what)
{
    failed++;
    printf("FAIL %s [%s] %s\n     pattern: %s\n", t->name, cfg, what, suite_pats[t->pat].s);
}

/* mode 0: find, 1: captures. Compares every match, including which groups took part. */
static bool check(const suite_test *t, const rx_regex *re, rx_cache *c, int mode, char *why, size_t whylen)
{
    rx_iter it = rx_iter_of(t->hay, t->len);
    it.in.start = t->start; it.in.end = t->end;
    it.in.anchored = t->flags & T_ANCHORED;
    it.in.earliest = t->flags & T_EARLIEST;
    rx_match m;
    rx_span g[MAXG];
    unsigned n = 0, limit = t->limit < 0 ? UINT32_MAX : (unsigned)t->limit;
    while (n < limit && (mode ? rx_next_captures(re, c, &it, &m, g, MAXG) : rx_next(re, c, &it, &m))) {
        if (n >= t->nmatches) { snprintf(why, whylen, "extra match %zu..%zu", m.start, m.end); return false; }
        const suite_match *e = &suite_matches[t->match + n];
        const suite_span *s = &suite_spans[e->span];
        if (m.pattern != e->pattern || (ptrdiff_t)m.start != s->start || (ptrdiff_t)m.end != s->end) {
            snprintf(why, whylen, "match %u: got %u:%zu..%zu, want %u:%td..%td", n, m.pattern, m.start, m.end, e->pattern, s->start, s->end);
            return false;
        }
        size_t ng = rx_group_count(re, m.pattern);
        if (mode && ng != e->nspans) { snprintf(why, whylen, "match %u: %zu groups, want %u", n, ng, e->nspans); return false; }
        for (size_t k = 0; mode && k < ng; k++)
            if ((ptrdiff_t)g[k].start != s[k].start || (ptrdiff_t)g[k].end != s[k].end) {
                snprintf(why, whylen, "match %u group %zu: got %td..%td, want %td..%td", n, k, (ptrdiff_t)g[k].start, (ptrdiff_t)g[k].end, s[k].start, s[k].end);
                return false;
            }
        n++;
    }
    if (n < t->nmatches) { snprintf(why, whylen, "%u matches, want %u", n, t->nmatches); return false; }
    return true;
}

int main(int argc, char **argv)
{
    static const struct { const char *name; uint32_t flags; size_t cache; } cfgs[] = {
        {"default", 0, 0}, {"no prefilter", RX_NO_PREFILTER, 0}, {"tiny dfa cache", RX_NO_PREFILTER, 256},
        {"pike vm", RX_PIKE_ONLY, 0}, {"pike vm + prefilter", RX_NO_DFA | RX_NO_BACKTRACK, 0}, {"backtracker", RX_NO_DFA | RX_NO_ONEPASS, 0},
        {"dfa + backtracker", RX_NO_ONEPASS, 0}, {"full dfa", RX_NO_HYBRID, 0}, {"full dfa, no prefilter", RX_NO_HYBRID | RX_NO_PREFILTER, 0},
    };
    char why[200];
    const size_t ntests = sizeof suite_tests / sizeof *suite_tests;
    for (size_t i = 0; i < ntests; i++) {
        const suite_test *t = &suite_tests[i];
        if (argc > 1 && !strstr(t->name, argv[1])) continue;
        for (size_t k = 0; k < sizeof cfgs / sizeof *cfgs; k++) {
            rx_options o = {.flags = cfgs[k].flags, .dfa_cache = cfgs[k].cache, .full_dfa_states = 300, .full_dfa_limit = 1 << 20, .line_terminator = t->term, .has_line_terminator = true};
            if (t->flags & T_ICASE) o.flags |= RX_ICASE;
            if (!(t->flags & T_UNICODE)) o.flags |= RX_NO_UNICODE;
            if (!(t->flags & T_UTF8)) o.flags |= RX_BYTES;
            if (t->flags & T_ALL) o.flags |= RX_MATCH_ALL;
            rx_str pats[64];
            for (unsigned p = 0; p < t->npat; p++) pats[p] = (rx_str){suite_pats[t->pat + p].s, suite_pats[t->pat + p].n};
            rx_regex *re;
            rx_error err;
            if (rx_compile_set(pats, t->npat, &o, &re, &err) != RX_OK) {
                if (t->flags & T_COMPILES && is_left_out(err.code)) left_out++;
                else if (t->flags & T_COMPILES) report(t, cfgs[k].name, rx_strerror(err.code)); else passed++;
                continue;
            }
            if (!(t->flags & T_COMPILES)) { report(t, cfgs[k].name, "compiled, but should not"); rx_free(re); continue; }
            rx_cache *c = rx_cache_new(re);
            rx_input in = rx_input_of(t->hay, t->len);
            in.start = t->start; in.end = t->end; in.anchored = t->flags & T_ANCHORED;
            if (t->flags & T_OVERLAPPING) {
                /* We do not report overlapping spans, only which patterns match, as RegexSet does. */
                uint8_t got[64], want[64] = {0};
                rx_which(re, c, &in, got);
                for (unsigned m = 0; m < t->nmatches; m++) want[suite_matches[t->match + m].pattern] = 1;
                if (!(t->flags & T_ALL)) skipped++;     /* leftmost-first overlapping exists only in upstream's DFAs */
                else if (memcmp(got, want, t->npat)) report(t, cfgs[k].name, "wrong set of patterns");
                else passed++;
            } else {
                if (in.start == 0 && in.end == in.len && !in.anchored) {
                    if (rx_is_match(re, c, t->hay, t->len) != (t->nmatches > 0)) report(t, cfgs[k].name, "is_match"); else passed++;
                }
                if (!check(t, re, c, 0, why, sizeof why)) report(t, cfgs[k].name, why); else passed++;
                bool caps = true;                       /* tests that list only spans say nothing of groups */
                for (unsigned m = 0; m < t->nmatches; m++) caps &= suite_matches[t->match + m].nspans == rx_group_count(re, suite_matches[t->match + m].pattern);
                if (caps || t->npat == 1) {
                    if (!check(t, re, c, 1, why, sizeof why)) report(t, cfgs[k].name, why); else passed++;
                }
            }
            rx_cache_free(c);
            rx_free(re);
        }
    }
    printf("suite: %zu tests, %d checks passed, %d failed, %d skipped, %d need what this build is without\n", ntests, passed, failed, skipped, left_out);
    return failed != 0;
}
