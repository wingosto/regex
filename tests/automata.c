/* Tests of rx_automata.h and rx_syntax.h: upstream's suite on every engine by itself, literal
 * extraction (ported from hir/literal.rs), printing, building, and loading damaged tables. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rx_automata.h"
#include "rx_vec.h"

#ifdef V16_SHUFFLE
enum { TEDDY = 1 };
#else
enum { TEDDY = 0 };                     /* needs that */
#endif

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

static int run, bad, gave_up, unfit;
#define CHECK(x) do { run++; if (!(x)) { bad++; printf("FAIL automata.c:%d: %s\n", __LINE__, #x); } } while (0)

/* ---- upstream's suite, engine by engine ------------------------------------------------------ */

typedef struct {
    const char *name;
    const rx_table *fwd, *rev;
    rx_hybrid *hf, *hr;
    rx_vm *vm;
} engine;

static int engine_next(const engine *e, rx_iter *it, rx_match *m, rx_span *g, size_t n)
{
    if (e->vm) return rx_vm_next(e->vm, it, m, g, n);
    if (e->fwd) return rx_table_next(e->fwd, e->rev, it, m);
    return rx_hybrid_next(e->hf, e->hr, it, m);
}

static void suite_fail(const suite_test *t, const char *who, const char *what)
{
    bad++;
    printf("FAIL %s [%s] %s\n     pattern: %s\n", t->name, who, what, suite_pats[t->pat].s);
}

static rx_iter iter_of(const suite_test *t)
{
    rx_iter it = rx_iter_of(t->hay, t->len);
    it.in.start = t->start; it.in.end = t->end;
    it.in.anchored = t->flags & T_ANCHORED;
    it.in.earliest = t->flags & T_EARLIEST;
    return it;
}

static void suite_matches_on(const suite_test *t, const engine *e, const rx_nfa *nfa)
{
    rx_iter it = iter_of(t);
    rx_match m;
    rx_span g[64];
    unsigned n = 0, limit = t->limit < 0 ? UINT32_MAX : (unsigned)t->limit;
    int r = RX_NOMATCH;
    run++;
    for (; n < limit && (r = engine_next(e, &it, &m, g, 64)) == RX_MATCH; n++) {
        if (n >= t->nmatches) { suite_fail(t, e->name, "extra match"); return; }
        const suite_match *w = &suite_matches[t->match + n];
        const suite_span *s = &suite_spans[w->span];
        if (m.pattern != w->pattern || (ptrdiff_t)m.start != s->start || (ptrdiff_t)m.end != s->end) { suite_fail(t, e->name, "wrong span"); return; }
        for (size_t k = 0; e->vm && w->nspans == rx_nfa_group_count(nfa, m.pattern) && k < w->nspans; k++)
            if ((ptrdiff_t)g[k].start != s[k].start || (ptrdiff_t)g[k].end != s[k].end) { suite_fail(t, e->name, "wrong group"); return; }
    }
    if (r == RX_GAVE_UP) { gave_up++; return; }
    if (r == RX_UNSUPPORTED) { suite_fail(t, e->name, "unsupported"); return; }
    if (n != t->nmatches) suite_fail(t, e->name, "too few matches");
}

/* Upstream lists the matches of an overlapping search grouped as its engines find them; the order of
 * the starts for one end is not something the two agree on, so compare as sets. */
static void suite_overlaps_on(const suite_test *t, const engine *e)
{
    bool used[256] = {false};
    rx_iter it = iter_of(t);
    rx_overlap o = {0};
    rx_half h;
    unsigned n = 0;
    int r;
    run++;
    while ((r = e->fwd ? rx_table_next_overlap(e->fwd, &it.in, &o, &h) : rx_hybrid_next_overlap(e->hf, &it.in, &o, &h)) == RX_MATCH) {
        rx_input back = it.in;
        back.end = h.at; back.only_pattern = h.pattern + 1; back.anchored = true;
        rx_overlap ro = {0};
        rx_half s;
        int q;
        if (it.in.anchored) back.start = it.in.start;
        while ((q = e->rev ? rx_table_next_overlap(e->rev, &back, &ro, &s) : rx_hybrid_next_overlap(e->hr, &back, &ro, &s)) == RX_MATCH) {
            unsigned k = 0;
            if (it.in.anchored && s.at != it.in.start) continue;
            for (; k < t->nmatches; k++) {
                const suite_match *w = &suite_matches[t->match + k];
                if (!used[k] && w->pattern == h.pattern && suite_spans[w->span].start == (ptrdiff_t)s.at && suite_spans[w->span].end == (ptrdiff_t)h.at) break;
            }
            if (k == t->nmatches) { suite_fail(t, e->name, "extra overlapping match"); return; }
            used[k] = true;
            n++;
        }
        if (q == RX_GAVE_UP) { gave_up++; return; }
        if (q == RX_UNSUPPORTED) { suite_fail(t, e->name, "unsupported"); return; }
    }
    if (r == RX_GAVE_UP) { gave_up++; return; }
    if (n != t->nmatches) suite_fail(t, e->name, "missing overlapping matches");
}

/* The same NFA, put together again by hand. */
static rx_nfa *rebuild(const rx_nfa *f)
{
    const rx_nfa_info d = rx_nfa_describe(f);
    rx_builder *b = rx_builder_new(&(rx_builder_options){.utf8 = d.utf8, .reverse = d.reverse, .has_line_terminator = true, .line_terminator = d.line_terminator});
    uint32_t n = 0;                             /* patterns started */
    for (uint32_t id = 0; id < d.states; id++) {
        rx_nfa_state s = rx_nfa_state_at(f, id);
        uint32_t p = s.arg, g = 0;
        rx_str name = {NULL, 0};
        char text[64] = "";
        if (s.kind == RX_N_CAP) {
            for (p = 0; p < d.patterns; p++) {
                for (g = 0; g < rx_nfa_group_count(f, p) && rx_nfa_slot(f, p, g) != (s.arg & ~1u); g++) {}
                if (g < rx_nfa_group_count(f, p)) break;
            }
            name = rx_nfa_group_name(f, p, g);
            if (name.ptr) memcpy(text, name.ptr, name.len < 63 ? name.len : 63);
        }
        if (s.kind == RX_N_CAP || s.kind == RX_N_MATCH)
            for (; n <= p; n++) {
                if (n) rx_builder_finish_pattern(b, rx_nfa_pattern_start(f, n - 1));
                rx_builder_start_pattern(b);
            }
        uint32_t got = RX_INF;
        switch (s.kind) {
        case RX_N_RANGE: got = rx_builder_range(b, s.lo, s.hi, s.next); break;
        case RX_N_SPARSE: got = rx_builder_sparse(b, s.trans, s.n); break;
        case RX_N_LOOK: got = rx_builder_look(b, s.look, s.next); break;
        case RX_N_BIN: got = rx_builder_union_reverse(b, (uint32_t[]){s.arg, s.next}, 2); break;
        case RX_N_UNION: got = rx_builder_union(b, s.alts, s.n); break;
        case RX_N_CAP: got = rx_builder_capture(b, g, s.arg & 1, name.ptr ? text : NULL, RX_INF); rx_builder_patch(b, got, s.next); break;
        case RX_N_MATCH: got = rx_builder_match(b); break;
        case RX_N_FAIL: got = rx_builder_fail(b); break;
        }
        if (got != id) break;
    }
    if (n) rx_builder_finish_pattern(b, rx_nfa_pattern_start(f, n - 1));
    rx_nfa *out;
    CHECK(rx_builder_build(b, rx_nfa_start(f, true), rx_nfa_start(f, false), &out) == RX_OK);
    rx_builder_free(b);
    if (out) {
        const rx_nfa_info e = rx_nfa_describe(out);
        CHECK(e.states == d.states && e.patterns == d.patterns && e.looks == d.looks && e.looks_prefix_any == d.looks_prefix_any
              && e.has_empty == d.has_empty && e.classes == d.classes && e.always_anchored == d.always_anchored && e.has_captures == d.has_captures);
    }
    return out;
}

/* Only the ends of matches, by the regex itself. */
static void suite_halves(const suite_test *t, const rx_str *pats, rx_options o)
{
    if (t->flags & T_ALL) o.flags |= RX_MATCH_ALL;
    for (int k = 0; k < 3; k++) {
        rx_regex *re;
        rx_options q = o;
        q.flags |= k == 1 ? RX_FULL_DFA : k == 2 ? RX_NO_HYBRID : 0;
        run++;
        if (rx_compile_set(pats, t->npat, &q, &re, NULL)) { suite_fail(t, "half", "does not compile"); return; }
        rx_cache *c = rx_cache_new(re);
        rx_iter it = iter_of(t);
        rx_half h;
        unsigned n = 0, limit = t->limit < 0 ? UINT32_MAX : (unsigned)t->limit;
        for (; n < limit && rx_next_half(re, c, &it, &h); n++) {
            const suite_match *w = &suite_matches[t->match + n];
            if (n >= t->nmatches || h.pattern != w->pattern || (ptrdiff_t)h.at != suite_spans[w->span].end) { suite_fail(t, "half", "wrong end"); break; }
        }
        if (n < t->nmatches) suite_fail(t, "half", "too few matches");
        rx_cache_free(c);
        rx_free(re);
    }
}

static void suite(const char *only, int part)       /* part: -1 for all, else 0 or 1 */
{
    for (size_t i = 0; i < sizeof suite_tests / sizeof *suite_tests; i++) {
        if (part >= 0 && (int)(i % 2) != part) continue;
        const suite_test *t = &suite_tests[i];
        if (!(t->flags & T_COMPILES) || (only && !strstr(t->name, only))) continue;
        rx_options o = {.line_terminator = t->term, .has_line_terminator = true};
        if (t->flags & T_ICASE) o.flags |= RX_ICASE;
        if (!(t->flags & T_UNICODE)) o.flags |= RX_NO_UNICODE;
        if (!(t->flags & T_UTF8)) o.flags |= RX_BYTES;
        rx_str pats[64];
        for (unsigned p = 0; p < t->npat; p++) pats[p] = (rx_str){suite_pats[t->pat + p].s, suite_pats[t->pat + p].n};
        rx_nfa *f, *r;
        if (rx_nfa_new(pats, t->npat, &o, false, &f, NULL) || rx_nfa_new(pats, t->npat, &o, true, &r, NULL)) { run++; suite_fail(t, "nfa", "does not compile"); continue; }

        const bool all = t->flags & T_ALL;
        void (*check)(const suite_test *, const engine *) = NULL;
        if (t->flags & T_OVERLAPPING) check = suite_overlaps_on;
#define RUN(...) do { engine e_ = {__VA_ARGS__}; if (check) check(t, &e_); else suite_matches_on(t, &e_, f); } while (0)
        rx_hybrid_options ho = {.all = all}, hr = {.all = true};
        rx_hybrid *hf = rx_hybrid_new(f, &ho), *hb = rx_hybrid_new(r, &hr);
        RUN("hybrid", .hf = hf, .hr = hb);
        rx_hybrid_free(hf);
        rx_hybrid_free(hb);

        rx_nfa *f2 = rebuild(f), *r2 = rebuild(r);
        if (f2 && r2) {
            hf = rx_hybrid_new(f2, &ho);
            hb = rx_hybrid_new(r2, &hr);
            RUN("rebuilt", .hf = hf, .hr = hb);
            rx_hybrid_free(hf);
            rx_hybrid_free(hb);
            rx_vm *vm;
            if (!all && !check && !rx_vm_new(f2, RX_VM_PIKE, NULL, &vm)) { RUN("rebuilt pike", .vm = vm); rx_vm_free(vm); }
        }
        rx_nfa_free(f2);
        rx_nfa_free(r2);
        if (!check && !(t->flags & T_EARLIEST)) suite_halves(t, pats, o);

        rx_table_options to = {.flags = RX_T_WORD_ASCII | (all ? RX_T_ALL : 0), .size_limit = 8u << 20};
        rx_table_options tr = {.flags = RX_T_WORD_ASCII | RX_T_ALL | RX_T_ANCHORED | RX_T_PER_PATTERN, .size_limit = 8u << 20};
        rx_table *df, *dr = NULL;
        rx_status s1 = rx_table_new(f, &to, &df), s2 = rx_table_new(r, &tr, &dr);
        if (s1 || s2) { if (s1 != RX_E_TOO_BIG && s2 != RX_E_TOO_BIG) { run++; suite_fail(t, "table", "does not build"); } unfit++; }
        else {
            rx_table *mf = NULL, *mr = NULL, *sf = NULL, *sr = NULL, *lf = NULL, *lr = NULL;
            RUN("dense", .fwd = df, .rev = dr);
            to.flags |= RX_T_MINIMIZE;
            tr.flags |= RX_T_MINIMIZE;
            CHECK(!rx_table_new(f, &to, &mf) && !rx_table_new(r, &tr, &mr));
            CHECK(rx_table_state_count(mf) <= rx_table_state_count(df));
            RUN("minimized", .fwd = mf, .rev = mr);
            CHECK(!rx_table_to_sparse(df, &sf) && !rx_table_to_sparse(mr, &sr) && rx_table_is_sparse(sf));
            RUN("sparse", .fwd = sf, .rev = sr);
            /* the other kinds of start and no acceleration; and through both byte orders */
            rx_table *nf = NULL, *nr = NULL;
            to.flags |= RX_T_START;
            tr.flags |= RX_T_NO_ACCEL;
            CHECK(!rx_table_new(f, &to, &nf) && !rx_table_new(r, &tr, &nr));
            RUN("start states", .fwd = nf, .rev = nr);
            rx_table_free(nf); rx_table_free(nr);
            size_t lenf, lenr;
            const void *bf = rx_table_bytes(sf, &lenf), *br = rx_table_bytes(dr, &lenr);
            void *cf = malloc(lenf), *cr = malloc(lenr);
            memcpy(cf, bf, lenf);
            memcpy(cr, br, lenr);
            CHECK(!rx_table_from_bytes(cf, lenf, &lf) && !rx_table_from_bytes(cr, lenr, &lr));
            RUN("loaded", .fwd = lf, .rev = lr);
            rx_table_free(lf); rx_table_free(lr); free(cf); free(cr);
            rx_table_free(sf); rx_table_free(sr); rx_table_free(mf); rx_table_free(mr);
        }
        rx_table_free(df);
        rx_table_free(dr);

        if (!all && !check) {
            static const char *const names[] = {"pike", "backtrack", "one-pass"};
            for (int k = 0; k < 3; k++) {
                rx_vm *vm;
                if (k == RX_VM_BACKTRACK && (t->flags & T_EARLIEST)) continue;      /* it cannot; nor can upstream's */
                if (k == RX_VM_ONEPASS && !(t->flags & T_ANCHORED) && rx_nfa_start(f, true) != rx_nfa_start(f, false)) continue;
                rx_status s = rx_vm_new(f, (rx_vm_kind)k, NULL, &vm);
                if (s) { run++; if (k != RX_VM_ONEPASS || s != RX_E_NOT_ONEPASS) suite_fail(t, names[k], "does not build"); continue; }
                RUN(names[k], .vm = vm);
                rx_vm_free(vm);
            }
        }
#undef RUN
        rx_nfa_free(f);
        rx_nfa_free(r);
    }
}

