/* rx_team_find with 1, 2, 4, 8 and 16 threads against rx_next_batch, MB/s, best of several runs; each result is checked.
 * cores FILES [milliseconds per measurement] [KB of text, 0: all] [part of a case's name]
 * FILES.ascii, .unicode, .json and .real are the texts, such as bench writes them, repeated to be large. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "rx.h"

static double now(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1e3 / (double)f.QuadPart;
}
static __attribute__((noinline)) size_t look_at(const rx_match *m, size_t n) { size_t x = 0; for (size_t i = 0; i < n; i++) x ^= m[i].start; return x; }
static void only_look(void *user, size_t first, const rx_match *m, size_t n) { (void)first; InterlockedXor64((LONG64 *)user, (LONG64)look_at(m, n)); }
static void keep(void *user, size_t first, const rx_match *m, size_t n) { memcpy((rx_match *)user + first, m, n * sizeof *m); }

int main(int argc, char **argv)
{
    enum { ASCII, UNICODE_, JSON, REAL, OPEN, TEXTS };
    static const struct { const char *name, *pattern; int text; } cases[] = {
        {"dates", "\\d{4}-\\d{2}-\\d{2}", ASCII}, {"\\w+", "\\w+", ASCII}, {"\\w+ on unicode", "\\w+", UNICODE_}, {"identifiers", "[A-Za-z_][A-Za-z0-9_]*", REAL}, {"quoted", "\"[^\"]*\"", JSON},
        {"quoted \\w+", "\"\\w+\"", JSON}, {"braces", "\\{[^{}]*\\}", JSON}, {"hex", "[0-9a-f]{8}", REAL}, {"key.value", "\\w+\\.\\w+", REAL}, {"literal, common", "connection", ASCII}, {"ignore case", "(?i)session", ASCII},
        {"alternation", "timeout|warning|error|failed", ASCII}, {"word boundary", "\\berror\\b", ASCII},
        {"phrase, error", "error \\w+", ASCII}, {"chain, error", "error (\\w+) (\\w+)", ASCII}, {"chain, call", "\\w+\\(\\w+\\)", REAL}, {"chain, date", "\\d{4}-\\d{2}-\\d{2} (?:error|failed) \\w+", ASCII}, {"phrase, error.*", "error.*", ASCII}, {"list, 12 words", "server|connection|cache|timeout|key|session|and|from|status|with|after|failed", ASCII}, {"chain, error.*timeout", "error.*timeout", ASCII}, {"phrase, name", "\"name\": \"[^\"]*\"", JSON}, {"email, not split", "[a-z0-9.]+@[a-z0-9.]+\\.[a-z]{2,4}", ASCII},
        /* text that is all <, or all but one byte in 4 MB: far to look, and no use to do so from every piece */
        {"never closed", "<[^>]*>", OPEN}, {"seldom closed", "<[^<>]*>", OPEN}, {"no pair", "[^=]+=[^=]+", OPEN}};
    static const char *const ext[] = {"ascii", "unicode", "json", "real"};
    static const size_t threads[] = {1, 2, 4, 8, 16};
    if (argc < 2) return 2;
    const double ms = argc > 2 ? atof(argv[2]) : 250;
    const size_t kb = argc > 3 ? strtoul(argv[3], NULL, 10) : 0;
    char *text[TEXTS];
    size_t len[TEXTS];
    for (int i = 0; i < TEXTS - 1; i++) {
        char name[600];
        snprintf(name, sizeof name, "%s.%s", argv[1], ext[i]);
        FILE *f = fopen(name, "rb");
        if (!f) { printf("no %s\n", name); return 2; }
        _fseeki64(f, 0, SEEK_END);
        len[i] = (size_t)_ftelli64(f);
        rewind(f);
        if (!(text[i] = malloc(len[i] + 1)) || fread(text[i], 1, len[i], f) != len[i]) return 2;
        fclose(f);
        if (kb && kb << 10 < len[i]) len[i] = kb << 10;
    }
    len[OPEN] = len[0];
    if (!(text[OPEN] = malloc(len[0] + 1))) return 2;
    memset(text[OPEN], '<', len[0]);
    for (size_t i = 4 << 20; i < len[0]; i += 4 << 20) text[OPEN][i] = ']';
    rx_match *const all = calloc(len[0] / 3 + 1000, sizeof *all);
    if (!all) return 2;
    printf("%-18s %9s |%8s |%8zu%8zu%8zu%8zu%8zu |%8s\n", "", "matches", "batch", threads[0], threads[1], threads[2], threads[3], threads[4], "8, kept");
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        if (argc > 4 && !strstr(cases[i].name, argv[4])) continue;
        const char *const h = text[cases[i].text];
        const size_t n = len[cases[i].text];
        rx_regex *re;
        if (rx_compile(cases[i].pattern, strlen(cases[i].pattern), NULL, &re, NULL)) return 1;
        rx_cache *c = rx_cache_new(re);
        size_t count = 0, x = 0;
        double best = 1e9;
        for (const double begin = now(); now() - begin < ms;) {
            rx_iter it = rx_iter_of(h, n);
            rx_match m[256];
            double t = now();
            count = x = 0;
            for (size_t k; (k = rx_next_batch(re, c, &it, m, 256, NULL, 0)); count += k) x ^= look_at(m, k);
            if ((t = now() - t) < best) best = t;
        }
        printf("%-18s %9zu |%8.0f |", cases[i].name, count, (double)n / 1e3 / best);
        double kept = 0;
        for (size_t j = 0; j < sizeof threads / sizeof *threads; j++) {
            rx_team *team = rx_team_new(re, threads[j]);
            bool ok = true;
            best = 1e9;
            for (const double begin = now(); now() - begin < ms;) {
                LONG64 y = 0;
                double t = now();
                const size_t k = rx_team_find(team, h, n, only_look, &y);
                if ((t = now() - t) < best) best = t;
                ok = ok && k == count && (size_t)y == x;
            }
            printf("%8.0f%s", (double)n / 1e3 / best, ok ? "" : " WRONG");
            if (threads[j] == 8 && count < len[0] / 3) {
                best = 1e9;
                for (const double begin = now(); now() - begin < ms;) {
                    double t = now();
                    rx_team_find(team, h, n, keep, all);
                    if ((t = now() - t) < best) best = t;
                }
                kept = (double)n / 1e3 / best;
                if (look_at(all, count) != x) printf(" WRONG");
            }
            rx_team_free(team);
        }
        printf(" |%8.0f\n", kept);
        fflush(stdout);
        rx_cache_free(c);
        rx_free(re);
    }
    return 0;
}
