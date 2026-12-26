/* Differential fuzzing: random patterns and haystacks, every engine configuration against the plain
 * Pike VM. Haystacks sit at the end of an exact-size allocation... which malloc rounds up, so also
 * run it from a -Sanitize build. Usage: fuzz [iterations] [seed] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rx_int.h"
#include "rx_automata.h"

static uint64_t rng;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng >> 32) % n; }

static char pat[4096];
static size_t plen;
static void emit(const char *s) { size_t n = strlen(s); if (plen + n < sizeof pat - 1) { memcpy(pat + plen, s, n); plen += n; } }

static void gen(int depth)
{
    static const char *const atoms[] = {
        "a", "b", "c", "ab", "ba", "abc", ".", "[ab]", "[^a]", "\\w", "\\W", "\\d", "\\s", "[a-c]", "\xC3\xA9", "[\xC3\xA9-\xE2\x98\x83]",
        "\\n", "\xE2\x98\x83", "(?i:B)", "[^\\w]", "_", " ", "\\pL", "(?i:k)", "(?-u:\\w)", "[[:punct:]]", "[\\w&&[^b]]" };
    static const char *const looks[] = {
        "^", "$", "\\b", "\\B", "(?m:^)", "(?m:$)", "\\A", "\\z", "(?-u:\\b)", "\\b{start}", "\\b{end}", "\\b{start-half}", "\\b{end-half}",
        "(?Rm:^)", "(?Rm:$)", "\\r", "(?-u:\\b{start})", "(?-u:\\b{end-half})" };
    static const char *const reps[] = {"*", "+", "?", "*?", "+?", "??", "{2}", "{1,3}", "{0,2}?", "{2,}", "{0}"};
    static const char *const inner[] = {"@", "ab@", "@|1_", "Qc", "bab", "(b@)", "(?:a-)+", "@@"};
    if (depth == 5 && !rnd(3)) {                /* for the strategies: literals in between or at the end */
        gen(1);
        emit("(?:"); emit(inner[rnd(sizeof inner / sizeof *inner)]); emit(")");
        if (rnd(2)) gen(2);
        if (!rnd(5)) emit("$");
        return;
    }
    uint32_t k = rnd(depth > 0 ? 12 : 5);
    if (k < 4) emit(atoms[rnd(sizeof atoms / sizeof *atoms)]);
    else if (k == 4) emit(looks[rnd(sizeof looks / sizeof *looks)]);
    else if (k < 8) { gen(depth - 1); gen(depth - 1); }
    else if (k < 10) { emit(rnd(2) ? "(" : "(?:"); gen(depth - 1); emit(")"); emit(reps[rnd(sizeof reps / sizeof *reps)]); }
    else {
        emit(rnd(2) ? "(" : "(?:");
        gen(depth - 1);
        emit("|");
        if (rnd(6)) gen(depth - 1);
        if (!rnd(3)) { emit("|"); gen(depth - 1); }
        emit(")");
    }
}

static size_t gen_hay(char *h, bool invalid)
{
    static const char *const bits[] = {"a", "b", "c", "a", "b", "ab", " ", "_", "\n", "\r", "\r\n", "1", "B", "k", "K",
                                       "\xC3\xA9", "\xE2\x98\x83", "\xE2\x84\xAA", "\xF0\x9F\x98\x80", "-", "@", "b@", "Qc", "ab@", "1_"};
    size_t n = 0;
    for (uint32_t i = rnd(24); i-- > 0;) {
        if (invalid && !rnd(6)) { h[n++] = (char)(0x80 + rnd(128)); continue; }
        const char *b = bits[rnd(sizeof bits / sizeof *bits)];
        memcpy(h + n, b, strlen(b));
        n += strlen(b);
    }
    return n;
}

static long bad, deep_searches, gave_up;
static void mismatch(const char *what, const rx_str *set, size_t npat, uint32_t flags, const char *hay, size_t len)
{
    bad++;
    printf("MISMATCH %s flags=%x\n  pattern: %.*s | %.*s\n  hay:", what, flags, (int)set[0].len, set[0].ptr, npat > 1 ? (int)set[1].len : 0, npat > 1 ? set[1].ptr : "");
    for (size_t q = 0; q < len; q++) printf(" %02X", (unsigned char)hay[q]);
    putchar('\n');
}

