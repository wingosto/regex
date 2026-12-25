/* rx: command-line front end, for trying patterns out and for scripted tests. */
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rx.h"

static const char usage[] =
    "usage: rx [options] PATTERN [FILE]      (standard input without FILE)\n"
    "  prints START..END<tab>TEXT for every match\n"
    "  -c        also print the capture groups\n"
    "  -n        only print the number of matches\n"
    "  -r TEXT   print the input with matches replaced; $1, $name, ${name} and $$ are expanded\n"
    "  -b        batch: PATTERN is ignored; each input line is <hex pattern> <hex haystack>\n"
    "  -i -m -s -x -U -R   the syntax flags of the same name\n"
    "  --bytes   allow matches that are not valid UTF-8\n"
    "  --no-dfa, --no-prefilter\n"
    "exit status: 0 matched, 1 no match, 2 error\n";

static char *to_utf8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = malloc((size_t)n + 1);
    if (!s) exit(2);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

static char *read_all(FILE *f, size_t *len)
{
    size_t n = 0, cap = 1 << 16;
    char *b = malloc(cap);
    while (b) {
        size_t r = fread(b + n, 1, cap - n, f);
        n += r;
        if (!r) break;
        if (n == cap) { char *nb = realloc(b, cap *= 2); if (!nb) free(b); b = nb; }
    }
    if (!b) { fputs("rx: out of memory\n", stderr); exit(2); }
    *len = n;
    return b;
}

static size_t unhex(const char *s, size_t n, char *out)
{
    size_t w = 0;
    for (size_t i = 0; i + 1 < n; i += 2) { char t[3] = {s[i], s[i + 1], 0}; out[w++] = (char)strtoul(t, NULL, 16); }
    return w;
}

/* One line out per line in: "error", "none", or the first match's groups as start,end pairs. */
static int batch(const rx_options *o)
{
    size_t len;
    char *in = read_all(stdin, &len), *end = in + len;
    for (char *p = in, *nl; p < end; p = nl + 1) {
        nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) break;
        char *sp = memchr(p, ' ', (size_t)(nl - p));
        if (!sp) continue;
        size_t pl = unhex(p, (size_t)(sp - p), p), hl = unhex(sp + 1, (size_t)(nl - sp - 1), sp + 1);
        rx_regex *re;
        if (rx_compile(p, pl, o, &re, NULL) != RX_OK) { puts("error"); continue; }
        rx_cache *c = rx_cache_new(re);
        rx_input hay = rx_input_of(sp + 1, hl);
        rx_match m;
        rx_span g[32];
        if (!c) return 2;
        if (rx_captures(re, c, &hay, &m, g, 32)) {
            for (size_t i = 0; i < rx_group_count(re, 0) && i < 32; i++) printf("%td,%td ", (ptrdiff_t)g[i].start, (ptrdiff_t)g[i].end);
            putchar('\n');
        } else puts("none");
        rx_cache_free(c);
        rx_free(re);
    }
    free(in);
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    rx_options o = {0};
    const char *pattern = NULL, *with = NULL;
    const wchar_t *path = NULL;
    bool caps = false, count = false, batched = false, opts = true;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    for (int i = 1; i < argc; i++) {
        const wchar_t *a = argv[i];
        if (!opts || a[0] != L'-' || !a[1]) {
            if (!pattern) pattern = to_utf8(a); else if (!path) path = a; else { fputs(usage, stderr); return 2; }
        } else if (!wcscmp(a, L"--")) opts = false;
        else if (!wcscmp(a, L"--bytes")) o.flags |= RX_BYTES;
        else if (!wcscmp(a, L"--no-dfa")) o.flags |= RX_NO_DFA;
        else if (!wcscmp(a, L"--no-prefilter")) o.flags |= RX_NO_PREFILTER;
        else if (!wcscmp(a, L"-r") && i + 1 < argc) with = to_utf8(argv[++i]);
        else for (a++; *a; a++) switch (*a) {
            case L'c': caps = true; break;
            case L'n': count = true; break;
            case L'b': batched = true; break;
            case L'i': o.flags |= RX_ICASE; break;
            case L'm': o.flags |= RX_MULTILINE; break;
            case L's': o.flags |= RX_DOTALL; break;
            case L'x': o.flags |= RX_EXTENDED; break;
            case L'U': o.flags |= RX_SWAP_GREED; break;
            case L'R': o.flags |= RX_CRLF; break;
            default: fputs(usage, stderr); return 2;
        }
    }
    if (batched) return batch(&o);
    if (!pattern) { fputs(usage, stderr); return 2; }

    rx_regex *re;
    rx_error e;
    if (rx_compile(pattern, strlen(pattern), &o, &re, &e) != RX_OK) {
        fprintf(stderr, "rx: %s\n    %s\n    %*s^\n", rx_strerror(e.code), pattern, (int)e.start, "");
        return 2;
    }
    FILE *f = path ? _wfopen(path, L"rb") : stdin;
    if (!f) { fprintf(stderr, "rx: cannot open %ls\n", path); return 2; }
    size_t len;
    char *hay = read_all(f, &len);
    size_t ng = rx_group_count(re, 0), n = 0;
    rx_cache *c = rx_cache_new(re);
    rx_span *g = malloc(ng * sizeof *g);
    if (!c || !g) { fputs("rx: out of memory\n", stderr); return 2; }
    if (with) {
        rx_buf b = {0};
        if (!rx_replace(re, c, hay, len, 0, with, strlen(with), true, &b)) { fputs("rx: out of memory\n", stderr); return 2; }
        fwrite(b.ptr, 1, b.len, stdout);
        return 0;
    }
    rx_iter it = rx_iter_of(hay, len);
    rx_match m;
    while (caps ? rx_next_captures(re, c, &it, &m, g, ng) : rx_next(re, c, &it, &m)) {
        n++;
        if (count) continue;
        printf("%zu..%zu\t%.*s\n", m.start, m.end, (int)(m.end - m.start), hay + m.start);
        for (size_t k = 1; caps && k < ng; k++) {
            rx_str nm = rx_group_name(re, 0, k);
            printf("  %zu", k);
            if (nm.ptr) printf(" %.*s", (int)nm.len, nm.ptr);
            if (g[k].start == RX_NONE) puts(": -");
            else printf(": %zu..%zu\t%.*s\n", g[k].start, g[k].end, (int)(g[k].end - g[k].start), hay + g[k].start);
        }
    }
    if (count) printf("%zu\n", n);
    return n ? 0 : 1;
}
