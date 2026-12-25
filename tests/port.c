/* The three functions that a build with RX_WITH_STD=0 wants from whoever uses it. Here they only pass on. */
#include <stdlib.h>

void *rx_port_malloc(size_t n);
void *rx_port_realloc(void *p, size_t n);
void rx_port_free(void *p);

void *rx_port_malloc(size_t n) { return malloc(n); }
void *rx_port_realloc(void *p, size_t n) { return realloc(p, n); }
void rx_port_free(void *p) { free(p); }