/* ---- literals: (prefixes, suffixes) written as "a,b~,<c>": ~ marks inexact, inf not finite ---- */

static void seq_text(const rx_seq *s, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = 0;
    if (!s->finite) { snprintf(out, cap, "inf"); return; }
    for (size_t i = 0; i < s->n && n < cap - 1; i++)
        n += (size_t)snprintf(out + n, cap - n, "%s'%.*s'%s", i ? "," : "", (int)s->v[i].len, (const char *)s->v[i].ptr, s->v[i].exact ? "" : "~");
}

static rx_seq *literals(const char *p, bool suffix, size_t total)
{
    rx_syntax *s;
    rx_options o = {.flags = RX_BYTES};
    if (rx_syntax_parse(p, strlen(p), &o, &s, NULL)) return NULL;
    rx_extract x = {.suffix = suffix, .max_total = total};
    rx_seq *q = rx_seq_extract(rx_syntax_hir(s), &x);
    rx_syntax_free(s);
    return q;
}

static void lits(int line, const char *p, size_t total, const char *pre, const char *suf)
{
    for (int k = 0; k < 2; k++) {
        char got[2000];
        rx_seq *q = literals(p, k, total);
        run++;
        if (!q) { bad++; printf("FAIL automata.c:%d: %s does not parse\n", line, p); return; }
        seq_text(q, got, sizeof got);
        if (strcmp(got, k ? suf : pre)) { bad++; printf("FAIL automata.c:%d: %s of %s: got %s, want %s\n", line, k ? "suffixes" : "prefixes", p, got, k ? suf : pre); }
        rx_seq_free(q);
    }
}
#define LIT(p, pre, suf) lits(__LINE__, p, 0, pre, suf)
#define SAME(p, both) lits(__LINE__, p, 0, both, both)

static rx_seq *seq_of(const char *const *v, size_t n)
{
    rx_seq *s = rx_seq_new();
    for (size_t i = 0; i < n; i++) rx_seq_push(s, v[i], strlen(v[i]), true);
    return s;
}
static void optimized(int line, const char *const *v, size_t n, const char *pre, const char *suf)
{
    for (int k = 0; k < 2; k++) {
        char got[500];
        rx_seq *s = seq_of(v, n);
        rx_seq_optimize(s, k);
        seq_text(s, got, sizeof got);
        run++;
        if (strcmp(got, k ? suf : pre)) { bad++; printf("FAIL automata.c:%d: optimized %s, want %s\n", line, got, k ? suf : pre); }
        rx_seq_free(s);
    }
}
#define OPT(pre, suf, ...) do { static const char *const v_[] = {__VA_ARGS__}; optimized(__LINE__, v_, sizeof v_ / sizeof *v_, pre, suf); } while (0)

static void literal_tests(void)
{
    SAME("a", "'a'"); SAME("aaaaa", "'aaaaa'"); SAME("(?i-u)a", "'A','a'"); SAME("(?i-u)ab", "'AB','Ab','aB','ab'");
    SAME("ab(?i-u)c", "'abC','abc'"); SAME("(?-u:\\xFF)", "'\xFF'"); SAME("(?i)\xCE\x94", "'\xCE\x94','\xCE\xB4'"); SAME("(?i)s", "'S','s','\xC5\xBF'");
    SAME("[abc]", "'a','b','c'"); SAME("a[123]b", "'a1b','a2b','a3b'"); SAME("[\xCE\xB5\xCE\xB4]", "'\xCE\xB4','\xCE\xB5'");
    SAME("a\\bb", "'ab'"); SAME("(?m:$)ab", "'ab'"); SAME("ab(?-u:\\B)", "'ab'"); LIT("^aZ*b", "'aZ'~,'ab'", "'Zb'~,'ab'");
    SAME("a?", "'a',''"); SAME("a??", "'','a'"); SAME("a*", "'a'~,''"); SAME("a*?", "'','a'~"); SAME("a+", "'a'~"); SAME("(a+)+", "'a'~");
    SAME("aZ{0}b", "'ab'"); SAME("aZ?b", "'aZb','ab'"); SAME("aZ??b", "'ab','aZb'"); LIT("aZ*?b", "'ab','aZ'~", "'ab','Zb'~");
    LIT("aZ+b", "'aZ'~", "'Zb'~"); SAME("aZ{2}b", "'aZZb'"); LIT("aZ{2,3}b", "'aZZ'~", "'ZZb'~"); SAME("(abc)?", "'abc',''");
    LIT("a*b", "'a'~,'b'", "'ab'~,'b'"); LIT("a*?b", "'b','a'~", "'b','ab'~"); LIT("ab+", "'ab'~", "'b'~"); LIT("a*b+", "'a'~,'b'~", "'b'~");
    LIT("a*b*c", "'a'~,'b'~,'c'", "'bc'~,'ac'~,'c'"); LIT("(a+)?(b+)?c", "'a'~,'b'~,'c'", "'bc'~,'ac'~,'c'");
    LIT("(a+|)(b+|)c", "'a'~,'b'~,'c'", "'bc'~,'ac'~,'c'"); LIT("a*b*c*", "'a'~,'b'~,'c'~,''", "'c'~,'b'~,'a'~,''");
    LIT("a*b*c+", "'a'~,'b'~,'c'~", "'c'~"); LIT("a*b+c", "'a'~,'b'~", "'bc'~"); LIT("a*b+c*", "'a'~,'b'~", "'c'~,'b'~");
    LIT("ab*", "'ab'~,'a'", "'b'~,'a'"); LIT("ab*c", "'ab'~,'ac'", "'bc'~,'ac'"); LIT("z*azb", "'z'~,'azb'", "'zazb'~,'azb'");
    SAME("[ab]{3}", "'aaa','aab','aba','abb','baa','bab','bba','bbb'");
    SAME("[ab]{3,4}", "'aaa'~,'aab'~,'aba'~,'abb'~,'baa'~,'bab'~,'bba'~,'bbb'~");
    SAME("abc()mno()xyz", "'abcmnoxyz'"); SAME("abc[a&&b]xyz", ""); SAME("abc[a&&b]*xyz", "'abcxyz'");
    SAME("abc|mno|xyz", "'abc','mno','xyz'"); LIT("abc|mZ*o|xyz", "'abc','mZ'~,'mo','xyz'", "'abc','Zo'~,'mo','xyz'");
    SAME("abc|M[a&&b]N|xyz", "'abc','xyz'"); SAME("(?:|aa)aaa", "'aaa','aaaaa'");
    LIT("(?:|aa)(?:aaa)*", "'aaa'~,'','aaaaa'~,'aa'", "'aaa'~,'','aa'"); LIT("(?:|aa)(?:aaa)*?", "'','aaa'~,'aa','aaaaa'~", "'','aaa'~,'aa'");
    SAME("a|b*", "'a','b'~,''"); LIT("a*b|c", "'a'~,'b','c'", "'ab'~,'b','c'"); SAME("a|(?:b|c*)", "'a','b','c'~,''");
    LIT("(a|b)*c|(a|ab)*c", "'a'~,'b'~,'c','a'~,'ab'~,'c'", "'ac'~,'bc'~,'c','ac'~,'abc'~,'c'");
    SAME("(ab|cd)(ef|gh)", "'abef','abgh','cdef','cdgh'"); SAME("(ab){2}", "'abab'"); SAME("(ab){2,}", "'abab'~");
    SAME("[a&&b]", ""); SAME("a|c[a&&b]|b", "'a','b'"); SAME("[a&&b]*", "''"); SAME("M[a&&b]*N", "'MN'");
    SAME(".", "inf"); SAME("[A-Z]", "inf"); SAME("[A-Z]{0}", "''"); SAME("[A-Z]?", "inf"); SAME("[A-Z]+", "inf"); LIT("1[A-Z]", "'1'~", "inf");
    LIT("1[A-Z]2", "'1'~", "'2'~"); LIT("[A-Z]+123", "inf", "'123'~"); LIT("1|2[A-Z]|3", "'1','2'~,'3'", "inf");
    LIT("1|2[A-Z]3|4", "'1','2'~,'4'", "'1','3'~,'4'"); LIT("(?:|1)[A-Z]2", "inf", "'2'~"); LIT("a.z", "'a'~", "'z'~");
    lits(__LINE__, "[ab]{3}{3}", 10, "'aaa'~,'aab'~,'aba'~,'abb'~,'baa'~,'bab'~,'bba'~,'bbb'~", "'aaa'~,'aab'~,'aba'~,'abb'~,'baa'~,'bab'~,'bba'~,'bbb'~");
    lits(__LINE__, "ab|cd|ef|gh|ij|kl|mn|op|qr|st|uv|wx|yz", 10, "inf", "inf");
    SAME("", "''"); SAME("^", "''"); SAME("\\B", "''"); LIT(".a", "inf", "'a'~"); SAME("a|.", "inf");
    LIT("M[ou]'?am+[ae]r .*([AEae]l[- ])?[GKQ]h?[aeu]+([dtz][dhz]?)+af[iy]", "'Mo'am'~,'Moam'~,'Mu'am'~,'Muam'~",
        "'ddafi'~,'ddafy'~,'dhafi'~,'dhafy'~,'dzafi'~,'dzafy'~,'dafi'~,'dafy'~,'tdafi'~,'tdafy'~,'thafi'~,'thafy'~,'tzafi'~,'tzafy'~,"
        "'tafi'~,'tafy'~,'zdafi'~,'zdafy'~,'zhafi'~,'zhafy'~,'zzafi'~,'zzafy'~,'zafi'~,'zafy'~");
    LIT("fn is_([A-Z]+)|fn as_([A-Z]+)", "'fn is_'~,'fn as_'~", "inf"); LIT("foo[A-Z]+bar[A-Z]+quux", "'foo'~", "'quux'~");
    SAME("(?m)^Sherlock Holmes|Sherlock Holmes$", "'Sherlock Holmes'"); SAME("\\bs(?:[ab])", "'sa','sb'");
    SAME("(?:){64}{64}{64}{64}{64}{64}", "''"); SAME("x{0}{4294967294}", "''"); SAME("(?:|){4294967294}", "''");

    char want[128] = "'", got[2000];
    memset(want + 1, 'a', 100);
    memcpy(want + 101, "'~", 3);
    SAME("a{8}{8}{8}{8}", want);
    for (int k = 0; k < 2; k++) {
        rx_seq *q = literals("(?i)Holmes", k, 0);
        rx_seq_keep(q, 3, k);
        rx_seq_minimize(q, false);
        seq_text(q, got, sizeof got);
        CHECK(!strcmp(got, k ? "'MES'~,'MEs'~,'E\xC5\xBF'~,'MeS'~,'Mes'~,'e\xC5\xBF'~,'mES'~,'mEs'~,'meS'~,'mes'~"
                             : "'HOL'~,'HOl'~,'HoL'~,'Hol'~,'hOL'~,'hOl'~,'hoL'~,'hol'~"));
        rx_seq_free(q);
    }
    rx_seq *q = literals("(?i)Sherlock|Holmes|Watson|Irene|Adler|John|Baker", false, 0);
    CHECK(q->finite && q->n);
    rx_seq_optimize(q, false);
    CHECK(q->finite && q->n);
    rx_seq_free(q);

    OPT("'foobar'~", "'foobar'~", "foobarfoobar", "foobar", "foobarzfoobar", "foobarfoobar");
    OPT("'abba','akka','abccba'", "'abba','akka','abccba'", "abba", "akka", "abccba");
    OPT("'sam'", "'sam','samwise'", "sam", "samwise");
    OPT("inf", "inf", "foobarfoo", "foo", "", "foozfoo", "foofoo");

    static const char *const ab[] = {"a", "b"}, *const xy[] = {"x", "yy"};
    rx_seq *a = seq_of(ab, 2), *b = seq_of(xy, 2);
    CHECK(rx_seq_cross(a, b, false) && (seq_text(a, got, sizeof got), !strcmp(got, "'ax','ayy','bx','byy'")));
    CHECK(rx_seq_cross(a, b, true) && (seq_text(a, got, sizeof got), !strcmp(got, "'xax','xayy','xbx','xbyy','yyax','yyayy','yybx','yybyy'")));
    CHECK(rx_seq_union(b, b) && b->n == 4);
    rx_seq_sort(b); rx_seq_dedup(b);
    CHECK(b->n == 2 && b->v[0].len == 1);
    CHECK(rx_byte_rank('e') > rx_byte_rank('z') && rx_byte_rank(' ') == 255);
    rx_seq_free(a); rx_seq_free(b);
}

