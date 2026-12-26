/* Vectors of 16 bytes, for whatever processor this is compiled for: SSE on x86-64, NEON on 64-bit ARM, and otherwise plain C, which
 * the compiler does with what there is. Also what else depends on the processor.
 *
 * V16_LOAD, V16_STORE  at any address         V16_SET1   the same byte everywhere       V16_EQ   0xFF where equal, else 0
 * V16_AND, _OR, _XOR   of all bits            V16_SUBS   a - b, but not below 0         V16_HIGH the high half of each byte in the low
 *                                                                                                one; what is above that is garbage
 * V16_BITS             the top bit of each byte, as a number                            V16_ANY  not 0 if any of these is set, for bytes
 *                                                                                                that are 0 or have it set
 * V16_FIRSTS           as V16_BITS, for the bytes that are not 80..BF
 * V16_BEFORE(prev, x, k)   the vector that begins k bytes before x
 * V16_SHUFFLE(t, i)    t[i % 16] for each byte i below 0x80, else 0. Only there if it is fast; what lives on it is left out otherwise.
 * V16_BITS4            64 bits from four vectors; only there if that is faster than one after the other */
#ifndef RX_VEC_H
#define RX_VEC_H

#include <stdint.h>
#include "rx_config.h"

#if RX_WITH_SIMD && defined __x86_64__

#if !RX_WITH_STD                        /* GCC's and clang's header would include stdlib.h for something we do not use */
#define _MM_MALLOC_H_INCLUDED
#define __MM_MALLOC_H
#endif
#include <immintrin.h>
typedef __m128i rx_v16;
#define V16_LOAD(p)     _mm_loadu_si128((const __m128i *)(const void *)(p))
#define V16_STORE(p, x) _mm_storeu_si128((__m128i *)(void *)(p), (x))
#define V16_SET1(b)     _mm_set1_epi8((char)(b))
#define V16_EQ(a, b)    _mm_cmpeq_epi8((a), (b))
#define V16_OR(a, b)    _mm_or_si128((a), (b))
#define V16_AND(a, b)   _mm_and_si128((a), (b))
#define V16_XOR(a, b)   _mm_xor_si128((a), (b))
#define V16_SUBS(a, b)  _mm_subs_epu8((a), (b))
#define V16_BITS(x)     (uint32_t)_mm_movemask_epi8(x)
#define V16_ANY(x)      V16_BITS(x)
#define V16_FIRSTS(x)   V16_BITS(_mm_cmpgt_epi8((x), _mm_set1_epi8(-65)))
#define V16_HIGH(x)     _mm_srli_epi16((x), 4)
#ifdef __SSSE3__                        /* x86-64-v2, which the build scripts ask for */
#define V16_SHUFFLE(t, i) _mm_shuffle_epi8((t), (i))
#define V16_BEFORE(prev, x, k) _mm_alignr_epi8((x), (prev), 16 - (k))
#endif

#elif RX_WITH_SIMD && defined __aarch64__ && defined __ARM_NEON && !defined __AARCH64EB__

