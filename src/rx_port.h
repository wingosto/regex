/* What the library needs from its surroundings: the C library or, with RX_WITH_STD=0, next to nothing. */
#ifndef RX_PORT_H
#define RX_PORT_H

#include <stdarg.h>
#include "rx.h"

#if RX_WITH_STD

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
typedef jmp_buf rx_jmp;
#define rx_longjmp(buf) longjmp((buf), 1)
/* Win64's longjmp unwinds the stack by its exception tables, up to the frame that setjmp noted. What
 * GCC passes for that need not be what the unwinder calls the frame, and then it runs off the stack.
 * Without a frame longjmp just restores the registers, which is all there is to do in C. */
#if defined(_WIN64) && defined(__MINGW32__)
#define rx_setjmp(buf) _setjmp((buf), NULL)
#else
#define rx_setjmp(buf) setjmp(buf)
#endif

#else

/* The built-in one must not jump within a function, which is why rx_fail and rx_rethrow are never inlined. */
#if defined __clang__ && defined __aarch64__    /* clang has none for ARM; these are in util.c */
typedef uint64_t rx_jmp[22];
int rx_port_setjmp(uint64_t *buf) __attribute__((returns_twice));
_Noreturn void rx_port_longjmp(uint64_t *buf);
#define rx_setjmp(buf) rx_port_setjmp(buf)
#define rx_longjmp(buf) rx_port_longjmp(buf)
#else
typedef void *rx_jmp[5];
#define rx_setjmp(buf) __builtin_setjmp(buf)
#define rx_longjmp(buf) __builtin_longjmp((buf), 1)
#endif

/* in brackets, as Apple has macros of these names */
void *(memcpy)(void *restrict to, const void *restrict from, size_t n);
void *(memmove)(void *to, const void *from, size_t n);
void *(memset)(void *p, int c, size_t n);
int (memcmp)(const void *a, const void *b, size_t n);
void *rx_port_malloc(size_t n);
void *rx_port_realloc(void *p, size_t n);
void rx_port_free(void *p);
static inline void *rx_port_calloc(size_t n, size_t size)
{
    void *p = size && n > SIZE_MAX / size ? NULL : rx_port_malloc(n * size);
    return p ? memset(p, 0, n * size) : NULL;
}
static inline size_t rx_port_strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static inline int rx_port_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
static inline const char *rx_port_strchr(const char *s, int c)
{
    for (;; s++) { if (*s == (char)c) return s; if (!*s) return NULL; }
}
static inline const void *rx_port_memchr(const void *p, int c, size_t n)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) if (b[i] == (unsigned char)c) return b + i;
    return NULL;
}
#define malloc  rx_port_malloc
#define realloc rx_port_realloc
#define calloc  rx_port_calloc
#define free    rx_port_free
#define strlen  rx_port_strlen
#define strcmp  rx_port_strcmp
#define strchr  rx_port_strchr
#define memchr  rx_port_memchr

#endif

/* As vsnprintf, for %c %s %u %x %X %o %zu %%, with width and precision; returns what it wrote, without a NUL. */
#if defined(__GNUC__) && !defined(__clang__)
#define RX_PRINTF(f, a) __attribute__((format(gnu_printf, f, a)))
#else
#define RX_PRINTF(f, a) __attribute__((format(printf, f, a)))
#endif
size_t rx_vformat(char *restrict out, size_t cap, const char *restrict fmt, va_list ap);

#endif