/* ---- syntax ---------------------------------------------------------------------------------- */

static void prints(int line, const char *p, uint32_t flags, const char *ast_want, const char *hir_want)
{
    for (int k = 0; k < 2; k++) {
        const char *want = k ? hir_want : ast_want;
        rx_syntax *s;
        rx_options o = {.flags = flags | (k ? RX_BYTES : 0u)};
        rx_buf b = {0};
        if (!want) continue;
        run++;
        rx_status e = k ? rx_syntax_parse(p, strlen(p), &o, &s, NULL) : rx_syntax_parse_ast(p, strlen(p), &o, &s, NULL);
        if (e) { bad++; printf("FAIL automata.c:%d: %s: %s\n", line, p, rx_strerror(e)); continue; }
        if (!(k ? rx_hir_print(rx_syntax_hir(s), &b) : rx_ast_print(rx_syntax_ast(s), &b)) || b.len != strlen(want) || (b.len && memcmp(b.ptr, want, b.len))) {
            bad++;
            printf("FAIL automata.c:%d: %s of %s prints as %.*s, want %s\n", line, k ? "HIR" : "AST", p, (int)b.len, b.ptr ? b.ptr : "", want);
        }
        free(b.ptr);
        rx_syntax_free(s);
    }
}
#define AST(p) prints(__LINE__, p, 0, p, NULL)
#define HIR(p, want) prints(__LINE__, p, 0, NULL, want)

static rx_hir_props props(const char *p)
{
    rx_syntax *s;
    rx_options o = {.flags = RX_BYTES};
    rx_hir_props r = {0};
    if (rx_syntax_parse(p, strlen(p), &o, &s, NULL)) return r;
    r = rx_hir_properties(rx_syntax_hir(s));
    rx_syntax_free(s);
    return r;
}

static void syntax_tests(void)
{
    /* an AST prints back as it was written */
    AST(""); AST("abc"); AST("a|"); AST("|||"); AST("a|b|(?:c|d)e"); AST("a*b+?c??d{5}e{5,}?f{5,10}"); AST("(?i)a(?-i:b)(?s-mx:c)");
    AST("(a)(?P<foo>b)(?<bar>c)"); AST("\\x61\\x7F\\u0061\\U00000061\\x{61}\\u{61}\\U{61}\\x{10FFFF}"); AST("\\a\\f\\t\\n\\r\\v\\.\\-\\%");
    AST("^$\\A\\z\\b\\B\\<\\>\\b{start}\\b{end}\\b{start-half}\\b{end-half}"); AST("\\d\\D\\s\\S\\w\\W.");
    AST("\\pL\\PL\\p{Greek}\\P{sc=Greek}\\p{sc:Greek}\\p{sc!=Greek}"); AST("\\p{NoSuchThing}"); AST("[a]"); AST("[^a-z\\n-\\r]"); AST("[]a]"); AST("[^-a]");
    AST("[[:alnum:][:^space:]\\d\\pL]"); AST("[a-z&&[^aeiou]--b~~[c]]"); AST("[&&]"); AST("[a[b[c]]]"); AST("\xE2\x98\x83[\xCE\xB1-\xCF\x89]");
    AST("(?-u)\\xFF[\\xFF]\\W"); prints(__LINE__, "\\141\\0", RX_OCTAL, "\\141\\0", NULL);
    prints(__LINE__, " a b # note\n c {2, 3} [ x - z ] \\x { 6 1 }", RX_EXTENDED, "abc{2,3}[x-z]\\x{61}", NULL);

    const char *p = "ab(?<n>c|[^d])+?";
    rx_syntax *s;
    CHECK(!rx_syntax_parse_ast(p, strlen(p), NULL, &s, NULL) && !rx_syntax_hir(s));
    const rx_ast *a = rx_syntax_ast(s);
    CHECK(a->kind == RX_A_CAT && a->n == 3 && a->span.start == 0 && a->span.end == 16 && a->subs[1]->c == 'b' && a->subs[1]->span.start == 1);
    a = a->subs[2];
    CHECK(a->kind == RX_A_REP && a->form == '+' && !a->greedy && a->min == 1 && a->max == RX_INF && a->span.start == 2 && a->span.end == 16);
    a = a->subs[0];
    CHECK(a->kind == RX_A_GROUP && a->group == 1 && a->name.len == 1 && *a->name.ptr == 'n' && a->form == 0 && a->span.end == 14);
    a = a->subs[0];
    CHECK(a->kind == RX_A_ALT && a->n == 2 && a->span.start == 7 && a->span.end == 13);
    a = a->subs[1];
    CHECK(a->kind == RX_A_CLASS && a->negated && a->subs[0]->kind == RX_A_LITERAL && a->subs[0]->c == 'd' && a->span.start == 9);
    rx_syntax_free(s);

    p = "a # one\n#two\n(b) # three";
    rx_options x = {.flags = RX_EXTENDED};
    size_t n, line, col;
    CHECK(!rx_syntax_parse_ast(p, strlen(p), &x, &s, NULL));
    const rx_span *c = rx_syntax_comments(s, &n);
    CHECK(n == 3 && c[0].start == 2 && c[0].end == 7 && c[1].start == 8 && c[1].end == 12 && c[2].start == 17 && c[2].end == strlen(p));
    rx_syntax_free(s);
    rx_line_column(p, strlen(p), 14, &line, &col);
    CHECK(line == 3 && col == 2);
    rx_error e;
    CHECK(rx_syntax_parse_ast("a(", 2, NULL, &s, &e) == RX_E_GROUP_UNCLOSED && !s && e.start == 1);
    CHECK(rx_syntax_parse("\\p{NoSuchThing}", 15, NULL, &s, &e) == RX_E_PROPERTY_NOT_FOUND && !s);

    HIR("", "(?:)"); HIR("a", "a"); HIR("abc", "(?:abc)"); HIR("a|b", "[ab]"); HIR("ab|cd", "(?:(?:ab)|(?:cd))"); HIR("(?i-u)k", "(?-u:[Kk])"); HIR("(?i)k", "[Kk\xE2\x84\xAA]");
    HIR("(?<x>a)*b", "(?:(?P<x>a)*b)"); HIR("a{2}{3}", "(?:a{2}){3}"); HIR("a+?", "a+?"); HIR("(?U)a+", "a+?"); HIR("a{2,}", "a{2,}"); HIR("a{1}", "a"); HIR("a{0}", "(?:)");
    HIR("(?m)^$", "(?:(?m:^)(?m:$))"); HIR("^$\\b", "(?:\\A\\z\\b)"); HIR("[a&&b]", "[a&&b]"); HIR("(?-u)\\xFF", "(?-u:\\xFF)"); HIR("\\.", "\\."); HIR("[a-c]", "[a-c]");
    HIR("[b-\\x{E000}--\\x{E000}]", "[b-\xED\x9F\xBF]");        /* no surrogates are left behind */

    rx_hir_props r = props("^a(b)|^(c)$");
    CHECK(r.groups == 2 && r.static_groups == 1 && r.looks == (1u << RX_L_START | 1u << RX_L_END) && r.looks_prefix == 1u << RX_L_START);
    CHECK(r.looks_suffix == 0 && r.looks_suffix_any == 1u << RX_L_END && r.utf8 && !r.literal);
    r = props("(a)?|(b)");
    CHECK(r.static_groups == RX_INF && r.groups == 2);
    CHECK(props("abc").literal && props("ab|cd").literal_alt && !props("ab|cd").literal && !props("a+").literal_alt);
    CHECK(!props("(?-u)\\xFF").utf8 && !props("(?-u)[^a]").utf8 && props("(?-u)\\w").utf8 && props("(?s).").utf8);

    /* an HIR from nothing: (?P<w>[a-z]{2,3})-\z|ok */
    s = rx_syntax_new();
    rx_range az = {'a', 'z'};
    rx_hir *alts[2], *seq[3];
    seq[0] = rx_hir_group(s, rx_hir_repeat(s, rx_hir_class(s, &az, 1, true), 2, 3, true), 1, "w", 1);
    seq[1] = rx_hir_literal(s, "-", 1);
    seq[2] = rx_hir_assert(s, RX_L_END);
    alts[0] = rx_hir_concat(s, seq, 3);
    alts[1] = rx_hir_literal(s, "ok", 2);
    const rx_hir *h = rx_hir_alternate(s, alts, 2);
    rx_buf b = {0};
    CHECK(h && rx_hir_print(h, &b) && b.len == 36 && !memcmp(b.ptr, "(?:(?:(?P<w>[a-z]{2,3})\\-\\z)|(?:ok))", 36));
    free(b.ptr);
    rx_regex *re;
    CHECK(!rx_compile_hir(&h, 1, NULL, &re, NULL));
    CHECK(!rx_hir_repeat(s, NULL, 0, 1, true) && !rx_hir_repeat(s, alts[1], 3, 2, true) && !rx_hir_class(s, &(rx_range){5, 300}, 1, false));
    CHECK(rx_hir_fail(s)->n == 0 && rx_hir_alternate(s, NULL, 0)->kind == RX_H_CLASS);
    rx_syntax_free(s);                          /* the regex does not need it any more */
    rx_cache *cache = rx_cache_new(re);
    rx_input in = rx_input_of("12 xyz-", 7);
    rx_match m;
    rx_span g[2];
    CHECK(rx_group_index(re, 0, "w", 1) == 1 && rx_group_name(re, 0, 1).len == 1 && rx_pattern(re, 0).len == 0);
    CHECK(rx_captures(re, cache, &in, &m, g, 2) && m.start == 3 && m.end == 7 && g[1].start == 3 && g[1].end == 6);
    rx_cache_free(cache);
    rx_free(re);
}

/* Rebuilds a pattern's shape: kind numbers, with brackets around subs and commas in between. */
static bool v_pre(void *u, const rx_ast *a) { char t[8]; return rx_buf_put(u, t, (size_t)sprintf(t, "%d(", a->kind)); }
static bool v_mid(void *u, const rx_ast *a, uint32_t i) { (void)a; (void)i; return rx_buf_put(u, ",", 1); }
static bool v_post(void *u, const rx_ast *a) { (void)a; return rx_buf_put(u, ")", 1); }
static bool h_count(void *u, const rx_hir *h) { (void)h; return ++*(size_t *)u < 2000000; }
static bool h_mid(void *u, const rx_hir *h, uint32_t i) { *(size_t *)u += h->n == 2 && i == 1 ? 1000000 : 0; return true; }

