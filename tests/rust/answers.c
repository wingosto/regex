/* Answers every case of a file made by cases.py; src/bin/answers.rs does the same with the Rust crates.
 * Usage: answers cases.txt | answers --text prefix (writes the texts of bench.c) */
#include <stdarg.h>
#define main bench_main
#include "../bench.c"
#undef main
#include "rx_automata.h"

static uint8_t *unhex(const char *s, size_t n, size_t *len)
{
    if (n == 1) n = 0;                          /* "-" */
    uint8_t *b = malloc(n / 2 + 1);
    for (size_t i = 0; i < n / 2; i++) { char t[3] = {s[2 * i], s[2 * i + 1], 0}; b[i] = (uint8_t)strtoul(t, NULL, 16); }
    *len = n / 2;
    return b;
}
static void hex(const void *p, size_t n) { for (size_t i = 0; i < n; i++) printf("%02x", ((const uint8_t *)p)[i]); }
static long id;
static void tag(const char *t, int k) { if (k < 0) printf("%ld\t%s\t", id, t); else printf("%ld\t%s%d\t", id, t, k); }
static void number(size_t n, size_t none) { if (n == none) printf("none"); else printf("%llu", (unsigned long long)n); }

static void dump(const rx_hir *h)
{
    switch ((rx_hkind)h->kind) {
    case RX_H_EMPTY: putchar('e'); break;
    case RX_H_LIT: putchar('l'); hex(h->u.bytes, h->n); break;
    case RX_H_CLASS: {
        /* Rust has one range where ours has two, on both sides of the surrogates, which are no characters */
        uint64_t f = 0xcbf29ce484222325u;
        uint32_t n = 0;
        for (uint32_t i = 0; i < h->n; i++, n++) {
            uint32_t lo = h->u.ranges[i].lo, hi = h->u.ranges[i].hi;
            if (h->unicode && hi == 0xD7FF && i + 1 < h->n && h->u.ranges[i + 1].lo == 0xE000) hi = h->u.ranges[++i].hi;
            f = (f ^ lo) * 0x100000001b3u; f = (f ^ hi) * 0x100000001b3u;
        }
        printf("c%c%u:%llx", h->unicode ? 'u' : 'b', n, (unsigned long long)f);
        break; }
    case RX_H_LOOK: printf("k%x", rx_look_char(h->look)); break;
    case RX_H_REP:
        if (h->max == RX_INF) printf("r%u,inf,%d(", h->min, h->greedy); else printf("r%u,%u,%d(", h->min, h->max, h->greedy);
        dump(h->u.sub); putchar(')'); break;
    case RX_H_CAP: printf("g%u:%.*s(", h->min, (int)h->name.len, h->name.ptr ? h->name.ptr : ""); dump(h->u.sub); putchar(')'); break;
    case RX_H_CAT: case RX_H_ALT:
        printf(h->kind == RX_H_CAT ? "C(" : "A(");
        for (uint32_t i = 0; i < h->n; i++) { dump(h->u.subs[i]); putchar(' '); }
        putchar(')');
    }
}
static int by_value(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return (x > y) - (x < y); }
static void looks(uint32_t set)
{
    uint32_t v[RX_L_COUNT], n = 0;
    for (int l = 0; l < RX_L_COUNT; l++) if (set >> l & 1) v[n++] = rx_look_char((rx_look)l);
    qsort(v, n, sizeof *v, by_value);
    putchar(' ');
    for (uint32_t i = 0; i < n; i++) printf("%x,", v[i]);
}
static void seq(const rx_seq *s)
{
    if (!s->finite) printf("inf");
    else for (size_t i = 0; i < s->n; i++) { hex(s->v[i].ptr, s->v[i].len); printf(s->v[i].exact ? "E " : "I "); }
    putchar('\n');
}
static void error(int k, const rx_error *e, const char *p, size_t n) { rx_buf b = {0}; rx_error_print(e, p, n, &b); tag("error", k); hex(b.ptr, b.len); putchar('\n'); free(b.ptr); }

static size_t split(const char *s, size_t n, char by, rx_str *v, size_t cap)
{
    size_t k = 0;
    for (const char *end = s + n; k < cap;) {
        const char *q = memchr(s, by, (size_t)(end - s));
        v[k++] = (rx_str){s, (size_t)((q ? q : end) - s)};
        if (!q) break;
        s = q + 1;
    }
    return k;
}

