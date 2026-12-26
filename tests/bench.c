/* Throughput on synthetic log-like text: count all matches, best of several runs.
 * Also on JSON, on real files (the test data, repeated), and on every line by itself.
 * Usage: bench [substring of the case names, - for all] [milliseconds per measurement] */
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

static uint32_t seed = 12345;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }

static char *make(size_t size, bool unicode)
{
    static const char *const words[] = {"the", "request", "failed", "with", "status", "connection", "from", "server", "timeout", "after",
        "retry", "user", "and", "session", "closed", "by", "peer", "warning", "error", "cache", "miss", "for", "key", "in", "a"};
    static const char *const uni[] = {"caf\xC3\xA9", "\xD1\x81\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB5\xD1\x80", "na\xC3\xAFve", "\xE6\x97\xA5\xE6\x9C\xAC"};
    char *b = malloc(size + 64);
    size_t n = 0;
    if (!b) exit(1);
    while (n < size) {
        n += (size_t)sprintf(b + n, "2026-%02u-%02u ", rnd(12) + 1, rnd(28) + 1);
        for (uint32_t k = 6 + rnd(8); k-- > 0 && n < size;) n += (size_t)sprintf(b + n, "%s ", unicode && !rnd(3) ? uni[rnd(4)] : words[rnd(25)]);
        if (!rnd(40) && n < size) n += (size_t)sprintf(b + n, "%s@example.com ", words[rnd(25)]);
        b[n++] = '\n';
    }
    return b;
}

static char *make_json(size_t size)
{
    static const char *const words[] = {"Deliver", "the", "blue", "package", "to", "door", "7,", "call", "first.", "caf\xC3\xA9", "Gr\xC3\xBC\xC3\x9F" "e", "ask", "for", "Ms", "Jones", "(red", "coat)"};
    char *b = malloc(size + 4096);
    size_t n = 0;
    if (!b) exit(1);
    while (n < size) {
        n += (size_t)sprintf(b + n, "{\"id\": %u, \"name\": \"%s %s\", \"text\": \"", rnd(100000), words[rnd(9)], words[rnd(9)]);
        for (uint32_t k = rnd(60); k-- > 0;) n += (size_t)sprintf(b + n, "%s ", words[rnd(17)]);
        n += (size_t)sprintf(b + n, "\", \"url\": \"https://example.com/%x/%x\", \"tags\": [\"a%u\", \"b\"]}\n", rnd(1u << 20), rnd(1u << 20), rnd(9));
    }
    return b;
}
static char *make_real(size_t size)     /* only there when run from the project's directory */
{
    char *b = calloc(size + 1, 1);
    size_t n = 0;
    if (!b) exit(1);
    for (bool any = true; any && n < size;) {
        WIN32_FIND_DATAA e;
        HANDLE h = FindFirstFileA("tests\\testdata\\*.toml", &e);
        if ((any = h != INVALID_HANDLE_VALUE)) {
            do {
                char name[MAX_PATH + 32];
                snprintf(name, sizeof name, "tests\\testdata\\%s", e.cFileName);
                FILE *f = fopen(name, "rb");
                if (f) { n += fread(b + n, 1, size - n, f); fclose(f); }
            } while (FindNextFileA(h, &e));
            FindClose(h);
        }
    }
    return b;
}
enum { TEXTS = 4 };
static char *text_of(int i, size_t size) { return i < 2 ? make(size, i == 1) : i == 2 ? make_json(size) : make_real(size); }

/* By itself, so that the other loops are compiled as they would be without it: that alone made up to 10%. */
static __attribute__((noinline)) size_t in_batches(const rx_regex *re, rx_cache *c, rx_iter *it, bool groups)
{
    static rx_match m[256];
    static rx_span g[4 * 256];
    size_t n = 0, starts = 0;
    for (size_t got; (got = rx_next_batch(re, c, it, m, 256, groups ? g : NULL, 4)); n += got)
        for (size_t j = 0; j < got; j++) starts ^= m[j].start;      /* looks at them, as the Rust one does */
    __asm__ volatile("" : : "r"(starts));
    return n;
}