static void syntax_more_tests(void)
{
    rx_syntax *s, *s2;
    rx_buf b = {0};
    CHECK(!rx_syntax_parse_ast("a(b|c)*[x&&y]", 13, NULL, &s, NULL));
    CHECK(rx_ast_visit(rx_syntax_ast(s), &(rx_ast_visitor){v_pre, v_mid, v_post}, &b));
    CHECK(b.len == 40 && !memcmp(b.ptr, "11(2(),8(9(10(2(),2()))),7(15(2(),2())))", 40));
    /* change the tree, then make an HIR of it */
    rx_ast *lit = rx_syntax_ast(s)->subs[0];
    lit->c = 'Z';
    CHECK(!rx_syntax_translate(rx_syntax_ast(s), &(rx_options){.flags = RX_ICASE}, &s2, NULL));
    b.len = 0;
    CHECK(rx_hir_print(rx_syntax_hir(s2), &b) && b.len == 23 && !memcmp(b.ptr, "(?:[Zz]([BCbc])*[a&&b])", 23));
    rx_syntax_free(s); rx_syntax_free(s2);
    CHECK(!rx_syntax_parse_ast(" a \\  # x", 9, &(rx_options){.flags = RX_EXTENDED}, &s, NULL));
    CHECK(!rx_syntax_translate(rx_syntax_ast(s), &(rx_options){.flags = RX_EXTENDED}, &s2, NULL) && rx_syntax_hir(s2)->n == 2);
    rx_syntax_free(s); rx_syntax_free(s2);

    /* a tree far deeper than any stack */
    s = rx_syntax_new();
    rx_hir *h = rx_hir_literal(s, "a", 1);
    for (int i = 0; i < 100000; i++) h = rx_hir_group(s, h, 1, NULL, 0);
    size_t n = 0;
    CHECK(rx_hir_visit(h, &(rx_hir_visitor){.pre = h_count}, &n) && n == 100001);
    n = 1999000;
    CHECK(!rx_hir_visit(h, &(rx_hir_visitor){.pre = h_count}, &n) && n == 2000000);
    n = 0;
    rx_hir *two[] = {rx_hir_dot(s, true, "\n"), rx_hir_dot(s, false, "")};
    CHECK(rx_hir_visit(rx_hir_concat(s, two, 2), &(rx_hir_visitor){h_count, h_mid, NULL}, &n) && n == 1000003);
    CHECK(two[0]->n == 3 && two[0]->u.ranges[0].hi == 9 && two[0]->u.ranges[1].lo == 11 && two[0]->u.ranges[2].lo == 0xE000 && two[1]->n == 1 && two[1]->u.ranges[0].hi == 255);
    CHECK(!rx_hir_dot(s, true, "\xFF") && rx_hir_memory(two[0]) > sizeof(rx_hir));
    rx_syntax_free(s);
    free(b.ptr);

    rx_hir_props pr[2] = {props("^a(b)$"), props("^(c)")};
    rx_hir_props u = rx_hir_props_union(pr, 2);
    CHECK(u.looks_prefix == 1u << RX_L_START && !u.looks_suffix && u.looks_suffix_any == 1u << RX_L_END && u.groups == 2 && u.static_groups == 1);

    /* a reversed assertion holds in the reversed text exactly where the original does */
    static const char abc[] = {'a', '-', '\n', '\r', '_'};
    for (int code = 0; code < 625; code++) {
        char t[4], r[4];
        for (int i = 0, k = code; i < 4; i++, k /= 5) t[i] = r[3 - i] = abc[k % 5];
        for (size_t at = 0; at <= 4; at++)
            for (int l = 0; l < RX_L_COUNT; l++) {
                bool crlf = l == RX_L_START_CRLF || l == RX_L_END_CRLF;     /* \r\n is not symmetric */
                if (!crlf && rx_look_matches((rx_look)l, '\n', t, 4, at) != rx_look_matches(rx_look_reversed((rx_look)l), '\n', r, 4, 4 - at)) { CHECK(!"reversed look"); code = 625; }
            }
    }
    CHECK(rx_look_matches(RX_L_START_CRLF, '\n', "\r\n", 2, 2) && !rx_look_matches(RX_L_START_CRLF, '\n', "\r\n", 2, 1) && rx_look_matches(RX_L_START_LF, 0, "a\0b", 3, 2));
    CHECK(rx_look_matches(RX_L_WEND_U, '\n', "\xCE\xB4 ", 3, 2) && !rx_look_matches(RX_L_WEND_A, '\n', "\xCE\xB4 ", 3, 2) && !rx_look_matches(RX_L_END, '\n', "", 0, 1));
    CHECK(rx_look_char(RX_L_WORD_U) == 0x1D6C3 && (RX_LOOKS_ANCHOR | RX_LOOKS_WORD) == RX_LOOKS_ALL);

    static const char *const v[] = {"abc", "x"};
    rx_seq *q = seq_of(v, 2);
    char got[64];
    CHECK(rx_seq_is_exact(q) && rx_seq_min_len(q) == 1 && rx_seq_max_len(q) == 3 && rx_seq_union_len(q, q) == 4 && rx_seq_cross_len(q, q) == 4);
    CHECK(rx_seq_reverse(q) && (seq_text(q, got, sizeof got), !strcmp(got, "'cba','x'")));
    rx_seq_make_inexact(q);
    CHECK(!rx_seq_is_exact(q) && q->finite);
    rx_seq_make_infinite(q);
    CHECK(!q->finite && rx_seq_min_len(q) == RX_NONE && rx_seq_cross_len(q, q) == RX_NONE);
    rx_seq_free(q);
    rx_utf8_ranges ur = rx_utf8_ranges_of(0x3B1, 0x3B1);
    rx_byte_range br[4];
    n = rx_utf8_next(&ur, br);
    CHECK(rx_utf8_matches(br, n, "\xCE\xB1z", 3) && !rx_utf8_matches(br, n, "\xCE", 1) && !rx_utf8_matches(br, n, "\xCE\xB2", 2));
}

static bool ranges_are(rx_ranges r, const rx_range *want, size_t n) { bool ok = r.n == n && !memcmp(r.v, want, n * sizeof *want); free(r.v); return ok; }
#define RANGES(r, ...) ranges_are(r, (const rx_range[]){__VA_ARGS__}, sizeof((const rx_range[]){__VA_ARGS__}) / sizeof(rx_range))

static void unicode_tests(void)
{
    rx_ranges r;
    CHECK(!rx_unicode_class("ASCII", NULL, &r) && RANGES(r, {0, 0x7F}));
    CHECK(rx_unicode_class("nope", NULL, &r) == RX_E_PROPERTY_NOT_FOUND && rx_unicode_class("sc", "nope", &r) == RX_E_PROPERTY_VALUE_NOT_FOUND);
    CHECK(!rx_unicode_class("sc", "Greek", &r) && r.n > 10);
    free(r.v);
    CHECK(!rx_unicode_class("\\w", NULL, &r) && r.v[0].lo == '0');
    free(r.v);
    const rx_range a[] = {{'x', 'z'}, {'a', 'f'}, {'g', 'g'}}, b[] = {{'e', 'y'}};
    CHECK(!rx_class_op('=', a, 3, NULL, 0, false, &r) && RANGES(r, {'a', 'g'}, {'x', 'z'}));
    CHECK(!rx_class_op('|', a, 3, b, 1, false, &r) && RANGES(r, {'a', 'z'}));
    CHECK(!rx_class_op('&', a, 3, b, 1, false, &r) && RANGES(r, {'e', 'g'}, {'x', 'y'}));
    CHECK(!rx_class_op('-', a, 3, b, 1, false, &r) && RANGES(r, {'a', 'd'}, {'z', 'z'}));
    CHECK(!rx_class_op('~', a, 3, b, 1, false, &r) && RANGES(r, {'a', 'd'}, {'h', 'w'}, {'z', 'z'}));
    CHECK(!rx_class_op('!', b, 1, NULL, 0, true, &r) && RANGES(r, {0, 'd'}, {'z', 0xFF}));
    CHECK(!rx_class_op('i', (const rx_range[]){{'k', 'k'}}, 1, NULL, 0, false, &r) && RANGES(r, {'K', 'K'}, {'k', 'k'}, {0x212A, 0x212A}));
    CHECK(!rx_class_op('i', (const rx_range[]){{'k', 'k'}}, 1, NULL, 0, true, &r) && RANGES(r, {'K', 'K'}, {'k', 'k'}));
    CHECK(rx_is_word_char(0x3B1) && !rx_is_word_char('-') && rx_is_meta('-') && !rx_is_meta('%') && rx_is_escapable('%') && !rx_is_escapable('<') && !rx_is_escapable('a'));

    /* every codepoint is covered by exactly one of the sequences, and no surrogate is */
    rx_utf8_ranges u = rx_utf8_ranges_of(0, 0x10FFFF);
    rx_byte_range q[4];
    size_t n, total = 0, seqs = 0;
    while ((n = rx_utf8_next(&u, q))) { size_t k = 1; for (size_t i = 0; i < n; i++) k *= (size_t)(q[i].hi - q[i].lo) + 1; total += k; seqs++; }
    CHECK(total == 0x110000 - 0x800 && seqs == 9);
}

/* ---- tables ---------------------------------------------------------------------------------- */

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }

static rx_table *table(const char *p, uint32_t flags, bool reverse)
{
    rx_nfa *nfa;
    rx_table *t = NULL;
    if (rx_nfa_new(&(rx_str){p, strlen(p)}, 1, NULL, reverse, &nfa, NULL)) return NULL;
    rx_table_new(nfa, &(rx_table_options){.flags = flags}, &t);
    rx_nfa_free(nfa);
    return t;
}

static void damage_tests(void)
{
    rx_table *t;
    rx_input in;
    rx_half h;
    /* damaged tables are refused, or at least harmless. The copy has no slack after it for a
     * sanitizer or debugger to miss; every single-byte change is tried on small tables. */
    static const char *const pats[] = {"a+b|\\d{2}", "(?-u)foo\\b", "[a-c]x*$"};
    size_t loaded = 0, refused = 0;
    for (int k = 0; k < 6; k++) {
        rx_table *dense = table(pats[k / 2], RX_T_MINIMIZE, false), *sp = NULL;
        CHECK(dense && !rx_table_to_sparse(dense, &sp));
        size_t len;
        const void *bytes = rx_table_bytes(k & 1 ? sp : dense, &len);
        uint8_t *copy = malloc(len);
        memcpy(copy, bytes, len);
        for (size_t cut = 0; cut < len; cut += 1 + cut / 16) CHECK(rx_table_from_bytes(copy, cut, &t) == RX_E_BAD_TABLE);
        for (size_t i = 0; i < 40000; i++) {
            size_t at = i < len ? i : rnd((uint32_t)len);
            uint8_t old = copy[at];
            copy[at] = (uint8_t)(old ^ (1 + rnd(255)));
            if (rx_table_from_bytes(copy, len, &t) == RX_OK) {
                loaded++;
                for (int q = 0; q < 2; q++) {
                    in = rx_input_of("xxaab 12 foo cxx", 16);
                    in.anchored = q;
                    rx_overlap o = {0};
                    bool ok = rx_table_find_end(t, &in, &h) != RX_MATCH || h.pattern < rx_table_pattern_count(t);
                    for (int z = 0; z < 50 && rx_table_next_overlap(t, &in, &o, &h) == RX_MATCH; z++) ok = ok && h.pattern < rx_table_pattern_count(t);
                    if (!ok) { CHECK(!"a loaded table reports a pattern it does not have"); i = 40000; }
                }
                rx_table_free(t);
            } else refused++;
            copy[at] = old;
        }
        free(copy);
        rx_table_free(dense); rx_table_free(sp);
    }
    CHECK(refused > 0 && loaded > 0);
}

static void table_tests(void)
{
    /* The textbook DFA has 4 states. As matches show a byte late, two of them get a twin that says "and
     * something just matched", there is one for "matched, and nothing can follow", and dead and quit. */
    rx_table *t = table("(?-u)[ab]*abb", RX_T_MINIMIZE | RX_T_ANCHORED, false), *d = table("(?-u)[ab]*abb", RX_T_ANCHORED, false);
    CHECK(t && d && rx_table_state_count(t) <= rx_table_state_count(d) && rx_table_state_count(t) == 9);
    rx_table_free(t); rx_table_free(d);

    /* one that never matches */
    rx_nfa *none;
    rx_input ni = rx_input_of("ab", 2);
    rx_half nh;
    CHECK(!rx_nfa_new(NULL, 0, NULL, false, &none, NULL) && !rx_table_new(none, &(rx_table_options){.flags = RX_T_MINIMIZE}, &t));
    CHECK(rx_table_find_end(t, &ni, &nh) == RX_NOMATCH);
    rx_table_free(t);
    rx_nfa_free(none);
    t = table("[a&&b]", RX_T_MINIMIZE, false);
    CHECK(t && rx_table_find_end(t, &ni, &nh) == RX_NOMATCH);
    CHECK(!rx_table_to_sparse(t, &d) && rx_table_find_end(d, &ni, &nh) == RX_NOMATCH);
    rx_table_free(t); rx_table_free(d);

    /* by hand, a byte at a time */
    t = table("foo[0-9]+", 0, false);
    uint32_t id = rx_table_start(t, false, -1);
    const char *hay = "a foo12b";
    size_t last = 0;
    for (size_t i = 0; hay[i]; i++) { id = rx_table_step(t, id, (uint8_t)hay[i]); if (rx_table_matches(t, id, NULL)) last = i; if (rx_table_is_dead(t, id)) break; }
    CHECK(last == 7 && !rx_table_is_quit(t, id));
    id = rx_table_start(t, true, -1);
    CHECK(rx_table_is_dead(t, rx_table_step(t, id, 'x')));
    rx_table_free(t);

    rx_input in = rx_input_of("a\xC3\xA9", 3);
    rx_half h;
    CHECK(!table("\\bfoo", 0, false));
    t = table("a\\b", RX_T_WORD_ASCII, false);
    CHECK(rx_table_find_end(t, &in, &h) == RX_GAVE_UP);
    in = rx_input_of("a b", 3);
    CHECK(rx_table_find_end(t, &in, &h) == RX_MATCH && h.at == 1);
    rx_table_free(t);

    t = table("b+", RX_T_ANCHORED, false);
    in = rx_input_of("abb", 3);
    CHECK(rx_table_find_end(t, &in, &h) == RX_UNSUPPORTED && rx_table_find_start(t, &in, &h) == RX_UNSUPPORTED);
    in.anchored = true;
    CHECK(rx_table_find_end(t, &in, &h) == RX_NOMATCH);
    in.start = 1;
    CHECK(rx_table_find_end(t, &in, &h) == RX_MATCH && h.at == 3);
    in.only_pattern = 1;
    CHECK(rx_table_find_end(t, &in, &h) == RX_UNSUPPORTED);
    rx_table_free(t);

    rx_nfa *nfa;
    CHECK(!rx_nfa_new(&(rx_str){"a.*c", 4}, 1, &(rx_options){.flags = RX_NO_UNICODE | RX_BYTES}, false, &nfa, NULL));
    bool quit[256] = {['!'] = true};
    CHECK(!rx_table_new(nfa, &(rx_table_options){.quit = quit}, &t));
    in = rx_input_of("a!c", 3);
    CHECK(rx_table_find_end(t, &in, &h) == RX_GAVE_UP);
    in = rx_input_of("abc!", 4);
    in.end = 3;                                 /* the byte after the end is looked at too */
    CHECK(rx_table_find_end(t, &in, &h) == RX_GAVE_UP);
    rx_table_free(t);
    CHECK(rx_table_new(nfa, &(rx_table_options){.size_limit = 64}, &t) == RX_OK || !t);
    rx_table_free(t);
    rx_nfa_free(nfa);
    CHECK(!rx_nfa_new(&(rx_str){"[01]*1[01]{20}", 14}, 1, NULL, false, &nfa, NULL));
    CHECK(rx_table_new(nfa, &(rx_table_options){.size_limit = 1 << 20}, &t) == RX_E_TOO_BIG && !t);
    rx_nfa_free(nfa);

    /* anchored search for one pattern of several */
    rx_str set[] = {{"[a-z]+", 6}, {"foo|bar", 7}, {"o+", 2}};
    rx_table *rev;
    CHECK(!rx_table_pair(set, 3, NULL, &(rx_table_options){.flags = RX_T_PER_PATTERN}, &t, &rev, NULL));
    in = rx_input_of("foobar", 6);
    in.anchored = true;
    static const size_t ends[] = {6, 6, 3, 0};
    for (uint32_t p = 0; p < 4; p++) {
        in.only_pattern = p;
        int r = rx_table_find_end(t, &in, &h);
        CHECK(p == 3 ? r == RX_NOMATCH : r == RX_MATCH && h.at == ends[p] && h.pattern == (p ? p - 1 : 0));
    }
    in.only_pattern = 4;
    CHECK(rx_table_find_end(t, &in, &h) == RX_NOMATCH);
    rx_table_free(t); rx_table_free(rev);
    rx_regex *re;
    rx_match m;
    CHECK(!rx_compile_set(set, 3, NULL, &re, NULL));
    rx_cache *c = rx_cache_new(re);
    for (uint32_t p = 0; p < 5; p++) {
        in.only_pattern = p;
        bool r = rx_find(re, c, &in, &m);
        CHECK(p > 2 ? !r : r && m.start == 0 && m.end == ends[p] && m.pattern == (p ? p - 1 : 0));
    }
    rx_cache_free(c); rx_free(re);
}