static bool splits(const char *h, size_t len, size_t at) { return at > 0 && at < len && (h[at] & 0xC0) == 0x80; }

/* The engines of rx_automata.h, and what rx_syntax.h says of the patterns, against the Pike VM. */
static void deep(const rx_str *set, size_t npat, uint32_t flags, const rx_regex *pike, rx_cache *cache)
{
    enum { NG = 24, HAYS = 6 };
    rx_options o = {.flags = flags, .size_limit = 200000};
    rx_nfa *f, *r;
    if (rx_nfa_new(set, npat, &o, false, &f, NULL)) return;
    if (rx_nfa_new(set, npat, &o, true, &r, NULL)) { rx_nfa_free(f); return; }
    rx_table_options tf = {.flags = RX_T_WORD_ASCII | (rnd(2) ? RX_T_MINIMIZE : 0) | (rnd(2) ? RX_T_START : 0), .size_limit = 1 << 20};
    rx_table_options tr = {.flags = RX_T_WORD_ASCII | RX_T_ALL | RX_T_ANCHORED | RX_T_PER_PATTERN | (rnd(2) ? RX_T_MINIMIZE : 0), .size_limit = 1 << 20};
    rx_table_options ta = {.flags = RX_T_WORD_ASCII | RX_T_ALL | (rnd(2) ? RX_T_MINIMIZE : 0), .size_limit = 1 << 20};
    rx_table *df = NULL, *dr = NULL, *da = NULL, *sf = NULL, *sr = NULL, *sa = NULL;
    bool tables = !rx_table_new(f, &tf, &df) && !rx_table_new(r, &tr, &dr) && !rx_table_new(f, &ta, &da)
               && !rx_table_to_sparse(df, &sf) && !rx_table_to_sparse(dr, &sr) && !rx_table_to_sparse(da, &sa);
    rx_hybrid *ha = rx_hybrid_new(f, &(rx_hybrid_options){.all = true, .cache = rnd(2) ? 0 : 512});
    rx_vm *vm[2] = {NULL, NULL};
    rx_vm_new(f, RX_VM_BACKTRACK, NULL, &vm[0]);
    rx_vm_new(f, RX_VM_ONEPASS, NULL, &vm[1]);
    rx_options all = {.flags = flags | RX_MATCH_ALL, .size_limit = 200000}, allp = {.flags = flags | RX_MATCH_ALL | RX_PIKE_ONLY, .size_limit = 200000};
    rx_regex *wd = NULL, *wp = NULL;
    rx_compile_set(set, npat, &all, &wd, NULL);
    rx_compile_set(set, npat, &allp, &wp, NULL);
    rx_cache *cd = wd ? rx_cache_new(wd) : NULL, *cp = wp ? rx_cache_new(wp) : NULL;

    /* printing: the AST gives back the text, the HIR something that means the same */
    rx_syntax *s = NULL, *s2 = NULL;
    rx_seq *lit[2] = {NULL, NULL};
    rx_regex *re2 = NULL;
    rx_cache *c2 = NULL;
    rx_buf b = {0}, b2 = {0};
    if (rx_syntax_parse_ast(set[0].ptr, set[0].len, &o, &s, NULL) || !rx_ast_print(rx_syntax_ast(s), &b) || b.len != set[0].len || (b.len && memcmp(b.ptr, set[0].ptr, b.len)))
        mismatch("AST print", set, npat, flags, b.ptr, b.len);
    rx_syntax_free(s);
    s = NULL;
    b.len = 0;
    if (!rx_syntax_parse(set[0].ptr, set[0].len, &o, &s, NULL) && npat == 1) {
        const rx_hir *h = rx_syntax_hir(s);
        rx_options plain = {.flags = RX_BYTES}, bytes = {.flags = flags & RX_BYTES, .size_limit = 200000};
        if (!rx_hir_print(h, &b) || rx_syntax_parse(b.ptr, b.len, &plain, &s2, NULL) || !rx_hir_print(rx_syntax_hir(s2), &b2)
            || b.len != b2.len || memcmp(b.ptr, b2.ptr, b.len)) mismatch("HIR print", set, npat, flags, b.ptr, b.len);
        else if (!rx_compile_hir((const rx_hir *[]){rx_syntax_hir(s2)}, 1, &bytes, &re2, NULL)) c2 = rx_cache_new(re2);
        for (int k = 0; k < 2; k++) if ((lit[k] = rx_seq_extract(h, &(rx_extract){.suffix = k})) && rnd(2)) rx_seq_optimize(lit[k], k);
    }

    for (int k = 0; k < HAYS && bad < 10; k++) {
        char tmp[256];
        size_t len = gen_hay(tmp, flags & RX_BYTES);
        char *hay = malloc(len ? len : 1);
        memcpy(hay, tmp, len);
        bool anchored = !rnd(3);
        rx_iter base = rx_iter_of(hay, len);
        base.in.anchored = anchored;
        rx_iter ip = base, id = base, is = base, iv[2] = {base, base}, i2 = base;
        bool up_d = tables, up_s = tables, up_v[2] = {vm[0] != NULL, vm[1] && anchored};
        for (bool live = true; live;) {
            rx_match m0 = {0}, m = {0};
            rx_span g0[NG], g[NG];
            live = rx_next_captures(pike, cache, &ip, &m0, g0, NG);
#define SAME(r) ((r) == live && (!live || (m.start == m0.start && m.end == m0.end && m.pattern == m0.pattern)))
            if (up_d) { int q = rx_table_next(df, dr, &id, &m); deep_searches++; if (q == RX_GAVE_UP) { up_d = false; gave_up++; } else if (!SAME(q)) { mismatch("dense", set, npat, flags, hay, len); break; } }
            if (up_s) { int q = rx_table_next(sf, sr, &is, &m); deep_searches++; if (q == RX_GAVE_UP) up_s = false; else if (!SAME(q)) { mismatch("sparse", set, npat, flags, hay, len); break; } }
            for (int v = 0; v < 2; v++) if (up_v[v]) {
                int q = rx_vm_next(vm[v], &iv[v], &m, g, NG);
                deep_searches++;
                if (!SAME(q) || (live && memcmp(g, g0, sizeof g))) { mismatch(v ? "one-pass" : "backtrack", set, npat, flags, hay, len); live = false; break; }
            }
            if (c2) { bool q = rx_next(re2, c2, &i2, &m); deep_searches++; if (!SAME(q)) { mismatch("printed HIR", set, npat, flags, hay, len); break; } }
            for (int q = 0; q < 2 && live && !anchored; q++) if (lit[q] && lit[q]->finite) {
                bool ok = false;
                for (size_t z = 0; z < lit[q]->n && !ok; z++) {
                    const rx_literal *l = &lit[q]->v[z];
                    ok = l->len <= m0.end - m0.start && !memcmp(q ? hay + m0.end - l->len : hay + m0.start, l->ptr, l->len);
                }
                if (!ok) { mismatch(q ? "suffix literals" : "prefix literals", set, npat, flags, hay, len); live = false; }
            }
        }
        /* overlapping: (end, pattern) is reported exactly if the reversed table finds a start for it */
        for (int v = 0; v < 3 && tables && !anchored; v++) {
            bool seen[2][257] = {{false}}, up = true;
            rx_overlap ov = {0};
            rx_half h;
            int q;
            while ((q = v < 2 ? rx_table_next_overlap(v ? sa : da, &base.in, &ov, &h) : rx_hybrid_next_overlap(ha, &base.in, &ov, &h)) == RX_MATCH) {
                if (seen[h.pattern][h.at]) { mismatch("overlapping match twice", set, npat, flags, hay, len); break; }
                seen[h.pattern][h.at] = true;
            }
            deep_searches++;
            if (q == RX_GAVE_UP) continue;
            for (uint32_t p = 0; p < npat && up; p++) for (size_t e = 0; e <= len && up; e++) {
                rx_input back = base.in;
                back.end = e; back.anchored = true; back.only_pattern = p + 1; back.earliest = true;
                int w = rx_table_find_start(dr, &back, &h);
                if (!(flags & RX_BYTES) && splits(hay, len, e)) w = RX_NOMATCH;
                if (w == RX_GAVE_UP) break;
                if ((w == RX_MATCH) != seen[p][e]) { mismatch(v == 2 ? "overlapping hybrid" : "overlapping", set, npat, flags, hay, len); up = false; }
            }
        }
        if (cd && cp) {
            uint8_t w1[2], w2[2];
            deep_searches++;
            if (rx_which(wd, cd, &base.in, w1) != rx_which(wp, cp, &base.in, w2) || memcmp(w1, w2, npat)) mismatch("which", set, npat, flags, hay, len);
        }
        free(hay);
    }
    free(b.ptr); free(b2.ptr);
    rx_seq_free(lit[0]); rx_seq_free(lit[1]);
    rx_syntax_free(s); rx_syntax_free(s2);
    rx_cache_free(c2); rx_free(re2); rx_cache_free(cd); rx_cache_free(cp); rx_free(wd); rx_free(wp);
    rx_vm_free(vm[0]); rx_vm_free(vm[1]); rx_hybrid_free(ha);
    rx_table_free(df); rx_table_free(dr); rx_table_free(da); rx_table_free(sf); rx_table_free(sr); rx_table_free(sa);
    rx_nfa_free(f); rx_nfa_free(r);
}

