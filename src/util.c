/* Small helpers that upstream keeps in util: pools, one-time initialization, printing of raw bytes; and messages. */
#include "rx_int.h"
#if RX_WITH_AVX2
#include <cpuid.h>

int rx_avx2_known;
int rx_ask_avx2(void)
{
    unsigned a, b, c, d, lo = 0, hi;
    int r = 1;
    if (__get_cpuid(1, &a, &b, &c, &d) && (c & bit_OSXSAVE) && (c & bit_AVX)) {
        __asm__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
        if ((lo & 6) == 6 && __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & bit_AVX2) && (b & bit_BMI) && (b & bit_BMI2)
            && __get_cpuid(0x80000001, &a, &b, &c, &d) && (c & bit_LZCNT)) r = 2;
    }
    __atomic_store_n(&rx_avx2_known, r, __ATOMIC_RELAXED);
    return r;
}
#endif

#if !RX_WITH_STD && defined __clang__ && defined __aarch64__
/* The registers that a function has to leave as they were, the return address and the stack. */
__attribute__((naked)) int rx_port_setjmp(uint64_t *buf)
{
    __asm__("stp x19, x20, [x0]\n\t" "stp x21, x22, [x0, #16]\n\t" "stp x23, x24, [x0, #32]\n\t" "stp x25, x26, [x0, #48]\n\t"
            "stp x27, x28, [x0, #64]\n\t" "stp x29, x30, [x0, #80]\n\t" "mov x1, sp\n\t" "str x1, [x0, #96]\n\t"
            "stp d8, d9, [x0, #112]\n\t" "stp d10, d11, [x0, #128]\n\t" "stp d12, d13, [x0, #144]\n\t" "stp d14, d15, [x0, #160]\n\t"
            "mov w0, #0\n\t" "ret");
}
__attribute__((naked)) _Noreturn void rx_port_longjmp(uint64_t *buf)
{
    __asm__("ldp x19, x20, [x0]\n\t" "ldp x21, x22, [x0, #16]\n\t" "ldp x23, x24, [x0, #32]\n\t" "ldp x25, x26, [x0, #48]\n\t"
            "ldp x27, x28, [x0, #64]\n\t" "ldp x29, x30, [x0, #80]\n\t" "ldr x1, [x0, #96]\n\t" "mov sp, x1\n\t"
            "ldp d8, d9, [x0, #112]\n\t" "ldp d10, d11, [x0, #128]\n\t" "ldp d12, d13, [x0, #144]\n\t" "ldp d14, d15, [x0, #160]\n\t"
            "mov w0, #1\n\t" "ret");
}
#endif

/* ---- pool ----------------------------------------------------------------------------------- */

/* Items are few and held for long compared to the few instructions the lock is held for, so spinning is
 * fine. make and drop run outside of it. */
struct rx_pool {
    void *(*make)(void *user);
    void (*drop)(void *item);
    void  *user;
    size_t n, keep;
    bool   locked;
    void  *items[];
};

static void lock(rx_pool *p) { while (__atomic_test_and_set(&p->locked, __ATOMIC_ACQUIRE)) RX_PAUSE(); }
static void unlock(rx_pool *p) { __atomic_clear(&p->locked, __ATOMIC_RELEASE); }

rx_pool *rx_pool_new(void *(*make)(void *user), void (*drop)(void *item), void *user, size_t keep)
{
    if (!keep) keep = 64;
    if (keep > SIZE_MAX / 4 / sizeof(void *)) return NULL;
    rx_pool *p = calloc(1, sizeof *p + keep * sizeof(void *));
    if (!p) return NULL;
    p->make = make;
    p->drop = drop;
    p->user = user;
    p->keep = keep;
    return p;
}

void rx_pool_free(rx_pool *p)
{
    if (!p) return;
    while (p->n) p->drop(p->items[--p->n]);
    free(p);
}

void *rx_pool_get(rx_pool *p)
{
    void *item = NULL;
    lock(p);
    if (p->n) item = p->items[--p->n];
    unlock(p);
    return item ? item : p->make(p->user);
}

void rx_pool_put(rx_pool *p, void *item)
{
    if (!item) return;
    lock(p);
    bool room = p->n < p->keep;
    if (room) p->items[p->n++] = item;
    unlock(p);
    if (!room) p->drop(item);
}

static void *make_cache(void *re) { return rx_cache_new(re); }
static void drop_cache(void *c) { rx_cache_free(c); }
rx_pool *rx_cache_pool(const rx_regex *re, size_t keep) { return rx_pool_new(make_cache, drop_cache, (void *)(uintptr_t)re, keep); }

/* ---- lazy ----------------------------------------------------------------------------------- */