/* Against the obvious search, on random literals and texts that make many near misses. */
static void prefilter_tests(void)
{
    static const char *const want[] = {"memchr", "memmem", "byteset", "teddy", "aho-corasick"};
    int met[5] = {0};
    char pool[400][80], hay[700];
    rx_str lits[400];
    for (int round = 0; round < 1500; round++) {
        uint32_t letters = 1 + rnd(6), kind = rnd(5), n = kind == 0 ? 1 + rnd(3) : kind == 1 ? 1 : kind == 2 ? 4 + rnd(9) : kind == 3 ? 2 + rnd(63) : 65 + rnd(300);
        for (uint32_t i = 0; i < n; i++) {
            size_t len = kind == 0 || kind == 2 ? 1 : kind == 1 ? 1 + rnd(79) : 1 + rnd(9);
            for (size_t k = 0; k < len; k++) pool[i][k] = (char)('a' + rnd(kind == 2 ? 20 : rnd(9) ? letters : 1));
            lits[i] = (rx_str){pool[i], len};
        }
        rx_prefilter *p = rx_prefilter_new(lits, n);
        CHECK(p != NULL);
        rx_prefilter_info d = rx_prefilter_describe(p);
        for (int k = 0; k < 5; k++) met[k] += !strcmp(d.name, want[k]);
        size_t len = rnd(sizeof hay), start = rnd(3) ? 0 : rnd((uint32_t)len + 1), end = rnd(3) ? len : start + rnd((uint32_t)(len - start) + 1);
        for (size_t i = 0; i < len; i++) hay[i] = (char)('a' + rnd(kind == 2 ? 26 : letters + (rnd(9) == 0)));
        char *exact = malloc(len ? len : 1);            /* so that the guard build sees overruns */
        memcpy(exact, hay, len);
        for (size_t at = start; at <= end;) {
            rx_span want_s = {RX_NONE, 0}, s = {RX_NONE, 0}, pre = {RX_NONE, 0};
            size_t here = RX_NONE;
            for (size_t i = at; i < end && want_s.start == RX_NONE; i++)
                for (uint32_t k = 0; k < n; k++) if (lits[k].len <= end - i && !memcmp(exact + i, lits[k].ptr, lits[k].len)) { want_s = (rx_span){i, i + lits[k].len}; break; }
            if (want_s.start == at) here = want_s.end;
            bool f = rx_prefilter_find(p, exact, at, end, &s), g = rx_prefilter_prefix(p, exact, at, end, &pre);
            if (f != (want_s.start != RX_NONE) || (f && (s.start != want_s.start || s.end != want_s.end)) || g != (here != RX_NONE) || (g && (pre.start != at || pre.end != here))) {
                CHECK(!"prefilter");
                printf("  %s, %u literals, [%zu,%zu): %zu..%zu, want %zu..%zu\n", d.name, n, at, end, s.start, s.end, want_s.start, want_s.end);
                break;
            }
            run++;
            if (!f) break;
            at = rnd(2) ? s.end : s.start + 1;
        }
        free(exact);
        rx_prefilter_free(p);
    }
    for (int k = 0; k < 5; k++) CHECK(met[k] > 20 || (k == 3 && !TEDDY));
    /* a long literal in text that almost matches everywhere: quadratic if done naively */
    enum { N = 400000, L = 60000 };
    char *a = malloc(N), *l = malloc(L);
    memset(a, 'a', N); memset(l, 'a', L);
    l[40] = 'b';
    for (int i = 0; i + 41 < N; i += 41) a[i + 40] = 'b';
    rx_prefilter *p = rx_prefilter_new(&(rx_str){l, L}, 1);
    rx_span s;
    CHECK(p && !rx_prefilter_find(p, a, 0, N, &s));
    memcpy(a + N - L - 7, l, L);
    CHECK(rx_prefilter_find(p, a, 0, N, &s) && s.start == N - L - 7 && s.end == N - 7);
    rx_prefilter_free(p);
    free(a); free(l);
    CHECK(!rx_prefilter_new((rx_str[]){{"a", 1}, {"", 0}}, 2) && !rx_prefilter_new(NULL, 0));
    rx_syntax *y;
    CHECK(!rx_syntax_parse("(foo|bar)\\d+", 12, NULL, &y, NULL));
    p = rx_prefilter_from_hir((const rx_hir *[]){rx_syntax_hir(y)}, 1, false);
    CHECK(p && !strcmp(rx_prefilter_describe(p).name, TEDDY ? "teddy" : "aho-corasick") && rx_prefilter_describe(p).fast == TEDDY && rx_prefilter_describe(p).max_len == 3 && rx_prefilter_describe(p).memory > 0);
    rx_prefilter_free(p); rx_syntax_free(y);
    CHECK(!rx_syntax_parse("\\w+", 3, NULL, &y, NULL) && !rx_prefilter_from_hir((const rx_hir *[]){rx_syntax_hir(y)}, 1, false));
    rx_syntax_free(y);
}