int main(int argc, char **argv)
{
    static const struct { const char *name; uint32_t flags; size_t cache; } cfgs[] = {
        {"pike", RX_PIKE_ONLY, 0}, {"default", 0, 0}, {"dfa", RX_NO_PREFILTER, 0}, {"tiny dfa", 0, 256}, {"pike+pf", RX_NO_DFA | RX_NO_BACKTRACK, 0},
        {"backtrack", RX_NO_DFA, 0}, {"dfa+backtrack", RX_NO_ONEPASS, 0}, {"dfa+pike", RX_NO_ONEPASS | RX_NO_BACKTRACK, 0}, {"full dfa", RX_FULL_DFA, 0}, {"full only", RX_NO_HYBRID, 0}};
    enum { NCFG = 10, NG = 24 };
    long iters = argc > 1 ? atol(argv[1]) : 20000, compiled = 0, searches = 0;
    rng = argc > 2 ? strtoull(argv[2], NULL, 10) * 0x9E3779B97F4A7C15u + 1 : 88172645463325252u;
    for (long it = 0; it < iters && bad < 10; it++) {
        bool bytes = rnd(2);
        uint32_t flags = (bytes ? RX_BYTES : 0) | (rnd(8) ? 0 : RX_ICASE) | (rnd(8) ? 0 : RX_SWAP_GREED) | (rnd(4) ? 0 : RX_MULTILINE);
        plen = 0;
        gen(5);
        rx_str set[2] = {{pat, plen}, {NULL, 0}};
        size_t npat = 1;
        if (!rnd(4)) { size_t first = plen; gen(3); set[0].len = first; set[1] = (rx_str){pat + first, plen - first}; npat = 2; }
        rx_regex *re[NCFG];
        rx_cache *ca[NCFG];
        int n = 0;
        for (; n < NCFG; n++) {
            rx_options o = {.flags = flags | cfgs[n].flags, .dfa_cache = cfgs[n].cache, .size_limit = 200000, .full_dfa_states = n >= 8 ? 300 : 0, .full_dfa_limit = 1 << 18};
            if (rx_compile_set(set, npat, &o, &re[n], NULL) != RX_OK) break;
            ca[n] = rx_cache_new(re[n]);
        }
        if (n == NCFG) {
            compiled++;
#if RX_BATCH
            rx_ahead_after = 1 + rnd(4);
#endif
            if (it % 4 == 0) deep(set, npat, flags, re[0], ca[0]);
            for (int k = 0; k < 8; k++) {
                char tmp[256];
                size_t len = gen_hay(tmp, bytes), start = rnd(3) ? 0 : rnd((uint32_t)len + 1), end = rnd(3) ? len : start + rnd((uint32_t)(len - start) + 1);
                if (!bytes) {                   /* utf8 mode is only defined on whole codepoints */
                    while (start < len && (tmp[start] & 0xC0) == 0x80) start++;
                    if (end < start) end = start;
                    while (end < len && (tmp[end] & 0xC0) == 0x80) end++;
                }
                char *hay = malloc(len ? len : 1);
                memcpy(hay, tmp, len);
                rx_iter its[NCFG], itf[NCFG];
                bool anchored = !rnd(5);
                for (int i = 0; i < NCFG; i++) {
                    its[i] = rx_iter_of(hay, len);
                    its[i].in.start = start; its[i].in.end = end; its[i].in.anchored = anchored;
                    itf[i] = its[i];
                }
                for (int i = 0; i < NCFG; i += NCFG - 1) {      /* many at once: the first and the last configuration */
                    rx_iter many = its[i], one = its[i];
                    const size_t cap = 1 + rnd(rnd(2) ? 8 : 100);
                    rx_match *const v = malloc(cap * sizeof *v), m = {0};
                    rx_span *const w = malloc(cap * NG * sizeof *w), g[NG];
                    for (size_t got = 1; got && bad < 10;) {
                        got = rx_next_batch(re[i], ca[i], &many, v, cap, w, NG);
                        searches++;
                        bool same = got <= cap;
                        for (size_t j = 0; same && j < (got ? got : 1); j++)
                            same = rx_next_captures(re[0], ca[0], &one, &m, g, NG) == (got > 0) && (!got || (v[j].start == m.start && v[j].end == m.end && v[j].pattern == m.pattern && !memcmp(g, w + j * NG, sizeof g)));
                        if (!same) { bad++; printf("MISMATCH %s flags=%x in a batch: %.*s | %.*s\n", cfgs[i].name, flags, (int)set[0].len, set[0].ptr, (int)set[1].len, npat > 1 ? set[1].ptr : ""); break; }
                    }
                    free(v); free(w);
                }
                for (int step = 0, live = 1; live && bad < 10; step++) {
                    rx_match m0 = {0}, m = {0}, f = {0};
                    rx_span g0[NG], g[NG];
                    bool r0 = rx_next_captures(re[0], ca[0], &its[0], &m0, g0, NG);
                    for (int i = 0; i < NCFG; i++) {
                        bool r = i ? rx_next_captures(re[i], ca[i], &its[i], &m, g, NG) : r0, rf = rx_next(re[i], ca[i], &itf[i], &f);
                        searches += 2;
                        if (!i) { m = m0; memcpy(g, g0, sizeof g); }
                        bool same = r == r0 && rf == r0 && (!r0 || (!memcmp(&m, &m0, sizeof m.start * 2) && m.pattern == m0.pattern
                                    && !memcmp(g, g0, sizeof g) && f.start == m0.start && f.end == m0.end && f.pattern == m0.pattern));
                        if (same && !step && !start && end == len && !anchored) same = rx_is_match(re[i], ca[i], hay, len) == r0;
                        if (!same) {
                            bad++;
                            printf("MISMATCH %s flags=%x step %d [%zu,%zu)%s\n  pattern: %.*s | %.*s\n  hay:", cfgs[i].name, flags, step, start, end, anchored ? " anchored" : "",
                                   (int)set[0].len, set[0].ptr, (int)set[1].len, npat > 1 ? set[1].ptr : "");
                            for (size_t q = 0; q < len; q++) printf(" %02X", (unsigned char)hay[q]);
                            printf("\n  pike %d %zu..%zu, got %d %zu..%zu, find %d %zu..%zu\n", r0, m0.start, m0.end, r, m.start, m.end, rf, f.start, f.end);
                            break;
                        }
                    }
                    live = r0;
                }
                free(hay);
            }
        }
        while (n-- > 0) { rx_cache_free(ca[n]); rx_free(re[n]); }
    }
    printf("fuzz: %ld patterns (%ld compiled), %ld searches, %ld on automata (%ld gave up), %ld mismatches\n", iters, compiled, searches, deep_searches, gave_up, bad);
    return bad != 0;
}