#include <arm_neon.h>
typedef uint8x16_t rx_v16;
#define V16_LOAD(p)     vld1q_u8((const uint8_t *)(p))
#define V16_STORE(p, x) vst1q_u8((uint8_t *)(p), (x))
#define V16_SET1(b)     vdupq_n_u8((uint8_t)(b))
#define V16_EQ(a, b)    vceqq_u8((a), (b))
#define V16_OR(a, b)    vorrq_u8((a), (b))
#define V16_AND(a, b)   vandq_u8((a), (b))
#define V16_XOR(a, b)   veorq_u8((a), (b))
#define V16_SUBS(a, b)  vqsubq_u8((a), (b))
/* NEON has nothing that gathers the bits: each byte keeps the one of its place, and adding neighbours three times puts them together. */
static inline __attribute__((always_inline)) rx_v16 rx_places(rx_v16 x)
{
    static const uint8_t place[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    return vandq_u8(vcltzq_s8(vreinterpretq_s8_u8(x)), vld1q_u8(place));
}
static inline __attribute__((always_inline)) uint32_t rx_bits16(rx_v16 x)
{
    x = rx_places(x);
    x = vpaddq_u8(x, x);
    x = vpaddq_u8(x, x);
    return vgetq_lane_u16(vreinterpretq_u16_u8(vpaddq_u8(x, x)), 0);
}
static inline __attribute__((always_inline)) uint64_t rx_bits64(rx_v16 a, rx_v16 b, rx_v16 c, rx_v16 d)
{
    a = vpaddq_u8(vpaddq_u8(rx_places(a), rx_places(b)), vpaddq_u8(rx_places(c), rx_places(d)));
    return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(a, a)), 0);
}
#define V16_BITS(x)     rx_bits16(x)
#define V16_BITS4(a, b, c, d) rx_bits64((a), (b), (c), (d))
#define V16_ANY(x)      vmaxvq_u32(vreinterpretq_u32_u8(x))
#define V16_FIRSTS(x)   V16_BITS(vcgtq_s8(vreinterpretq_s8_u8(x), vdupq_n_s8(-65)))
#define V16_HIGH(x)     vshrq_n_u8((x), 4)
#define V16_SHUFFLE(t, i) vqtbl1q_u8((t), vandq_u8((i), vdupq_n_u8(0x8F)))      /* gives 0 from 16 on; free where i is known to be small */
#define V16_BEFORE(prev, x, k) vextq_u8((prev), (x), 16 - (k))

#else

typedef uint8_t rx_v16 __attribute__((vector_size(16)));
static inline rx_v16 rx_load16(const void *p) { rx_v16 x; __builtin_memcpy(&x, p, sizeof x); return x; }
static inline uint32_t rx_bits16(rx_v16 x)
{
    uint32_t r = 0;
    for (uint32_t i = 0; i < 16; i++) r |= (uint32_t)(x[i] >> 7) << i;
    return r;
}
static inline uint64_t rx_any16(rx_v16 x) { uint64_t h[2]; __builtin_memcpy(h, &x, sizeof h); return h[0] | h[1]; }
#define V16_LOAD(p)     rx_load16(p)
#define V16_STORE(p, x) do { const rx_v16 stored = (x); __builtin_memcpy((p), &stored, 16); } while (0)
#define V16_SET1(b)     ((rx_v16){0} + (uint8_t)(b))
#define V16_EQ(a, b)    ((rx_v16)((a) == (b)))
#define V16_OR(a, b)    ((a) | (b))
#define V16_AND(a, b)   ((a) & (b))
#define V16_BITS(x)     rx_bits16(x)
#define V16_ANY(x)      rx_any16(x)

#endif

/* From here to RX_AVX2_END functions may use AVX2 and what came with it. */
#if RX_WITH_AVX2
#ifdef __clang__
#define RX_AVX2_BEGIN _Pragma("clang attribute push(__attribute__((target(\"avx2,bmi,bmi2,lzcnt\"))), apply_to = function)")
#define RX_AVX2_END   _Pragma("clang attribute pop")
#else
#define RX_AVX2_BEGIN _Pragma("GCC push_options") _Pragma("GCC target(\"avx2,bmi,bmi2,lzcnt\")")
#define RX_AVX2_END   _Pragma("GCC pop_options")
#endif
#endif

/* For loops that wait for another thread: some 10 to 50 ns. ARM's yield does nothing on most processors, so others use isb as well. */
#if defined __x86_64__ || defined __i386__
#define RX_PAUSE() __builtin_ia32_pause()
#elif defined __aarch64__
#define RX_PAUSE() __asm__ volatile("isb")
#else
#define RX_PAUSE() __asm__ volatile("" ::: "memory")
#endif

#endif