/* Every table feature against the plain table, on random texts long enough to skip through. */
static void table_feature_tests(void)
{
    static const struct { const char *p; uint32_t flags; const char *lit; } pats[] = {
        {"foo[^z]*z", 0, "foo"}, {"(?s)a.*b", RX_BYTES, "a"}, {"\"[^\"]*\"", 0, "\""}, {"x[^x]*", 0, "x"}, {"(?m)^b[^\\n]*$", 0, "b"},
        {"(?-u:\\b)foo[^a]+", 0, "foo"}, {"[^a]*a", 0, NULL}, {"x[^z\\xFF]*", RX_BYTES | RX_NO_UNICODE, "x"}, {"(?-u)[^a]+|a[^bz]{2}", RX_BYTES, NULL}, {"b*", 0, NULL}};
    size_t accelerated = 0;
    for (size_t i = 0; i < sizeof pats / sizeof *pats; i++) {
        rx_nfa *f, *r;
        rx_options o = {.flags = pats[i].flags};
        rx_str one = {pats[i].p, strlen(pats[i].p)};
        CHECK(!rx_nfa_new(&one, 1, &o, false, &f, NULL) && !rx_nfa_new(&one, 1, &o, true, &r, NULL));
        rx_prefilter *pf = pats[i].lit ? rx_prefilter_new(&(rx_str){pats[i].lit, strlen(pats[i].lit)}, 1) : NULL;
        rx_table *plain[2], *t[4], *rev[4];
        rx_table_options po = {.flags = RX_T_NO_ACCEL}, pr = {.flags = RX_T_NO_ACCEL | RX_T_ALL | RX_T_ANCHORED};
        CHECK(!rx_table_new(f, &po, &plain[0]) && !rx_table_new(r, &pr, &plain[1]) && !rx_table_describe(plain[0]).accelerated);
        for (int k = 0; k < 4; k++) {                   /* prefilter or not, sparse or not */
            rx_table_options q = {.flags = RX_T_MINIMIZE, .prefilter = k & 1 ? pf : NULL}, qr = {.flags = RX_T_ALL | RX_T_ANCHORED};
            CHECK(!rx_table_new(f, &q, &t[k]) && !rx_table_new(r, &qr, &rev[k]));
            if (k & 2) {
                rx_table *s;
                CHECK(!rx_table_to_sparse(t[k], &s)); rx_table_free(t[k]); t[k] = s;
                CHECK(!rx_table_to_sparse(rev[k], &s)); rx_table_free(rev[k]); rev[k] = s;
            }
            accelerated += rx_table_describe(t[k]).accelerated + rx_table_describe(rev[k]).accelerated;
        }
        rx_hybrid *hf = rx_hybrid_new(f, &(rx_hybrid_options){.prefilter = pf}), *hr = rx_hybrid_new(r, &(rx_hybrid_options){.all = true});
        rx_vm *vm[2];
        CHECK(!rx_vm_new(f, RX_VM_PIKE, &(rx_vm_options){.prefilter = pf}, &vm[0]) && !rx_vm_new(f, RX_VM_BACKTRACK, &(rx_vm_options){.prefilter = pf, .limit = 1 << 20}, &vm[1]));
        for (int round = 0; round < 300; round++) {
            size_t len = rnd(200);
            char *hay = malloc(len ? len : 1);
            for (size_t k = 0; k < len; k++) hay[k] = "cde\nfozabx\"  \xFF"[rnd(rnd(3) ? 4 : 14)];
            if (len > 9 && rnd(2)) memcpy(hay + rnd((uint32_t)len - 3), "foo", 3);
            /* backwards from anywhere, not just from where matches end */
            for (int k = 0; k < 4; k++) {
                rx_input back = rx_input_of(hay, len);
                rx_half s0 = {0}, s1 = {0};
                back.end = rnd((uint32_t)len + 1);
                CHECK(rx_table_find_start(plain[1], &back, &s0) == rx_table_find_start(rev[k], &back, &s1) && s0.at == s1.at);
            }
            rx_iter base = rx_iter_of(hay, len);
            if (!rnd(4)) base.in.start = rnd((uint32_t)len + 1);
            if (!rnd(4)) base.in.end = base.in.start + rnd((uint32_t)(len - base.in.start) + 1);
            base.in.anchored = !rnd(5);
            rx_iter i0 = base, it[7] = {base, base, base, base, base, base, base};
            for (int live = 1; live == 1;) {
                rx_match m0 = {0}, m = {0};
                live = rx_table_next(plain[0], plain[1], &i0, &m0);
                for (int k = 0; k < 7; k++) {
                    int q = k < 4 ? rx_table_next(t[k], rev[k], &it[k], &m) : k == 4 ? rx_hybrid_next(hf, hr, &it[k], &m) : rx_vm_next(vm[k - 5], &it[k], &m, NULL, 0);
                    run++;
                    if (q != live || (live == 1 && (m.start != m0.start || m.end != m0.end))) {
                        bad++;
                        printf("FAIL table features: %s, way %d: got %d %zu..%zu, want %d %zu..%zu in '%.*s'\n", pats[i].p, k, q, m.start, m.end, live, m0.start, m0.end, (int)len, hay);
                        live = 0;
                        round = 1000;
                        break;
                    }
                }
            }
            free(hay);
        }
        rx_vm_free(vm[0]); rx_vm_free(vm[1]); rx_hybrid_free(hf); rx_hybrid_free(hr);
        for (int k = 0; k < 4; k++) { rx_table_free(t[k]); rx_table_free(rev[k]); }
        rx_table_free(plain[0]); rx_table_free(plain[1]); rx_prefilter_free(pf); rx_nfa_free(f); rx_nfa_free(r);
    }
    CHECK(accelerated > 20);

    /* what can be asked of a table */
    rx_nfa *f;
    rx_table *t, *b;
    uint8_t bytes[3];
    CHECK(!rx_nfa_new(&(rx_str){"(?s-u)foo[^z]*z", 15}, 1, &(rx_options){.flags = RX_BYTES}, false, &f, NULL));
    CHECK(!rx_table_new(f, &(rx_table_options){.flags = RX_T_START | RX_T_ANCHORED}, &t));
    rx_table_info d = rx_table_describe(t);
    CHECK(d.start_anchored && !d.start_unanchored && !d.start_per_pattern && d.start_states && !d.sparse && !d.reverse && !d.has_empty && d.accelerated == 1);
    CHECK(d.classes == 7 && d.stride == 8 && d.memory > d.states * d.stride * 4 && d.patterns == 1 && d.special >= 4);
    uint32_t id = rx_table_start(t, true, -1);
    CHECK(rx_table_is_start(t, id) && rx_table_is_special(t, id) && !rx_table_accelerator(t, id, bytes));
    for (int i = 0; i < 3; i++) id = rx_table_step(t, id, (uint8_t)"foo"[i]);
    CHECK(rx_table_accelerator(t, id, bytes) == 1 && bytes[0] == 'z' && !rx_table_is_start(t, id));
    size_t len = rx_table_write(t, RX_BIG, NULL, 0), native;
    uint32_t *big = malloc(len), *back = malloc(len);
    const void *raw = rx_table_bytes(t, &native);
    CHECK(len == native && rx_table_write(t, RX_BIG, big, len) == len && rx_table_write(t, RX_LITTLE, back, len) == len);
    CHECK(!memcmp(raw, back, len) && memcmp(raw, big, len) && rx_table_from_bytes(big, len, &b) == RX_E_BAD_TABLE);
    CHECK(__builtin_bswap32(big[2]) == back[2] && __builtin_bswap32(big[len / 4 - 1]) == back[len / 4 - 1] && !memcmp((char *)big + 100, (char *)back + 100, 600));
    CHECK(!rx_table_from_bytes_unchecked(back, len, &b));
    rx_input in = rx_input_of("foo..z", 6);
    rx_half h;
    in.anchored = true;
    CHECK(rx_table_find_end(b, &in, &h) == RX_MATCH && h.at == 6);
    rx_table_free(b); free(big); free(back);
    CHECK(rx_table_new(f, &(rx_table_options){.table_limit = len - 1, .flags = RX_T_START | RX_T_ANCHORED}, &b) == RX_E_TOO_BIG && !b);
    CHECK(!rx_table_new(f, &(rx_table_options){.table_limit = len, .flags = RX_T_START | RX_T_ANCHORED}, &b));
    rx_table_free(b); rx_table_free(t); rx_nfa_free(f);

    rx_match m;
    in = rx_input_of("ab", 2);
    CHECK(!rx_table_trivial(true, &t) && rx_table_find_end(t, &in, &h) == RX_MATCH && h.at == 0 && rx_table_describe(t).has_empty);
    rx_table_free(t);
    CHECK(!rx_table_trivial(false, &t) && rx_table_find_end(t, &in, &h) == RX_NOMATCH);
    rx_table_free(t);

    /* start states that do not depend on what comes before */
    static const struct { const char *p; bool universal, anchored; } starts[] = {{"abc", true, false}, {"^abc", false, true}, {"(?m)^a|b", false, false}, {"(?-u:\\b)a", false, false}, {"a$", true, false}};
    for (size_t i = 0; i < sizeof starts / sizeof *starts; i++) {
        CHECK(!rx_nfa_new(&(rx_str){starts[i].p, strlen(starts[i].p)}, 1, NULL, false, &f, NULL) && !rx_table_new(f, NULL, &t));
        CHECK(rx_table_start_universal(t, false, &id) == starts[i].universal && rx_table_describe(t).always_anchored == starts[i].anchored);
        if (starts[i].universal) CHECK(id == rx_table_start(t, false, 'q'));
        rx_table_free(t); rx_nfa_free(f);
    }

    /* why a search gave up, by table and lazily, each way */
    bool quit[256] = {['!'] = true};
    rx_nfa *r = NULL;
    CHECK(!rx_nfa_new(&(rx_str){"[a-z!]+", 7}, 1, NULL, false, &f, NULL) && !rx_nfa_new(&(rx_str){"[a-z!]+", 7}, 1, NULL, true, &r, NULL));
    CHECK(!rx_table_new(f, &(rx_table_options){.quit = quit}, &t) && !rx_table_new(r, &(rx_table_options){.quit = quit}, &b));
    rx_hybrid *hf = rx_hybrid_new(f, &(rx_hybrid_options){.quit = quit}), *hr = rx_hybrid_new(r, &(rx_hybrid_options){.quit = quit});
    in = rx_input_of("ab!cd", 5);
    for (int k = 0; k < 2; k++) {
        in.start = 0; in.end = 5;
        h = (rx_half){0};
        CHECK((k ? rx_hybrid_find_end(hf, &in, &h) : rx_table_find_end(t, &in, &h)) == RX_GAVE_UP && h.at == 2 && h.pattern == (RX_WHY_QUIT | '!'));
        h = (rx_half){0};
        CHECK((k ? rx_hybrid_find_start(hr, &in, &h) : rx_table_find_start(b, &in, &h)) == RX_GAVE_UP && h.at == 2 && h.pattern == (RX_WHY_QUIT | '!'));
        in.start = 3;
        CHECK((k ? rx_hybrid_find_end(hf, &in, &h) : rx_table_find_end(t, &in, &h)) == RX_GAVE_UP && h.at == 2);
        in.start = 0; in.end = 2;
        CHECK((k ? rx_hybrid_find_start(hr, &in, &h) : rx_table_find_start(b, &in, &h)) == RX_GAVE_UP && h.at == 2);
        in.end = 5;
        rx_overlap o = {0};
        int q, n = 0;
        while ((q = k ? rx_hybrid_next_overlap(hf, &in, &o, &h) : rx_table_next_overlap(t, &in, &o, &h)) == RX_MATCH) n++;
        CHECK(q == RX_GAVE_UP && h.at == 2 && h.pattern == (RX_WHY_QUIT | '!') && n == 1);
        CHECK((k ? rx_hybrid_find(hf, hr, &in, &m) : rx_table_find(t, b, &in, &m)) == RX_GAVE_UP && m.start == 2 && m.end == 2 && m.pattern == (RX_WHY_QUIT | '!'));
    }
    rx_table_free(t); rx_table_free(b); rx_hybrid_free(hf); rx_hybrid_free(hr); rx_nfa_free(r);

    /* the lazy one by hand, with its progress */
    CHECK(!rx_hybrid_new(f, &(rx_hybrid_options){.cache = rx_hybrid_min_cache(f) - 1, .strict = true}));
    hf = rx_hybrid_new(f, &(rx_hybrid_options){.cache = rx_hybrid_min_cache(f), .strict = true, .start_states = true});
    CHECK(hf && rx_hybrid_memory(hf) > rx_hybrid_min_cache(f));
    rx_hybrid_search_start(hf, 10);
    id = rx_hybrid_start(hf, false, -1);
    CHECK(rx_hybrid_is_start(id) && !rx_hybrid_is_match(id));
    id = rx_hybrid_step(hf, rx_hybrid_step(hf, id, 'a'), 'b');
    CHECK(rx_hybrid_is_match(id) && !rx_hybrid_is_start(id) && !rx_hybrid_is_dead(id));
    rx_hybrid_search_update(hf, 12);
    CHECK(rx_hybrid_search_len(hf) == 2);
    rx_hybrid_search_finish(hf, 15);
    rx_hybrid_search_start(hf, 100);
    CHECK(rx_hybrid_search_len(hf) == 5);
    rx_hybrid_free(hf); rx_nfa_free(f);

    /* a Unicode \b is fine if it is made to quit by hand */
    for (int i = 0x80; i < 256; i++) quit[i] = true;
    CHECK(!rx_nfa_new(&(rx_str){"\\bfoo", 5}, 1, NULL, false, &f, NULL) && !rx_table_new(f, &(rx_table_options){.quit = quit}, &t));
    quit[0xFF] = false;
    CHECK(rx_table_new(f, &(rx_table_options){.quit = quit}, &b) == RX_E_DFA_WORD);
    rx_table_free(t); rx_nfa_free(f);
}

static void engine_option_tests(void)
{
    /* one-pass: 16 groups are fine, 17 are not; and every kind of assertion */
    char p[200];
    for (int n = 16; n <= 17; n++) {
        size_t len = 0;
        for (int i = 0; i < n; i++) len += (size_t)sprintf(p + len, "(%c)", 'a' + i);
        rx_nfa *f;
        rx_vm *vm;
        CHECK(!rx_nfa_new(&(rx_str){p, len}, 1, NULL, false, &f, NULL) && rx_vm_new(f, RX_VM_ONEPASS, NULL, &vm) == (n == 16 ? RX_OK : RX_E_NOT_ONEPASS));
        if (n == 16) {
            rx_input in = rx_input_of("abcdefghijklmnop", 16);
            rx_match m;
            rx_span g[17];
            in.anchored = true;
            CHECK(rx_vm_search(vm, &in, &m, g, 17) == RX_MATCH && m.end == 16);
            for (size_t i = 1; i < 17; i++) CHECK(g[i].start == i - 1 && g[i].end == i);
            CHECK(rx_vm_memory(vm) > 1000);
        }
        rx_vm_free(vm); rx_nfa_free(f);
    }
    /* `all` goes for the last match */
    rx_nfa *f;
    rx_vm *vm[2];
    CHECK(!rx_nfa_new((rx_str[]){{"ab|abcd", 7}}, 1, NULL, false, &f, NULL));
    rx_input in = rx_input_of("abcd", 4);
    in.anchored = true;
    rx_match m;
    CHECK(!rx_vm_new(f, RX_VM_PIKE, &(rx_vm_options){.all = true}, &vm[0]) && rx_vm_search(vm[0], &in, &m, NULL, 0) == RX_MATCH && m.end == 4);
    rx_vm_free(vm[0]); rx_nfa_free(f);
    CHECK(!rx_nfa_new((rx_str[]){{"ab(?:cd)?" "?", 10}}, 1, NULL, false, &f, NULL));
    for (int all = 0; all < 2; all++) {
        CHECK(!rx_vm_new(f, RX_VM_ONEPASS, &(rx_vm_options){.all = all}, &vm[0]) && rx_vm_search(vm[0], &in, &m, NULL, 0) == RX_MATCH && m.end == (all ? 4 : 2));
        rx_vm_free(vm[0]);
    }
    CHECK(rx_vm_new(f, RX_VM_ONEPASS, &(rx_vm_options){.limit = 100}, &vm[0]) == RX_E_NOT_ONEPASS);
    /* the backtracker takes texts as long as it is given memory for */
    char *hay = calloc(100001, 1);
    CHECK(!rx_vm_new(f, RX_VM_BACKTRACK, &(rx_vm_options){.limit = rx_backtrack_limit(f, 100000)}, &vm[0]) && rx_vm_max_len(vm[0]) >= 100000);
    in = rx_input_of(hay, 100000);
    CHECK(rx_vm_search(vm[0], &in, &m, NULL, 0) == RX_NOMATCH);
    CHECK(!rx_vm_new(f, RX_VM_BACKTRACK, NULL, &vm[1]) && rx_vm_search(vm[1], &in, &m, NULL, 0) == RX_GAVE_UP && m.pattern == RX_WHY_TOO_LONG);
    free(hay);
    rx_vm_free(vm[0]); rx_vm_free(vm[1]); rx_nfa_free(f);

    /* which patterns match, by every engine that can say */
    rx_str set[] = {{"foo", 3}, {"\\d+", 3}, {"o$", 2}, {"x*", 2}};
    rx_table *t = NULL;
    uint8_t hit[3][4];
    size_t n[3];
    CHECK(!rx_nfa_new(set, 4, NULL, false, &f, NULL) && !rx_table_new(f, &(rx_table_options){.flags = RX_T_ALL}, &t) && !rx_vm_new(f, RX_VM_PIKE, &(rx_vm_options){.all = true}, &vm[0]));
    rx_hybrid *h = rx_hybrid_new(f, &(rx_hybrid_options){.all = true});
    in = rx_input_of("a foo", 5);
    CHECK(rx_table_which(t, &in, hit[0], &n[0]) == RX_MATCH && rx_hybrid_which(h, &in, hit[1], &n[1]) == RX_MATCH && rx_vm_which(vm[0], &in, hit[2], &n[2]) == RX_MATCH);
    for (int k = 0; k < 3; k++) CHECK(n[k] == 3 && hit[k][0] && !hit[k][1] && hit[k][2] && hit[k][3]);
    rx_vm_free(vm[0]); rx_hybrid_free(h); rx_table_free(t); rx_nfa_free(f);

    /* fewer groups; bytes kept apart; empty matches anywhere */
    size_t states[3], classes;
    for (int c = 0; c < 3; c++) {
        CHECK(!rx_nfa_new(&(rx_str){"(a)(b)", 6}, 1, &(rx_options){.captures = (rx_caps)c, .flags = RX_NO_CLASSES}, false, &f, NULL));
        states[c] = rx_nfa_state_count(f);
        rx_nfa_classes(f, &classes);
        CHECK(classes == 256 && rx_nfa_group_count(f, 0) == (c == 0 ? 3u : c == 1 ? 1u : 0u));
        CHECK(!rx_table_new(f, NULL, &t));
        in = rx_input_of("xab", 3);
        rx_half e;
        CHECK(rx_table_find_end(t, &in, &e) == RX_MATCH && e.at == 3 && rx_table_describe(t).classes == 256 && rx_table_describe(t).stride == 512);
        rx_table_free(t); rx_nfa_free(f);
    }
    CHECK(states[0] == states[1] + 4 && states[1] == states[2] + 2);
    for (int k = 0; k < 2; k++) {
        rx_regex *re;
        CHECK(!rx_compile("", 0, &(rx_options){.flags = k ? RX_EMPTY_ANYWHERE : 0}, &re, NULL));
        rx_cache *c = rx_cache_new(re);
        rx_iter it = rx_iter_of("\xE2\x98\x83", 3);
        int count = 0;
        while (rx_next(re, c, &it, &m)) count++;
        CHECK(count == (k ? 4 : 2));
        rx_cache_free(c); rx_free(re);
        CHECK(!rx_compile("(a)(b)", 6, &(rx_options){.captures = k ? RX_CAPS_NONE : RX_CAPS_IMPLICIT}, &re, NULL) && rx_group_count(re, 0) == 1 && rx_static_group_count(re) == 1);
        c = rx_cache_new(re);
        in = rx_input_of("xab", 3);
        rx_span g[2];
        CHECK(rx_captures(re, c, &in, &m, g, 2) && m.start == 1 && m.end == 3 && g[0].start == 1 && g[1].start == RX_NONE);
        rx_cache_free(c); rx_free(re);
    }
}

