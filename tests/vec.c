/* Every operation of src/rx_vec.h against what its description says, byte by byte. The searches are the same code on every processor, so this
 * is where one differs from the other. */
#include <stdio.h>
#include <string.h>
#include "rx_vec.h"

static int run, bad;
#define CHECK(x) do { run++; if (!(x)) { bad++; printf("FAIL vec.c:%d: %s\n", __LINE__, #x); } } while (0)

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }
/* Bytes of one kind: any, few different ones, at the borders of what matters, and nearly all the same. */
static uint8_t byte_of(uint32_t kind)
{
    static const uint8_t edge[] = {0, 1, 15, 16, 0x7F, 0x80, 0x81, 0x8F, 0x90, 0xBF, 0xC0, 0xFE, 0xFF};
    return (uint8_t)(kind == 0 ? rnd(256) : kind == 1 ? 'a' + rnd(3) : kind == 2 ? edge[rnd(sizeof edge)] : rnd(16) ? 0 : 0x80 + rnd(128));
}

#define EACH(i) for (uint32_t i = 0; i < 16; i++)
static uint32_t top_bits(const uint8_t *p) { uint32_t r = 0; EACH(i) r |= (uint32_t)(p[i] >> 7) << i; return r; }

int main(void)
{
    for (int round = 0; round < 20000; round++) {
        uint8_t room[3][40], want[16], got[40];
        for (int k = 0; k < 3; k++) { const uint32_t kind = rnd(4); for (size_t i = 0; i < sizeof room[k]; i++) room[k][i] = byte_of(kind); }
        const uint8_t *const a = room[0] + rnd(17), *const b = room[1] + rnd(17);       /* at any address */
        const rx_v16 x = V16_LOAD(a), y = V16_LOAD(b);
#define SAME(v, wanted) do { EACH(i) want[i] = (uint8_t)(wanted); V16_STORE(got, v); CHECK(!memcmp(got, want, 16)); } while (0)
        SAME(x, a[i]);
        SAME(V16_SET1(b[0]), b[0]);
        SAME(V16_EQ(x, y), a[i] == b[i] ? 0xFF : 0);
        SAME(V16_EQ(x, V16_SET1(a[5])), a[i] == a[5] ? 0xFF : 0);
        SAME(V16_OR(x, y), a[i] | b[i]);
        SAME(V16_AND(x, y), a[i] & b[i]);
        CHECK(V16_BITS(x) == top_bits(a));
        const rx_v16 tops = V16_AND(x, V16_SET1(0x80)), equal = V16_EQ(x, y);
        CHECK(!V16_ANY(tops) == !top_bits(a));
        CHECK(!V16_ANY(equal) == !V16_BITS(equal));
        /* stores 16 bytes and no more */
        const size_t at = 1 + rnd(20);
        memset(got, 0x55, sizeof got);
        V16_STORE(got + at, x);
        CHECK(got[at - 1] == 0x55 && got[at + 16] == 0x55 && !memcmp(got + at, a, 16));
#ifdef V16_SHUFFLE
        SAME(V16_XOR(x, y), a[i] ^ b[i]);
        SAME(V16_SUBS(x, y), a[i] > b[i] ? a[i] - b[i] : 0);
        SAME(V16_AND(V16_HIGH(x), V16_SET1(15)), a[i] >> 4);
        SAME(V16_SHUFFLE(x, y), b[i] < 0x80 ? a[b[i] & 15] : 0);
        SAME(V16_SHUFFLE(x, V16_AND(y, V16_SET1(15))), a[b[i] & 15]);
        SAME(V16_BEFORE(x, y, 1), i < 1 ? a[15 + i] : b[i - 1]);
        SAME(V16_BEFORE(x, y, 2), i < 2 ? a[14 + i] : b[i - 2]);
        SAME(V16_BEFORE(x, y, 3), i < 3 ? a[13 + i] : b[i - 3]);
        uint32_t firsts = 0;
        EACH(i) firsts |= (uint32_t)((a[i] & 0xC0) != 0x80) << i;
        CHECK(V16_FIRSTS(x) == firsts);
#endif
#ifdef V16_BITS4
        const uint8_t *const c = room[2];
        CHECK(V16_BITS4(x, y, V16_LOAD(c), V16_LOAD(c + 16)) == (top_bits(a) | (uint64_t)top_bits(b) << 16 | (uint64_t)top_bits(c) << 32 | (uint64_t)top_bits(c + 16) << 48));
#endif
    }
#if RX_WITH_SIMD && defined __x86_64__
    const char *const what = "SSE";
#elif RX_WITH_SIMD && defined __aarch64__ && defined __ARM_NEON
    const char *const what = "NEON";
#else
    const char *const what = "plain C";
#endif
    printf("vec: %s, %d checks, %d failed\n", what, run, bad);
    return bad != 0;
}
