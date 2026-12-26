/* What to build in. Everything is by default, but for logging. To leave something out, compile with -DNAME=0, the
 * library and whatever includes its headers alike:  build.ps1 -Name small -Define RX_WITH_UNICODE=0,...
 * These are the counterparts of the Cargo features of the crates. */
#ifndef RX_CONFIG_H
#define RX_CONFIG_H

/* Unicode tables. A pattern that needs one that is not there does not compile; (?-u) never needs any. */
#ifndef RX_WITH_UNICODE
#define RX_WITH_UNICODE 1               /* the default for all of these: */
#endif
#ifndef RX_WITH_UNICODE_AGE
#define RX_WITH_UNICODE_AGE RX_WITH_UNICODE             /* \p{age=6.0} */
#endif
#ifndef RX_WITH_UNICODE_BOOL
#define RX_WITH_UNICODE_BOOL RX_WITH_UNICODE            /* \p{Alphabetic}, \p{Emoji} and so on */
#endif
#ifndef RX_WITH_UNICODE_CASE
#define RX_WITH_UNICODE_CASE RX_WITH_UNICODE            /* (?i) */
#endif
#ifndef RX_WITH_UNICODE_GENCAT
#define RX_WITH_UNICODE_GENCAT RX_WITH_UNICODE          /* \p{Letter}, \pN */
#endif
#ifndef RX_WITH_UNICODE_PERL
#define RX_WITH_UNICODE_PERL RX_WITH_UNICODE            /* \w \d \s; the last two also come with GENCAT and BOOL */
#endif
#ifndef RX_WITH_UNICODE_SCRIPT
#define RX_WITH_UNICODE_SCRIPT RX_WITH_UNICODE          /* \p{Greek}, \p{scx=Greek} */
#endif
#ifndef RX_WITH_UNICODE_SEGMENT
#define RX_WITH_UNICODE_SEGMENT RX_WITH_UNICODE         /* \p{gcb=..}, \p{wb=..}, \p{sb=..} */
#endif
#ifndef RX_WITH_UNICODE_WORD_BOUNDARY
#define RX_WITH_UNICODE_WORD_BOUNDARY RX_WITH_UNICODE   /* \b */
#endif

/* Engines. The Pike VM is always there and can do everything, so leaving these out only costs speed. What
 * rx_automata.h declares for one goes with it. */
#ifndef RX_WITH_ENGINES
#define RX_WITH_ENGINES 1               /* the default for all of these: */
#endif
#ifndef RX_WITH_LAZY_DFA
#define RX_WITH_LAZY_DFA RX_WITH_ENGINES                /* rx_hybrid. Without it, small DFAs are worked out in full */
#endif
#ifndef RX_WITH_FULL_DFA
#define RX_WITH_FULL_DFA RX_WITH_ENGINES                /* rx_table */
#endif
#ifndef RX_WITH_ONEPASS
#define RX_WITH_ONEPASS RX_WITH_ENGINES
#endif
#ifndef RX_WITH_BACKTRACK
#define RX_WITH_BACKTRACK RX_WITH_ENGINES
#endif
#ifndef RX_WITH_PREFILTER
#define RX_WITH_PREFILTER RX_WITH_ENGINES               /* literal searches with SIMD, and the strategies that use them */
#endif

/* Many matches at once for patterns of simple shapes, in rx_next_batch. Without it that is there, but finds one after the other. */
#ifndef RX_WITH_BATCH
#define RX_WITH_BATCH RX_WITH_ENGINES
#endif

/* Several threads in rx_team_find: those of Windows, or pthreads elsewhere. Without this it uses the calling one. */
#ifndef RX_WITH_THREADS
#if defined RX_WITH_STD && !RX_WITH_STD
#define RX_WITH_THREADS 0
#else
#define RX_WITH_THREADS 1
#endif
#endif

/* Vectors: SSE on x86-64, NEON on 64-bit ARM. Without them, as on other processors, there is plain C in their place, and RX_WITH_BATCH and
 * the search for several literals at once are left out. */
#ifndef RX_WITH_SIMD
#define RX_WITH_SIMD 1
#endif
/* AVX2 for that and for searches for literals, where the processor has it; that is found out at run time. */
#if !RX_WITH_SIMD || !defined __x86_64__
#undef RX_WITH_AVX2
#define RX_WITH_AVX2 0
#elif !defined RX_WITH_AVX2
#define RX_WITH_AVX2 1
#endif

/* Messages about what the library decides and does, for rx_set_logger. Without this they cost nothing. */
#ifndef RX_WITH_LOGGING
#define RX_WITH_LOGGING 0
#endif

/* 0: use nothing of the C library but memcpy, memmove, memset and memcmp, which GCC expects everywhere. Memory
 * then comes from three functions that you provide; what the headers say to free() goes to the last:
 *     void *rx_port_malloc(size_t n);  void *rx_port_realloc(void *p, size_t n);  void rx_port_free(void *p); */
#ifndef RX_WITH_STD
#define RX_WITH_STD 1
#endif

#endif