static void many_tests(void)
{
    rx_syntax *s;
    rx_error e;
    size_t n;
    rx_str p[] = {{"a(?<n>b)", 8}, {"", 0}, {"[c-e]+", 6}};
    CHECK(!rx_syntax_parse_many(p, 3, NULL, &s, &e));
    const rx_hir *const *h = rx_syntax_hirs(s, &n);
    CHECK(n == 3 && h[0] == rx_syntax_hir(s) && h[0]->kind == RX_H_CAT && h[1]->kind == RX_H_EMPTY && h[2]->kind == RX_H_REP);
    rx_nfa *f;
    CHECK(!rx_nfa_from_hir(h, n, NULL, false, &f, NULL) && rx_nfa_pattern_count(f) == 3 && rx_nfa_group_index(f, 0, "n", 1) == 1);
    rx_nfa_free(f);
    rx_syntax_free(s);
    p[2] = (rx_str){"x(", 2};
    CHECK(rx_syntax_parse_many(p, 3, NULL, &s, &e) == RX_E_GROUP_UNCLOSED && !s && e.pattern == 2 && e.start == 1);
    CHECK(!rx_syntax_parse_many(NULL, 0, NULL, &s, &e) && !rx_syntax_hir(s) && rx_syntax_hirs(s, &n) && !n);
    rx_syntax_free(s);
    const uint32_t both = 1u << RX_L_START_LF | 1u << RX_L_WORD_A;
    CHECK(rx_looks_match(both, '\n', "x\na", 3, 2) && !rx_looks_match(both, '\n', "x\n.", 3, 2) && !rx_looks_match(both, 'y', "x\na", 3, 2) && rx_looks_match(0, '\n', "", 0, 0));
}

static void builder_tests(void)
{
    /* the example of upstream's: two patterns with a named group, and an unanchored prefix; [a-z]+ and \d+ */
    rx_builder *b = rx_builder_new(NULL);
    uint32_t start[2], any = rx_builder_range(b, 0, 255, RX_INF), prefix = rx_builder_union_reverse(b, (uint32_t[]){any}, 1);
    rx_builder_patch(b, any, prefix);
    for (uint32_t p = 0; p < 2; p++) {
        CHECK(rx_builder_start_pattern(b) == p);
        uint32_t s0 = rx_builder_capture(b, 0, false, NULL, RX_INF), s1 = rx_builder_capture(b, 1, false, "foo", RX_INF);
        uint32_t r = p ? rx_builder_sparse(b, &(rx_trans){0, '0', '9'}, 1) : rx_builder_range(b, 'a', 'z', RX_INF);
        uint32_t loop = rx_builder_union(b, NULL, 0);
        if (p) r = rx_builder_range(b, '0', '9', loop); else rx_builder_patch(b, r, loop);
        uint32_t e1 = rx_builder_capture(b, 1, true, "foo", RX_INF), e0 = rx_builder_capture(b, 0, true, NULL, rx_builder_match(b));
        rx_builder_patch(b, s0, s1);
        rx_builder_patch(b, s1, r);
        rx_builder_patch(b, loop, r);
        rx_builder_patch(b, loop, e1);
        rx_builder_patch(b, e1, e0);
        rx_builder_finish_pattern(b, start[p] = s0);
    }
    uint32_t top = rx_builder_union(b, start, 2);
    rx_builder_patch(b, prefix, top);
    CHECK(rx_builder_memory(b) > 200);
    rx_nfa *f, *bad_nfa;
    for (int round = 0; round < 2; round++) {           /* a builder can be used again */
        CHECK(!rx_builder_build(b, top, prefix, &f));
        rx_vm *vm;
        CHECK(!rx_vm_new(f, RX_VM_PIKE, NULL, &vm));
        rx_iter it = rx_iter_of("..ab 12c", 8);
        rx_match m;
        rx_span g[2];
        static const rx_match want[] = {{2, 4, 0}, {5, 7, 1}, {7, 8, 0}};
        for (int i = 0; i < 3; i++) CHECK(rx_vm_next(vm, &it, &m, g, 2) == RX_MATCH && !memcmp(&m.start, &want[i].start, 16) && m.pattern == want[i].pattern && g[1].start == m.start && g[1].end == m.end);
        CHECK(rx_vm_next(vm, &it, &m, g, 2) == RX_NOMATCH);
        CHECK(rx_nfa_group_index(f, 1, "foo", 3) == 1 && rx_nfa_group_index(f, 1, "fo", 2) == RX_NONE && rx_nfa_group_index(f, 2, "foo", 3) == RX_NONE);
        CHECK(rx_nfa_group_name(f, 0, 1).len == 3 && !rx_nfa_group_name(f, 0, 0).ptr && !rx_nfa_group_name(f, 9, 1).ptr);
        CHECK(rx_nfa_slot(f, 0, 0) == 0 && rx_nfa_slot(f, 1, 0) == 2 && rx_nfa_slot(f, 0, 1) == 4 && rx_nfa_slot(f, 1, 1) == 6 && rx_nfa_slot(f, 1, 2) == RX_NONE);
        CHECK(rx_nfa_describe(f).slots == 8 && rx_nfa_describe(f).memory > 0 && rx_nfa_describe(f).line_terminator == '\n');
        rx_vm_free(vm);
        rx_nfa_free(f);
    }
    /* misuse */
#define BAD(want, ...) do { rx_builder_clear(b); rx_builder_empty(b, RX_INF); __VA_ARGS__; CHECK(rx_builder_build(b, 0, 0, &bad_nfa) == (want) && !bad_nfa); } while (0)
    BAD(RX_E_BAD_NFA, rx_builder_match(b));
    BAD(RX_E_BAD_NFA, rx_builder_capture(b, 0, false, NULL, 0));
    BAD(RX_E_BAD_NFA, rx_builder_start_pattern(b));
    BAD(RX_E_BAD_NFA, rx_builder_start_pattern(b); rx_builder_start_pattern(b));
    BAD(RX_E_BAD_NFA, rx_builder_finish_pattern(b, 0));
    BAD(RX_E_BAD_NFA, rx_builder_range(b, 2, 1, 0));
    BAD(RX_E_BAD_NFA, rx_builder_range(b, 1, 1, 99));
    BAD(RX_E_BAD_NFA, rx_builder_union(b, (uint32_t[]){99, 0}, 2));
    BAD(RX_E_BAD_NFA, rx_builder_look(b, RX_L_COUNT, 0));
    BAD(RX_E_BAD_NFA, rx_builder_patch(b, 99, 0));
    BAD(RX_E_BAD_NFA, rx_builder_patch(b, rx_builder_sparse(b, &(rx_trans){0, 1, 2}, 1), 0));
    BAD(RX_E_BAD_NFA, rx_builder_sparse(b, ((rx_trans[]){{0, 1, 5}, {0, 5, 6}}), 2));
    BAD(RX_E_BAD_NFA, rx_builder_sparse(b, ((rx_trans[]){{0, 5, 6}, {0, 1, 2}}), 2));
    BAD(RX_E_BAD_NFA, rx_builder_start_pattern(b); rx_builder_finish_pattern(b, 99));
    BAD(RX_E_BAD_NFA, rx_builder_start_pattern(b); rx_builder_capture(b, 0, false, "x", 0); rx_builder_finish_pattern(b, 0));
    BAD(RX_E_BAD_NFA, rx_builder_start_pattern(b); rx_builder_capture(b, 1, false, NULL, 0); rx_builder_finish_pattern(b, 0));      /* no group 0 */
    BAD(RX_E_BAD_NFA, rx_builder_start_pattern(b); rx_builder_capture(b, 0, false, NULL, 0); rx_builder_capture(b, 1, false, "x", 0); rx_builder_capture(b, 2, false, "x", 0); rx_builder_finish_pattern(b, 0));
    BAD(RX_E_BAD_NFA, rx_builder_start_pattern(b); rx_builder_capture(b, 0, false, NULL, 0); rx_builder_capture(b, 1, false, "x", 0); rx_builder_capture(b, 1, true, "y", 0); rx_builder_finish_pattern(b, 0));
#undef BAD
    rx_builder_clear(b);
    CHECK(rx_builder_build(b, 0, 0, &bad_nfa) == RX_E_BAD_NFA && !bad_nfa);         /* there is no state 0 */
    rx_builder_free(b);
    b = rx_builder_new(&(rx_builder_options){.size_limit = 1000});
    for (int i = 0; i < 1000; i++) rx_builder_empty(b, 0);
    CHECK(rx_builder_empty(b, 0) == RX_INF && rx_builder_build(b, 0, 0, &bad_nfa) == RX_E_TOO_BIG);
    rx_builder_free(b);

    /* rings, dangling ends, and no captures at all */
    b = rx_builder_new(&(rx_builder_options){.utf8 = true});
    uint32_t e0 = rx_builder_empty(b, 1), e1 = rx_builder_empty(b, 2), e2 = rx_builder_union(b, &e0, 1), self = rx_builder_empty(b, 3);
    uint32_t in_ring = rx_builder_empty(b, e1), open = rx_builder_range(b, 'x', 'x', RX_INF), noalts = rx_builder_union(b, NULL, 0);
    CHECK(e2 == 2 && self == 3);
    rx_builder_start_pattern(b);
    uint32_t match = rx_builder_match(b);
    uint32_t alts[] = {in_ring, self, open, noalts, rx_builder_range(b, 'x', 'x', match), match}, u = rx_builder_union(b, alts, 6);
    rx_builder_finish_pattern(b, u);
    CHECK(!rx_builder_build(b, u, u, &f));
    rx_nfa_info d = rx_nfa_describe(f);
    CHECK(d.has_empty && !d.has_captures && d.always_anchored && d.utf8 && !d.reverse && rx_nfa_group_count(f, 0) == 0);
    rx_input in = rx_input_of("xx", 2);
    rx_match m;
    rx_half h;
    rx_vm *vm;
    rx_hybrid *y = rx_hybrid_new(f, NULL);
    CHECK(rx_hybrid_find_end(y, &in, &h) == RX_MATCH && h.at == 1);
    CHECK(!rx_vm_new(f, RX_VM_PIKE, NULL, &vm) && rx_vm_search(vm, &in, &m, NULL, 0) == RX_MATCH && m.end == 1 && m.start == RX_NONE);
    rx_vm_free(vm); rx_hybrid_free(y); rx_nfa_free(f); rx_builder_free(b);

    /* an NFA that is anchored only by how it was built, not by \A: a prefilter must not skip ahead */
    b = rx_builder_new(NULL);
    rx_builder_start_pattern(b);
    uint32_t s = rx_builder_capture(b, 0, true, NULL, rx_builder_match(b));
    for (int i = 2; i >= 0; i--) s = rx_builder_range(b, (uint8_t)"foo"[i], (uint8_t)"foo"[i], s);
    s = rx_builder_capture(b, 0, false, NULL, s);
    rx_builder_finish_pattern(b, s);
    CHECK(!rx_builder_build(b, s, s, &f));
    rx_builder_free(b);
    rx_prefilter *pf = rx_prefilter_new(&(rx_str){"foo", 3}, 1);
    rx_table *t;
    CHECK(!rx_table_new(f, &(rx_table_options){.prefilter = pf}, &t));
    y = rx_hybrid_new(f, &(rx_hybrid_options){.prefilter = pf});
    for (int k = 0; k < 2; k++) {
        const int want = k ? RX_MATCH : RX_NOMATCH;
        in = k ? rx_input_of("foofoo", 6) : rx_input_of("xfoo", 4);
        CHECK(rx_table_find_end(t, &in, &h) == want && rx_hybrid_find_end(y, &in, &h) == want);
        for (int e = 0; e < 3; e++) {
            CHECK(!rx_vm_new(f, (rx_vm_kind)e, &(rx_vm_options){.prefilter = pf}, &vm) && rx_vm_search(vm, &in, &m, NULL, 0) == want);
            rx_vm_free(vm);
        }
    }
    rx_hybrid_free(y); rx_table_free(t); rx_prefilter_free(pf); rx_nfa_free(f);

    /* without captures, iterating still ends */
    CHECK(!rx_nfa_new(&(rx_str){"a*", 2}, 1, &(rx_options){.captures = RX_CAPS_NONE}, false, &f, NULL) && !rx_vm_new(f, RX_VM_PIKE, NULL, &vm));
    rx_iter it = rx_iter_of("baac", 4);
    size_t ends[8], n = 0;
    while (n < 8 && rx_vm_next(vm, &it, &m, NULL, 0) == RX_MATCH) ends[n++] = m.end;
    CHECK(n == 3 && ends[0] == 0 && ends[1] == 3 && ends[2] == 4);
    rx_vm_free(vm); rx_nfa_free(f);

    /* upstream's examples for has_empty and the assertions of a prefix */
    static const struct { const char *p; bool empty; uint32_t prefix; } props[] = {
        {"", true, 0}, {"a+", false, 0}, {"a*", true, 0}, {"(a+)*", true, 0}, {"\\b+", true, 1u << RX_L_WORD_U}, {"foo|(bar)?|quux", true, 0},
        {"[a&&b]", false, 0}, {"[a&&b]*", true, 0}, {"[a&&b]+", false, 0}, {"^ab$", false, 1u << RX_L_START}, {"a|$b|(?m:^)c", false, 1u << RX_L_END | 1u << RX_L_START_LF}};
    for (size_t i = 0; i < sizeof props / sizeof *props; i++) {
        CHECK(!rx_nfa_new(&(rx_str){props[i].p, strlen(props[i].p)}, 1, NULL, false, &f, NULL));
        d = rx_nfa_describe(f);
        CHECK(d.has_empty == props[i].empty && d.looks_prefix_any == props[i].prefix && d.always_anchored == (props[i].p[0] == '^'));
        rx_nfa_free(f);
    }
    /* classes and single steps */
    CHECK(!rx_nfa_new(&(rx_str){"(?-u)[b-dx]", 11}, 1, &(rx_options){.flags = RX_BYTES}, false, &f, NULL));
    size_t classes, total = 0;
    uint8_t of[256];
    const uint8_t *cls = rx_nfa_classes(f, &classes);
    for (size_t c = 0; c < classes; c++) total += rx_class_members(cls, c, of);
    CHECK(total == 256 && rx_class_members(cls, cls['c'], of) == 3 && of[0] == 'b' && of[2] == 'd');
    for (uint32_t id = 0; id < rx_nfa_state_count(f); id++)
        if (rx_nfa_state_at(f, id).kind == RX_N_SPARSE)
            CHECK(rx_nfa_next(f, id, 'x') != RX_INF && rx_nfa_next(f, id, 'd') == rx_nfa_next(f, id, 'x') && rx_nfa_next(f, id, 'e') == RX_INF && rx_nfa_next(f, id, 'a') == RX_INF);
    rx_nfa_free(f);
}