int main(int argc, char **argv)
{
    enum { SPANS, CAPS, BATCH, BATCH_CAPS, LINES, SET };
    static const struct { const char *name, *pattern; uint32_t flags; int text, mode; } cases[] = {
        {"literal, absent", "Sherlock Holmes", 0, 0, SPANS},
        {"literal, common", "connection", 0, 0, SPANS},
        {"scan, no match", "[a-z]+[0-9]Q", 0, 0, SPANS},
        {"words, ascii", "(?-u)[a-z]+", 0, 0, SPANS},
        {"words, unicode class", "\\w+", 0, 0, SPANS},
        {"words, unicode text", "\\w+", 0, 1, SPANS},
        {"alternation", "timeout|warning|error|failed", 0, 0, SPANS},
        {"alternation, 40", "alpha|bravo|charlie|delta|echo|foxtrot|golf|hotel|india|juliett|kilo|lima|mike|november|oscar|papa|quebec|romeo|sierra|tango|"
                            "uniform|victor|whiskey|xray|yankee|zulu|zero|three|four|five|six|seven|eight|nine|hundred|thousand|decimal|stop|break|say", 0, 0, SPANS},
        {"suffix", "[a-z]+ [a-z]+ing", 0, 0, SPANS},
        {"line end", "[a-z]+\\s*$", 0, 0, SPANS},
        {"ignore case", "(?i)session", 0, 0, SPANS},
        {"email", "[a-z0-9.]+@[a-z0-9.]+\\.[a-z]{2,4}", 0, 0, SPANS},
        {"word boundary", "\\berror\\b", 0, 0, SPANS},
        {"date, spans", "(\\d{4})-(\\d{2})-(\\d{2})", 0, 0, SPANS},
        {"date, captures", "(\\d{4})-(\\d{2})-(\\d{2})", 0, 0, CAPS},
        {"email, pike vm", "[a-z0-9.]+@[a-z0-9.]+\\.[a-z]{2,4}", RX_PIKE_ONLY, 0, SPANS},
        {"quoted", "\"[^\"]*\"", 0, 2, SPANS},
        {"quoted, captures", "\"name\": \"([^\"]*)\"", 0, 2, CAPS},
        {"braces", "\\{[^{}]*\\}", 0, 2, SPANS},
        {"rest of line", "error.*", 0, 0, SPANS},
        {"real, identifiers", "[A-Za-z_][A-Za-z0-9_]*", 0, 3, SPANS},
        {"real, strings", "'[^']*'", 0, 3, SPANS},
        {"real, comments", "(?m)^#.*$", 0, 3, SPANS},
        {"real, assignments", "\\w+\\s+=\\s+\\[", 0, 3, SPANS},
        {"real, literal", "matches", 0, 3, SPANS},
        {"lines, unanchored", "error.*cache", 0, 0, LINES},
        {"lines, anchored", "^2026-0[1-6]", 0, 0, LINES},
        {"lines, literal", "timeout", 0, 0, LINES},
        {"lines, set of 8", "error.*cache\ntime(out)?\n\\d+-0[1-6]\nuser|peer\n[a-z]+@example\nclosed by\n(retry|warning) \\w+\nzzz", 0, 0, SET},
        {"lines, set of words", "error.*cache\ntimeout\nretry \\w+\nclosed by\nwarning\nfailed (after|from)", 0, 0, SET},
        {"lines, set, rare", "kiwi\nzebra \\d+\n(mango|papaya) [a-z]+\ngrape(fruit)?", 0, 0, SET},
        {"pairs, captures", "([a-z]+) ([a-z]+)", 0, 0, CAPS},
        {"fields, captures", "([a-z]+)=([^ ]*)|(\\d+)-(\\d+)", 0, 0, CAPS},
        {"batch, words ascii", "(?-u)[a-z]+", 0, 0, BATCH},
        {"batch, \\w+", "\\w+", 0, 0, BATCH},
        {"batch, \\w+ on unicode", "\\w+", 0, 1, BATCH},
        {"batch, identifiers", "[A-Za-z_][A-Za-z0-9_]*", 0, 3, BATCH},
        {"batch, quoted", "\"[^\"]*\"", 0, 2, BATCH},
        {"batch, strings", "'[^']*'", 0, 3, BATCH},
        {"batch, braces", "\\{[^{}]*\\}", 0, 2, BATCH},
        {"batch, dates", "\\d{4}-\\d{2}-\\d{2}", 0, 0, BATCH},
        {"batch, hex", "[0-9a-f]{8}", 0, 3, BATCH},
        {"batch, pairs, captures", "([a-z]+) ([a-z]+)", 0, 0, BATCH_CAPS},
        {"batch, key.value", "\\w+\\.\\w+", 0, 3, BATCH},
        {"batch, \\w{5,30}", "\\w{5,30}", 0, 0, BATCH},
        {"batch, \\w{5,} unicode", "\\w{5,30}", 0, 1, BATCH},
        {"batch, [a-z]{4,}", "[a-z]{4,}", 0, 0, BATCH},
        {"batch, Capitals", "[A-Z][a-z]+", 0, 2, BATCH},
        {"batch, quoted \\w+", "\"\\w+\"", 0, 2, BATCH},
        {"batch, \\w\\d", "\\w\\d", 0, 0, BATCH},
        {"batch, connection", "connection", 0, 0, BATCH},
        {"batch, absent", "Sherlock Holmes", 0, 0, BATCH},
        {"batch, real word", "matches", 0, 3, BATCH},
        {"batch, 4 words", "timeout|warning|error|failed", 0, 0, BATCH},
        {"batch, 4 absent", "Sherlock|Holmes|Watson|Adler", 0, 0, BATCH},
        {"batch, 3 bounded", "\\b(?:timeout|error|in)\\b", 0, 0, BATCH},
        {"batch, (?i)session", "(?i)session", 0, 0, BATCH},
        {"batch, (?i) unicode", "(?i)session", 0, 1, BATCH},
        {"batch, \\berror\\b", "\\berror\\b", 0, 0, BATCH},
        {"batch, errors?", "errors?", 0, 0, BATCH},
        {"batch, [ab]", "[ab]", 0, 0, BATCH},
        {"phrase, error \\w+", "error \\w+", 0, 0, BATCH},
        {"phrase, 3 words \\w+", "(?:error|warning|failed) \\w+", 0, 0, BATCH},
        {"phrase, (?i)error \\w+", "(?i)error \\w+", 0, 0, BATCH},
        {"phrase, (?i)session \\w+", "(?i)session \\w+", 0, 0, BATCH},
        {"phrase, error.*", "error.*", 0, 0, BATCH},
        {"phrase, 2026-\\d+", "2026-\\d+", 0, 0, BATCH},
        {"phrase, name: [^]*", "\"name\": \"[^\"]*\"", 0, 2, BATCH},
        {"phrase, id: \\d+", "\"id\": \\d+", 0, 2, BATCH},
        {"phrase, https://[^]*", "https://[^\"]*", 0, 2, BATCH},
        {"phrase, text: [^]*", "\"text\": \"[^\"]*\"", 0, 2, BATCH},
        {"phrase, error \\w+  ua", "error \\w+", 0, 1, BATCH},
        {"phrase, error.*  ua", "error.*", 0, 1, BATCH},
        {"phrase, name = \\S+", "name = \\S+", 0, 3, BATCH},
        {"phrase, Sherlock \\w+", "Sherlock \\w+", 0, 0, BATCH},
        {"chain, error (\\w+) (\\w+)", "error (\\w+) (\\w+)", 0, 0, BATCH},
        {"chain, \\w+@\\w+\\.com", "\\w+@\\w+\\.com", 0, 0, BATCH},
        {"chain, 3 words [a-z]{5,}", "(?:error|warning|failed) [a-z]{5,}", 0, 0, BATCH},
        {"chain, date \\w+", "\\d{4}-\\d{2}-\\d{2} \\w+", 0, 0, BATCH},
        {"chain, \\w+ \\w+ \\w+ error", "\\w+ \\w+ \\w+ error", 0, 0, BATCH},
        {"chain, id, name", "\"id\": \\d+, \"name\": \"[^\"]*\"", 0, 2, BATCH},
        {"chain, url", "\"url\": \"https://[^\"]*\", \"tags\"", 0, 2, BATCH},
        {"chain, \\w+\\(\\w+\\)", "\\w+\\(\\w+\\)", 0, 3, BATCH},
        {"chain, absent", "Sherlock \\w+ [a-z]+", 0, 0, BATCH},
        {"gap, error.*timeout", "error.*timeout", 0, 0, BATCH},
        {"gap, error.*?timeout", "error.*?timeout", 0, 0, BATCH},
        {"gap, error.*absent", "error.*kangaroo", 0, 0, BATCH},
        {"gap, date .*timeout", "\\d{4}-\\d{2}-\\d{2} .*timeout", 0, 0, BATCH},
        {"gap, name, url", "\"name\".*?\"url\": \"https://[^\"]*\"", 0, 2, BATCH},
        {"gap, name, text", "\"name\": \".*?\", \"text\"", 0, 2, BATCH},
        {"gap, name = .*word", "name = .*word", 0, 3, BATCH},
        {"last, date error", "\\d{4}-\\d{2}-\\d{2} error", 0, 0, BATCH},
        {"last, date absent", "\\d{4}-\\d{2}-\\d{2} kangaroo", 0, 0, BATCH},
        {"last, 2 \\w+ error", "(\\w+) (\\w+) error", 0, 0, BATCH},
        {"last, 2 \\w+ absent", "(\\w+) (\\w+) kangaroo", 0, 0, BATCH},
        {"last, \\d+ \\w+ error", "\\d+ \\w+ error", 0, 0, BATCH},
        {"last, json url", "\"\\w+\": \"\\w+\", \"url\"", 0, 2, BATCH},
        {"last, call sizeof", "\\w+\\(\\w+, sizeof", 0, 3, BATCH},
        {"masks, \\w+ \\d+", "\\w+ \\d+", 0, 0, BATCH},
        {"masks, 2 \\w+ and (", "(\\w+) (\\w+)\\(", 0, 3, BATCH},
        {"masks, 3 \\w+", "(\\w+) (\\w+) (\\w+)", 0, 0, BATCH},
        {"masks, json number", "\"(\\w+)\": (\\d+)", 0, 2, BATCH},
        {"masks, unicode", "(\\w+) (\\w+) error", 0, 1, BATCH},
        {"bound, \\b\\w+\\b", "\\b\\w+\\b", 0, 0, BATCH},
        {"bound, \\b\\w{5,8}", "\\b\\w{5,8}\\b", 0, 0, BATCH},
        {"bound, \\b[A-Z]", "\\b[A-Z]\\w*\\b", 0, 3, BATCH},
        {"bound, hex", "\\b0[xX][0-9a-fA-F]+\\b", 0, 3, BATCH},
        {"bound, error.*", "\\b(?:error|failed)\\b.*", 0, 0, BATCH},
        {"bound, 2 spaces", " {2,}", 0, 3, BATCH},
        {"list, 10 words", "server|connection|cache|timeout|key|session|and|from|status|with", 0, 0, BATCH},
        {"call, [A-Za-z_]", "[A-Za-z_]\\w*\\s*\\(", 0, 3, BATCH},
        {"call, 2 words", "(\\w+)\\s+(\\w+)\\s*\\(", 0, 3, BATCH},
        {"call, x =", "\\b(\\w+)\\s*=", 0, 3, BATCH},
        {"call, type x = ...;", "(\\w+)\\s+(\\w+)\\s*=\\s*([^;\\n]+);", 0, 3, BATCH},
        {"call, x = to \\n", "(\\w+)\\s*=\\s*([^;\\n]+)", 0, 3, BATCH},
        {"call, in a log", "(\\w+)\\s*\\(", 0, 0, BATCH},
        {"call, word error", "\\w+\\s+error", 0, 3, BATCH},
        {"list, 20 words", "server|connection|cache|timeout|key|session|and|from|status|with|after|failed|error|closed|miss|warning|request|retry|the|peer", 0, 0, BATCH},
        {"list, 10 absent", "Alice|Bob|Charlie|David|Emma|Frank|Grace|Henry|Isabella|Jack", 0, 0, BATCH},
        {"list, 50 absent", "Alice|Bob|Charlie|David|Emma|Frank|Grace|Henry|Isabella|Jack|Katherine|Liam|Mia|Noah|Olivia|Peter|Quentin|Rachel|Samuel|Thomas|Ursula|Victor|William|Xavier|Yvonne|Zachary|Andrew|Benjamin|Christopher|Daniel|Edward|Fiona|George|Hannah|Ivan|Julia|Kevin|Laura|Michael|Natalie|Oscar|Patricia|Robert|Sophia|Theodore|Vincent|Walter|Abigail|Brandon|Caroline", 0, 0, BATCH},
        {"list, 49 names, 1", "Alice|Bob|Charlie|David|Emma|Frank|Grace|Henry|Isabella|Jack|Katherine|Liam|Mia|Noah|Olivia|Peter|Quentin|Rachel|Samuel|Thomas|Ursula|Victor|William|Xavier|Yvonne|Zachary|Andrew|Benjamin|Christopher|Daniel|Edward|Fiona|George|Hannah|Ivan|Julia|Kevin|Laura|Michael|Natalie|Oscar|Patricia|Robert|Sophia|Theodore|Vincent|Walter|Abigail|Brandon|timeout", 0, 0, BATCH},
        {"list, codes, absent", "E1001|E1002|E1007|E1013|E1021|E1034|E1055|E1089|E1144|E1233|E1377|E1610|E1987|E2584|E3181|E4765|E5546|E6765|E7711|E8894", 0, 0, BATCH},
        {"list, (?i) 12", "(?i)server|connection|cache|timeout|key|session|and|from|status|with|after|failed", 0, 0, BATCH},
        {"list, \\b 12", "\\b(?:server|connection|cache|timeout|key|session|and|from|status|with|after|failed)\\b", 0, 0, BATCH},
        {"list, 12 \\w+", "(?:server|connection|cache|timeout|key|session|and|from|status|with|after|failed) \\w+", 0, 0, BATCH},
        {"list, 12 on unicode", "server|connection|cache|timeout|key|session|and|from|status|with|after|failed", 0, 1, BATCH},
        {"list, json fields", "\"(?:id|name|text|url|tags|user|host|path|code|time)\": ", 0, 2, BATCH},
        {"list, C words", "if|else|for|while|return|struct|static|const|void|int|char|switch|case|break|name|regex", 0, 3, BATCH},
        {"batch, email, no shape", "[a-z0-9.]+@[a-z0-9.]+\\.[a-z]{2,4}", 0, 0, BATCH},
    };
    const char *only = argc > 1 && strcmp(argv[1], "-") ? argv[1] : "";
    double budget = argc > 2 ? atof(argv[2]) : 400;
    const size_t size = 4u << 20;
    char *text[TEXTS];
    for (int i = 0; i < TEXTS; i++) text[i] = text_of(i, size);
    printf("%-22s %10s %10s %12s\n", "case", "matches", "MB/s", "compile us");
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        if (!strstr(cases[i].name, only)) continue;
        /* the Pike VM is orders of magnitude slower: give it less to do */
        size_t len = cases[i].flags & RX_NO_DFA ? size / 16 : size, n = 0;
        rx_options o = {.flags = cases[i].flags | (cases[i].mode == SET ? RX_MATCH_ALL : 0)};
        rx_str pats[16] = {{cases[i].pattern, strlen(cases[i].pattern)}};
        size_t npat = 1;
        const uint8_t *const hay = (const uint8_t *)text[cases[i].text];
        if (!*hay) { printf("%-22s: no text\n", cases[i].name); continue; }
        if (cases[i].mode == SET) {
            for (const char *p = cases[i].pattern, *e; (e = strchr(p, '\n')); p = e + 1) { pats[npat - 1].len = (size_t)(e - p); pats[npat++] = (rx_str){e + 1, strlen(e + 1)}; }
        }
        rx_regex *re = NULL;
        double tc = 1e9, best = 1e9;
        for (int k = 0; k < 20; k++) {
            rx_free(re);
            double t = now();
            if (rx_compile_set(pats, npat, &o, &re, NULL)) return 1;
            t = now() - t;
            if (t < tc) tc = t;
        }
        rx_cache *c = rx_cache_new(re);
        rx_match m;
        rx_span g[4];
        rx_str *line = NULL;                    /* found beforehand: how fast memchr is has no place in this */
        size_t lines = 0;
        if (cases[i].mode >= LINES) {
            if (!(line = malloc(len * sizeof *line))) return 1;
            for (const uint8_t *p = hay, *e; (e = memchr(p, '\n', (size_t)(hay + len - p))); p = e + 1) line[lines++] = (rx_str){(const char *)p, (size_t)(e - p)};
        }
        double begin = now();
        for (int k = 0; k < 3 || now() - begin < budget; k++) {
            rx_iter it = rx_iter_of(hay, len);
            double t = now();
            n = 0;
            if (cases[i].mode >= LINES) {
                uint8_t w[16];
                if (cases[i].mode == LINES) for (size_t l = 0; l < lines; l++) n += rx_is_match(re, c, line[l].ptr, line[l].len);
                else for (size_t l = 0; l < lines; l++) { const rx_input in = rx_input_of(line[l].ptr, line[l].len); n += rx_which(re, c, &in, w); }
            } else if (cases[i].mode == BATCH || cases[i].mode == BATCH_CAPS) {
                n = in_batches(re, c, &it, cases[i].mode == BATCH_CAPS);
            } else if (cases[i].mode == CAPS) while (rx_next_captures(re, c, &it, &m, g, 4)) n++;
            else while (rx_next(re, c, &it, &m)) n++;
            t = now() - t;
            if (t < best) best = t;
        }
        printf("%-22s %10zu %10.0f %12.0f\n", cases[i].name, n, (double)len / 1e3 / best, tc * 1e3);
        fflush(stdout);
        free(line);
        rx_cache_free(c);
        rx_free(re);
    }
    for (int i = 0; i < TEXTS; i++) free(text[i]);
    return 0;
}