void *rx_once(void **slot, void *(*make)(void *user), void (*drop)(void *item), void *user)
{
    void *item = __atomic_load_n(slot, __ATOMIC_ACQUIRE), *winner = NULL;
    if (RX_LIKELY(item != NULL)) return item;
    if (!(item = make(user))) return NULL;
    /* threads may race to make it; the first to finish wins and the others drop theirs */
    if (__atomic_compare_exchange_n(slot, &winner, item, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return item;
    drop(item);
    return winner;
}

static void *make_lazy(void *user)
{
    const rx_lazy *l = user;
    rx_options o = {.flags = l->flags};
    rx_regex *re;
    return rx_compile(l->pattern, strlen(l->pattern), &o, &re, NULL) == RX_OK ? re : NULL;
}
static void drop_regex(void *re) { rx_free(re); }
const rx_regex *rx_lazy_get(rx_lazy *lazy) { return rx_once(&lazy->re, make_lazy, drop_regex, lazy); }

/* ---- printing ------------------------------------------------------------------------------- */

size_t rx_vformat(char *restrict out, size_t cap, const char *restrict fmt, va_list ap)
{
    size_t n = 0;
    for (; *fmt && n < cap; fmt++) {
        if (*fmt != '%') { out[n++] = *fmt; continue; }
        char tmp[24];
        const char *s = tmp + sizeof tmp;
        size_t len = 0, width = 0, most = SIZE_MAX;
        const bool zero = *++fmt == '0';
        while (*fmt >= '0' && *fmt <= '9') width = 10 * width + (size_t)(*fmt++ - '0');
        if (*fmt == '*') { width = (size_t)va_arg(ap, int); fmt++; }
        if (*fmt == '.') { most = (size_t)va_arg(ap, int); fmt += 2; }          /* only as .* */
        const bool wide = *fmt == 'z';
        if (wide) fmt++;
        switch (*fmt) {
        case 's': s = va_arg(ap, const char *); while (len < most && s[len]) len++; break;
        case 'c': tmp[0] = (char)va_arg(ap, int); s = tmp; len = 1; break;
        case '%': s = "%"; len = 1; break;
        default: {                              /* u x X o */
            uint64_t v = wide ? va_arg(ap, size_t) : va_arg(ap, unsigned);
            const unsigned base = *fmt == 'u' ? 10 : *fmt == 'o' ? 8 : 16;
            char *t = tmp + sizeof tmp;
            do *--t = (*fmt == 'X' ? "0123456789ABCDEF" : "0123456789abcdef")[v % base]; while (v /= base);
            s = t;
            len = (size_t)(tmp + sizeof tmp - t);
        } }
        for (; width > len && n < cap; width--) out[n++] = zero ? '0' : ' ';
        for (size_t i = 0; i < len && n < cap; i++) out[n++] = s[i];
    }
    return n;
}

static RX_PRINTF(2, 3) bool putf(rx_buf *b, const char *fmt, ...)
{
    char tmp[32];
    va_list ap;
    va_start(ap, fmt);
    const size_t n = rx_vformat(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    return rx_buf_put(b, tmp, n);
}

/* What stands after the \ for the characters that have such an escape; 0 for the others. */
static char escape_of(uint32_t c)
{
    static const char from[] = "\t\r\n'\"\\", to[] = "trn'\"\\";
    const char *p = c && c < 0x80 ? strchr(from, (int)c) : NULL;
    return p ? to[p - from] : 0;
}

bool rx_show_byte(uint8_t b, rx_buf *out)
{
    const char e = escape_of(b);
    if (e) return putf(out, "\\%c", e);
    if (b == ' ') return putf(out, "' '");
    return b > 0x20 && b < 0x7F ? putf(out, "%c", b) : putf(out, "\\x%02X", b);
}

/* As Rust's char::escape_debug has it (1.101, compared for every codepoint): marks that combine with what is before
 * them, but not the halfwidth Katakana ones, which take up space; the general categories C and Z but for the space;
 * and what is invisible by default, such as the Hangul fillers. */
static bool is_hidden(uint32_t c)
{
    if (c < 0x7F) return c < 0x20;
    if (!rx_uni_has_set(rx_uni_other) || !rx_uni_has_set(rx_uni_extend)) return true;           /* no telling */
    if (c == 0xFF9E || c == 0xFF9F) return false;
    return rx_uni_in_set(rx_uni_other, c) || rx_uni_in_set(rx_uni_separator, c) || rx_uni_in_set(rx_uni_extend, c) || rx_uni_in_set(rx_uni_ignorable, c);
}

bool rx_show_bytes(const void *bytes, size_t len, rx_buf *out)
{
    const uint8_t *b = bytes;
    bool ok = rx_buf_put(out, "\"", 1);
    for (size_t i = 0, k; ok && i < len; i += k) {
        uint32_t c = 0;
        k = rx_utf8_decode(b + i, len - i, &c);
        const char e = k ? escape_of(c) : 0;
        if (!k) { k = 1; ok = putf(out, "\\x%02x", b[i]); }
        else if (e) ok = putf(out, "\\%c", e);
        else if (!c) ok = rx_buf_put(out, "\\0", 2);
        else if (c < 0x1A || c == 0x7F) ok = putf(out, "\\x%02x", c);
        else if (is_hidden(c)) ok = putf(out, "\\u{%x}", c);
        else ok = rx_buf_put(out, b + i, k);
    }
    return ok && rx_buf_put(out, "\"", 1);
}

/* ---- messages ------------------------------------------------------------------------------- */

#if RX_WITH_LOGGING

int rx_log_max = RX_LOG_OFF;
static struct { rx_logger fn; void *user; } logger;

bool rx_set_logger(rx_logger fn, void *user, rx_log_level level)
{
    __atomic_store_n(&rx_log_max, RX_LOG_OFF, __ATOMIC_RELEASE);
    logger.fn = fn;
    logger.user = user;
    __atomic_store_n(&rx_log_max, fn ? (int)level : RX_LOG_OFF, __ATOMIC_RELEASE);
    return true;
}

void rx_log(rx_log_level level, const char *fmt, ...)
{
    char text[1200];
    va_list ap;
    va_start(ap, fmt);
    text[rx_vformat(text, sizeof text - 1, fmt, ap)] = 0;
    va_end(ap);
    logger.fn(logger.user, level, text);
}

#else
bool rx_set_logger(rx_logger fn, void *user, rx_log_level level) { (void)fn; (void)user; (void)level; return false; }
#endif