static void other_tests(void)
{
    /* sets, by DFA and by Pike VM: an empty match inside a character is none, from wherever we start */
    for (int k = 0; k < 2; k++) {
        rx_str set[] = {{"x*", 2}};
        uint8_t hit[1];
        rx_regex *re;
        CHECK(!rx_compile_set(set, 1, &(rx_options){.flags = RX_MATCH_ALL | (k ? RX_PIKE_ONLY : 0)}, &re, NULL));
        rx_cache *c = rx_cache_new(re);
        rx_input mid = rx_input_of("\xC3\xA9", 2);
        mid.start = mid.end = 1;
        CHECK(rx_which(re, c, &mid, hit) == 0 && !hit[0]);
        mid.end = 2;
        CHECK(rx_which(re, c, &mid, hit) == 1 && hit[0]);
        rx_cache_free(c);
        rx_free(re);
    }

    rx_nfa *nfa;
    rx_vm *vm;
    CHECK(!rx_nfa_new(&(rx_str){"(\\w+) (\\w+)", 11}, 1, NULL, false, &nfa, NULL));
    CHECK(!rx_vm_new(nfa, RX_VM_ONEPASS, NULL, &vm));
    rx_input in = rx_input_of("hello world!", 12);
    rx_match m;
    rx_span g[3];
    CHECK(rx_vm_search(vm, &in, &m, g, 3) == RX_UNSUPPORTED);
    in.anchored = true;
    CHECK(rx_vm_search(vm, &in, &m, g, 3) == RX_MATCH && m.end == 11 && g[1].end == 5 && g[2].start == 6 && g[2].end == 11);
    rx_vm_free(vm);
    CHECK(!rx_vm_new(nfa, RX_VM_BACKTRACK, NULL, &vm) && rx_vm_max_len(vm) > 100);
    size_t big = rx_vm_max_len(vm) + 1;
    char *hay = calloc(big, 1);
    in = rx_input_of(hay, big);
    CHECK(rx_vm_search(vm, &in, &m, NULL, 0) == RX_GAVE_UP);
    in.end--;
    CHECK(rx_vm_search(vm, &in, &m, NULL, 0) == RX_NOMATCH);
    free(hay);
    rx_vm_free(vm);
    size_t kinds[8] = {0};
    for (uint32_t i = 0; i < rx_nfa_state_count(nfa); i++) kinds[rx_nfa_state_at(nfa, i).kind]++;
    CHECK(kinds[RX_N_CAP] == 6 && kinds[RX_N_MATCH] == 1 && rx_nfa_group_count(nfa, 0) == 3 && rx_nfa_looks(nfa) == 0);
    rx_nfa_free(nfa);
    CHECK(!rx_nfa_new(&(rx_str){"a*a", 3}, 1, NULL, false, &nfa, NULL) && rx_vm_new(nfa, RX_VM_ONEPASS, NULL, &vm) == RX_E_NOT_ONEPASS);
    rx_nfa_free(nfa);

    rx_hybrid *h;
    CHECK(!rx_nfa_new(&(rx_str){"[01]*1[01]{12}$", 15}, 1, NULL, false, &nfa, NULL));
    h = rx_hybrid_new(nfa, &(rx_hybrid_options){.cache = 4096, .min_clears = UINT32_MAX});
    char bits[5000];
    for (size_t i = 0; i < sizeof bits; i++) bits[i] = rnd(2) ? '1' : '0';
    bits[sizeof bits - 13] = '1';
    in = rx_input_of(bits, sizeof bits);
    rx_half e;
    CHECK(rx_hybrid_find_end(h, &in, &e) == RX_MATCH && e.at == sizeof bits && rx_hybrid_clear_count(h) > 3);
    rx_hybrid_reset(h);
    CHECK(rx_hybrid_clear_count(h) == 0);
    rx_hybrid_free(h);
    h = rx_hybrid_new(nfa, &(rx_hybrid_options){.cache = 4096, .min_clears = 1, .min_bytes_per_state = 1000});
    CHECK(rx_hybrid_find_end(h, &in, &e) == RX_GAVE_UP && e.pattern == RX_WHY_CACHE && e.at > 0 && e.at < sizeof bits);
    rx_hybrid_free(h);
    rx_nfa_free(nfa);

    prefilter_tests();
}

/* Where running the Rust crates side by side (tests/rust) once showed a difference. */
static void hir_is(int line, const char *p, uint32_t flags, const char *want)
{
    rx_syntax *s;
    rx_buf b = {0};
    run++;
    if (rx_syntax_parse(p, strlen(p), &(rx_options){.flags = flags}, &s, NULL)) { bad++; printf("FAIL automata.c:%d: %s does not parse\n", line, p); return; }
    if (!rx_hir_print(rx_syntax_hir(s), &b) || b.len != strlen(want) || memcmp(b.ptr, want, b.len)) { bad++; printf("FAIL automata.c:%d: %s is %.*s\n", line, p, (int)b.len, b.ptr); }
    free(b.ptr);
    rx_syntax_free(s);
}
static void error_is(int line, const char *p, rx_status code, size_t start, size_t end)
{
    rx_syntax *s;
    rx_error e;
    run++;
    if (rx_syntax_parse(p, strlen(p), NULL, &s, &e) != code || e.start != start || e.end != end) { bad++; printf("FAIL automata.c:%d: %s: %s at %u..%u\n", line, p, rx_strerror(e.code), (unsigned)e.start, (unsigned)e.end); }
    rx_syntax_free(s);
}
static void rust_tests(void)
{
    AST("a{8,8}"); AST("a{8}"); AST("a{0,0}?");
    error_is(__LINE__, "a[^b", RX_E_CLASS_UNCLOSED, 1, 3); error_is(__LINE__, "a[b", RX_E_CLASS_UNCLOSED, 1, 2); error_is(__LINE__, "[-b", RX_E_CLASS_UNCLOSED, 0, 2);
    error_is(__LINE__, "a{ ,2}", RX_E_REP_COUNT_EMPTY, 3, 3); error_is(__LINE__, "a{2, x}", RX_E_REP_COUNT_EMPTY, 5, 5);
    error_is(__LINE__, "\\p{alpha=Yes}", RX_E_PROPERTY_VALUE_NOT_FOUND, 0, 13); error_is(__LINE__, "\\p{unknown}", RX_E_PROPERTY_VALUE_NOT_FOUND, 0, 11);
    error_is(__LINE__, "\\p{cs}", RX_E_PROPERTY_VALUE_NOT_FOUND, 0, 6); error_is(__LINE__, "\\p{nope=Yes}", RX_E_PROPERTY_NOT_FOUND, 0, 12);
    /* a common prefix is taken out, but never a repetition */
    hir_is(__LINE__, "[ab]c|[ab]d", 0, "(?:[ab][cd])"); hir_is(__LINE__, "a|[b-d]", 0, "(?:a|[b-d])");
    rx_syntax *s;
    CHECK(!rx_syntax_parse("[ab]*c|[ab]*d", 13, NULL, &s, NULL) && rx_syntax_hir(s)->kind == RX_H_ALT); rx_syntax_free(s);
    CHECK(!rx_syntax_parse("^a*|^b", 6, NULL, &s, NULL) && rx_syntax_hir(s)->kind == RX_H_CAT); rx_syntax_free(s);
    CHECK(!rx_syntax_parse("ab[^\\s\\S]", 9, NULL, &s, NULL) && rx_syntax_hir(s)->minlen == RX_INF && rx_syntax_hir(s)->maxlen == RX_INF); rx_syntax_free(s);
    CHECK(!rx_syntax_parse("[^\\s\\S]*", 8, NULL, &s, NULL) && rx_syntax_hir(s)->minlen == 0); rx_syntax_free(s);
    /* literals become a trie: one-pass, and with the order of preference kept */
    static const struct { const char *p, *hay; size_t end; bool onepass; } lits[] = {
        {"xa1|xb2", "xb2", 3, true}, {"a|ab|abc", "abc", 1, true}, {"ab|a|abc", "abc", 2, false}, {"abc|a|ab", "abd", 1, false}, {"abc|ab|a", "abd", 2, true},
        {"ab|ac|a|ad|ab", "ad", 1, false}, {"foo|foo", "foo", 3, true}};
    for (size_t i = 0; i < sizeof lits / sizeof *lits; i++) {
        rx_str p = {lits[i].p, strlen(lits[i].p)};
        rx_input in = rx_input_of(lits[i].hay, strlen(lits[i].hay));
        in.anchored = true;
        rx_nfa *n = NULL;
        CHECK(!rx_nfa_new(&p, 1, NULL, false, &n, NULL));
        for (int k = 0; k < 3; k++) {
            rx_vm *vm = NULL;
            rx_match m = {0};
            rx_status e = rx_vm_new(n, (rx_vm_kind[]){RX_VM_PIKE, RX_VM_BACKTRACK, RX_VM_ONEPASS}[k], NULL, &vm);
            CHECK(!e == (k < 2 || lits[i].onepass));
            CHECK(!vm || (rx_vm_search(vm, &in, &m, NULL, 0) == RX_MATCH && m.end == lits[i].end));
            rx_vm_free(vm);
        }
        rx_nfa_free(n);
    }
    /* what upstream gets wrong: a letter that ends lines, and staying at the start in a search for a set */
    for (int k = 0; k < 3; k++) {
        rx_options o = {.flags = (uint32_t[]){0, RX_FULL_DFA, RX_PIKE_ONLY}[k], .line_terminator = 'a', .has_line_terminator = true};
        rx_regex *re = NULL;
        CHECK(!rx_compile("\\b{start}", 9, &o, &re, NULL));
        rx_cache *c = rx_cache_new(re);
        rx_iter it = rx_iter_of("aB", 2);
        rx_match m;
        CHECK(rx_next(re, c, &it, &m) && m.start == 0 && !rx_next(re, c, &it, &m));
        rx_cache_free(c); rx_free(re);
        rx_str set[2] = {{"ac?x", 4}, {"b", 1}};
        o = (rx_options){.flags = o.flags | RX_MATCH_ALL};
        CHECK(!rx_compile_set(set, 2, &o, &re, NULL));
        c = rx_cache_new(re);
        rx_input in = rx_input_of("ab", 2);
        in.anchored = true;
        uint8_t which[2] = {9, 9};
        CHECK(rx_which(re, c, &in, which) == 0 && !which[0] && !which[1]);
        rx_cache_free(c); rx_free(re);
    }
}

int main(int argc, char **argv)
{
    /* automata [name of suite tests], or #0 to #3 for one part of all, to run them side by side */
    const int part = argc > 1 && argv[1][0] == '#' ? argv[1][1] - '0' : -1;
    if (part < 2) suite(argc > 1 && part < 0 ? argv[1] : NULL, part);
    int in_suite = run;
    if (part < 0 || part == 2) damage_tests();
    if (part < 0 || part == 3) {
        literal_tests();
        syntax_tests();
        syntax_more_tests();
        unicode_tests();
        table_tests();
        table_feature_tests();
        engine_option_tests();
        builder_tests();
        many_tests();
        other_tests();
        rust_tests();
    }
    printf("automata: %d suite checks (%d gave up, %d tables too big), %d others, %d failed\n", in_suite, gave_up, unfit, run - in_suite, bad);
#ifdef RX_GUARD
    if (guard_live()) { printf("%ld allocations not freed\n", guard_live()); return 1; }
#endif
    return bad != 0;
}
