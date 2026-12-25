/* Included before everything in a -Guard build; see guard.c. */
#ifndef RX_GUARD
#define RX_GUARD
#include <stdlib.h>
void *guard_malloc(size_t n);
void *guard_calloc(size_t n, size_t size);
void *guard_realloc(void *p, size_t n);
void  guard_free(void *p);
long  guard_live(void);
extern long guard_left;                 /* so many allocations work, then one fails, or all from there on; -1: they all work */
extern int guard_all;
#define malloc  guard_malloc
#define calloc  guard_calloc
#define realloc guard_realloc
#define free    guard_free
#endif