static void one_case(const char *line, size_t n)
{
    enum { NG = 256 };
    static rx_span g[NG];
    rx_str f[5], ph[16], hh[16];
    size_t nf = split(line, n, ' ', f, 5);
    if (nf == 2) {
        size_t len; uint8_t *t = unhex(f[1].ptr, f[1].len, &len); rx_buf b = {0};
        if (*f[0].ptr == 'd') {
            rx_show_bytes(t, len, &b); tag("debug", -1); hex(b.ptr, b.len); putchar('\n');
            if (len) { b.len = 0; rx_show_byte(*t, &b); tag("debugbyte", -1); hex(b.ptr, b.len); putchar('\n'); }
            free(b.ptr); free(t);
            return;
        }
        rx_escape((char *)t, len, &b); tag("escape", -1); hex(b.ptr, b.len); putchar('\n'); free(b.ptr); free(t);
        return;
    }
    rx_options o = {.flags = (uint32_t)strtoul(f[0].ptr, NULL, 16), .line_terminator = (uint8_t)strtoul(f[1].ptr, NULL, 16), .has_line_terminator = true, .size_limit = 1 << 20};
    if (id & 1) o.flags |= RX_SHRINK;           /* must not make a difference */
    size_t npat = split(f[2].ptr, f[2].len, ',', ph, 16), nhay = split(f[3].ptr, f[3].len, ',', hh, 16), wlen;
    rx_syntax *s[16];
    const rx_hir *hirs[16];
    size_t ok = 0;
    for (size_t k = 0; k < npat; k++) {
        size_t len; char *p = (char *)unhex(ph[k].ptr, ph[k].len, &len);
        rx_syntax *a; rx_error e = {0};
        if (rx_syntax_parse_ast(p, len, &o, &a, &e)) { error((int)k, &e, p, len); free(p); continue; }
        rx_buf b = {0};
        rx_ast_print(rx_syntax_ast(a), &b); tag("ast", (int)k); hex(b.ptr, b.len); putchar('\n'); free(b.ptr); rx_syntax_free(a);
        if (rx_syntax_parse(p, len, &o, &s[ok], &e)) { error((int)k, &e, p, len); free(p); continue; }
        free(p);
        const rx_hir *h = hirs[ok] = rx_syntax_hir(s[ok]);
        ok++;
        tag("hir", (int)k); dump(h); putchar('\n');
        rx_hir_props q = rx_hir_properties(h);
        tag("props", (int)k); printf("min "); number(h->minlen, RX_INF); printf(" max "); number(h->maxlen, RX_INF); printf(" looks");
        looks(q.looks); looks(q.looks_prefix); looks(q.looks_suffix); looks(q.looks_prefix_any); looks(q.looks_suffix_any);
        printf(" utf8 %d groups %u static ", q.utf8, q.groups); number(q.static_groups, RX_INF); printf(" lit %d %d\n", q.literal, q.literal_alt);
        for (int suffix = 0; suffix < 2; suffix++) {
            rx_seq *l = rx_seq_extract(h, &(rx_extract){.suffix = suffix});
            tag(suffix ? "suffixes" : "prefixes", (int)k); seq(l);
            rx_seq_optimize(l, suffix);
            tag(suffix ? "suffixesopt" : "prefixesopt", (int)k); seq(l);
            rx_seq_free(l);
        }
    }
    rx_regex *re = NULL, *all = NULL; rx_nfa *nfa = NULL; rx_vm *one = NULL; rx_table *dfa = NULL;
    static rx_cache *c, *ca;                    /* one of each for all the cases */
    uint8_t *with = unhex(f[4].ptr, f[4].len, &wlen);
    if (ok < npat) goto done;
    if (rx_compile_hir(hirs, npat, &o, &re, NULL)) { tag("build", -1); puts("failed"); goto done; }
    if (!c) c = rx_cache_new(re); else rx_cache_reset(c, re);
    tag("build", -1); puts("ok");
    tag("static", -1); number(rx_static_group_count(re), RX_NONE); putchar('\n');
    rx_options oa = o;
    oa.flags |= RX_MATCH_ALL;
    if (!rx_compile_hir(hirs, npat, &oa, &all, NULL)) { if (!ca) ca = rx_cache_new(all); else rx_cache_reset(ca, all); }
    if (!rx_nfa_from_hir(hirs, npat, &o, false, &nfa, NULL)) {
        rx_vm_new(nfa, RX_VM_ONEPASS, &(rx_vm_options){.limit = 16 << 20}, &one);
        rx_table_new(nfa, &(rx_table_options){.flags = RX_T_ALL | RX_T_WORD_ASCII, .size_limit = 4 << 20}, &dfa);
    }
    tag("onepass", -1); puts(one ? "1" : "0");
    tag("dfa", -1); puts(dfa ? "ok" : "failed");
    for (int j = 0; j < (int)nhay; j++) {
        rx_str v[4]; size_t len;
        split(hh[j].ptr, hh[j].len, ':', v, 4);
        uint8_t *hay = unhex(v[0].ptr, v[0].len, &len);
        rx_iter it = rx_iter_of(hay, len);
        it.in.start = strtoul(v[1].ptr, NULL, 10); it.in.end = strtoul(v[2].ptr, NULL, 10); it.in.anchored = *v[3].ptr == '1';
        const rx_iter first = it;
        rx_match m;
        it.in.earliest = true;
        tag("is_match", j); puts(rx_find(re, c, &it.in, &m) ? "1" : "0");
        it = first;
        tag("find", j); while (rx_next(re, c, &it, &m)) printf("%u:%llu-%llu ", m.pattern, (unsigned long long)m.start, (unsigned long long)m.end);
        putchar('\n');
        it = first;
        tag("captures", j);
        while (rx_next_captures(re, c, &it, &m, g, NG)) {
            printf("%u:", m.pattern);
            for (size_t k = 0; k < rx_group_count(re, m.pattern); k++) if (g[k].start == RX_NONE) printf("x,"); else printf("%llu-%llu,", (unsigned long long)g[k].start, (unsigned long long)g[k].end);
            putchar(' ');
        }
        putchar('\n');
        if (all) {
            uint8_t w[16] = {0};
            rx_which(all, ca, &first.in, w);
            tag("which", j); for (size_t k = 0; k < npat; k++) putchar('0' + w[k]);
            putchar('\n');
        }
        if (dfa) {
            rx_overlap ov = {0}; rx_half h; int r;
            tag("overlap", j);
            while ((r = rx_table_next_overlap(dfa, &first.in, &ov, &h)) == RX_MATCH) printf("%u:%llu ", h.pattern, (unsigned long long)h.at);
            puts(r == RX_GAVE_UP ? "quit" : "");
        }
        if (!first.in.start && first.in.end == len && !first.in.anchored) {
            rx_split sp = rx_split_of(hay, len); rx_span q;
            tag("split", j); while (rx_next_piece(re, c, &sp, &q)) printf("%llu-%llu ", (unsigned long long)q.start, (unsigned long long)q.end);
            putchar('\n');
            sp = rx_splitn_of(hay, len, 2);
            tag("splitn", j); while (rx_next_piece(re, c, &sp, &q)) printf("%llu-%llu ", (unsigned long long)q.start, (unsigned long long)q.end);
            putchar('\n');
            if (npat == 1 && o.line_terminator == '\n' && !(o.flags & RX_EMPTY_MIN)) {
                rx_buf b = {0};
                rx_replace(re, c, hay, len, 0, (char *)with, wlen, true, &b);
                tag("replace", j); hex(b.ptr, b.len); putchar('\n'); free(b.ptr);
            }
        }
        free(hay);
    }
done:
    free(with);
    for (size_t k = 0; k < ok; k++) rx_syntax_free(s[k]);
    rx_table_free(dfa); rx_vm_free(one); rx_nfa_free(nfa); rx_free(re); rx_free(all);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "age")) {         /* the codepoints that a version of Unicode has */
        rx_ranges r;
        if (rx_unicode_class("age", argv[2], &r)) return 1;
        for (size_t i = 0; i < r.n; i++) printf("%u %u\n", r.v[i].lo, r.v[i].hi);
        return 0;
    }
    if (argc == 3) {
        static const char *const names[] = {"ascii", "unicode", "json", "real"};
        for (int u = 0; u < TEXTS; u++) {           /* in the order of bench.c, as they share a random seed */
            char name[600]; snprintf(name, sizeof name, "%s.%s", argv[2], names[u]);
            char *t = text_of(u, 4u << 20);
            FILE *f = fopen(name, "wb");
            if (!f) return 1;
            size_t n = 4u << 20;
            while (((uint8_t)t[n] & 0xC0) == 0x80) n--;     /* Rust wants whole codepoints */
            fwrite(t, 1, n, f); fclose(f);
        }
        return 0;
    }
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (!f) return 1;
    fseek(f, 0, SEEK_END); size_t n = (size_t)ftell(f); rewind(f);
    char *t = malloc(n + 1);
    if (fread(t, 1, n, f) != n) return 1;
    t[n] = 0;
    setvbuf(stdout, NULL, _IOFBF, 1 << 20);
    for (char *p = t, *q; (q = strchr(p, '\n')); p = q + 1, id++) one_case(p, (size_t)(q - p));
    return 0;
}