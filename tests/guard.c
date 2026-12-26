/* A memory checker that needs nothing from the compiler, as MinGW has no AddressSanitizer (build.ps1 -Guard, cmake -DRX_GUARD=ON): every
 * allocation ends where an inaccessible page begins, new memory is filled with garbage, and freed memory can no
 * longer be touched. So reading or writing past an end, or after a free, stops the program there and
 * then, with the address to give to addr2line. Writing before a block is only noticed on free.
 * Linux allows a process 65530 mappings, and each allocation needs two: the tests need more (sysctl vm.max_map_count=1000000). */
#if defined __linux__ && !defined _GNU_SOURCE
#define _GNU_SOURCE
#elif defined __APPLE__ && !defined _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { HEAD = 32, KEEP = 4096 };
#define MARK 0xA110C8EDBEEFu
typedef struct { uint64_t mark; size_t size; uint8_t *base; uint64_t mark2; } head;

void *guard_malloc(size_t n);
void *guard_calloc(size_t n, size_t size);
void *guard_realloc(void *p, size_t n);
void  guard_free(void *p);
long  guard_live(void);

/* ---- the system ----------------------------------------------------------------------------- */

/* os_page: how long a page is. os_take: n bytes to use and then a page that nobody may touch. os_shut: nobody may touch the n
 * bytes any more, and the memory goes back, but the addresses stay taken. os_drop: those too. os_watch: say where it was that something went wrong. */
#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static LONG CALLBACK report(EXCEPTION_POINTERS *e)
{
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && r->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION
        && r->ExceptionCode != EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t base = (uintptr_t)GetModuleHandleW(NULL), pref = 0x140000000u;
    void *pc[24];
    USHORT n = CaptureStackBackTrace(0, 24, pc, NULL);
    printf("GUARD: exception %lX, data address %p, at 0x%llx; stack:", r->ExceptionCode,
           r->NumberParameters > 1 ? (void *)r->ExceptionInformation[1] : NULL, (unsigned long long)((uintptr_t)r->ExceptionAddress - base + pref));
    for (USHORT i = 0; i < n; i++) printf(" 0x%llx", (unsigned long long)((uintptr_t)pc[i] - base + pref));
    putchar('\n');
    fflush(stdout);
    ExitProcess(99);
}
static void os_watch(void) { AddVectoredExceptionHandler(1, report); }
static size_t os_page(void) { return 4096; }
static uint8_t *os_take(size_t n)
{
    uint8_t *base = VirtualAlloc(NULL, n + os_page(), MEM_RESERVE, PAGE_NOACCESS);
    if (!base || VirtualAlloc(base, n, MEM_COMMIT, PAGE_READWRITE)) return base;
    VirtualFree(base, 0, MEM_RELEASE);
    return NULL;
}
static void os_shut(uint8_t *base, size_t n) { VirtualFree(base, n, MEM_DECOMMIT); }
static void os_drop(uint8_t *base, size_t n) { (void)n; VirtualFree(base, 0, MEM_RELEASE); }

#else

#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

static void report(int sig, siginfo_t *i, void *context)
{
    (void)context;
    printf("GUARD: signal %d, address %p\n", sig, i->si_addr);      /* not allowed in a handler, strictly, but it ends here anyway */
    fflush(stdout);
    _exit(99);
}
static void os_watch(void)
{
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_sigaction = report;
    a.sa_flags = SA_SIGINFO;
    sigemptyset(&a.sa_mask);
    static const int all[] = {SIGSEGV, SIGBUS, SIGILL, SIGTRAP};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) sigaction(all[i], &a, NULL);
}
static size_t os_page(void)
{
    static size_t page;                 /* 16 KB on Apple's own processors */
    size_t n = __atomic_load_n(&page, __ATOMIC_RELAXED);
    if (!n) __atomic_store_n(&page, n = (size_t)sysconf(_SC_PAGESIZE), __ATOMIC_RELAXED);
    return n;
}
static uint8_t *os_take(size_t n)
{
    void *const base = mmap(NULL, n + os_page(), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return NULL;
    if (!mprotect((uint8_t *)base + n, os_page(), PROT_NONE)) return base;
    munmap(base, n + os_page());
    return NULL;
}
static void os_shut(uint8_t *base, size_t n)
{
    if (mmap(base, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) { printf("GUARD: cannot shut memory\n"); fflush(stdout); _exit(97); }
}
static void os_drop(uint8_t *base, size_t n) { munmap(base, n + os_page()); }

#endif

/* ---- the rest ------------------------------------------------------------------------------- */

static struct { uint8_t *base; size_t n; } freed[KEEP];         /* address space is only given back after a while */
static size_t nfreed;
static bool busy;                       /* a lock for these two */
static long live;

long guard_left = -1;
int guard_all;

static size_t pages(size_t n) { return (n + HEAD + 16 + os_page() - 1) / os_page() * os_page(); }

void *guard_malloc(size_t n)
{
    if (guard_left == 0) { if (!guard_all) guard_left = -1; return NULL; }
    if (guard_left > 0) guard_left--;
    static bool once;
    if (!__atomic_exchange_n(&once, true, __ATOMIC_ACQ_REL)) os_watch();
    size_t align = n ? n & (~n + 1) : 1;                /* sizes are multiples of what they need */
    if (align > 16) align = 16;
    if (n > SIZE_MAX / 2) return NULL;
    const size_t data = pages(n);
    uint8_t *const base = os_take(data);
    if (!base) return NULL;
    uint8_t *p = base + data - n;
    p -= (uintptr_t)p % align;
    memset(base, 0xCD, data > 1 << 20 ? 1 << 20 : data);
    head h = {MARK, n, base, MARK};
    memcpy(p - HEAD, &h, sizeof h);
    __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED);
    return p;
}

static head check(void *p)
{
    head h;
    memcpy(&h, (uint8_t *)p - HEAD, sizeof h);
    if (h.mark != MARK || h.mark2 != MARK) { printf("GUARD: the bytes before a block were overwritten\n"); fflush(stdout); __builtin_trap(); }
    return h;
}

void guard_free(void *p)
{
    if (!p) return;
    const head h = check(p);
    os_shut(h.base, pages(h.size));
    /* only one thread at a time: were two to release the same address, it could by then be another block, still in use */
    while (__atomic_test_and_set(&busy, __ATOMIC_ACQUIRE)) {}
    const size_t i = nfreed++ % KEEP, n = freed[i].n;
    uint8_t *const old = freed[i].base;
    freed[i].base = h.base;
    freed[i].n = pages(h.size);
    __atomic_clear(&busy, __ATOMIC_RELEASE);
    if (old) os_drop(old, n);
    __atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED);
}

void *guard_calloc(size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size) return NULL;
    void *p = guard_malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}

void *guard_realloc(void *p, size_t n)
{
    void *q = guard_malloc(n);
    if (q && p) { size_t old = check(p).size; memcpy(q, p, old < n ? old : n); guard_free(p); }
    return q;
}

long guard_live(void) { return __atomic_load_n(&live, __ATOMIC_RELAXED); }
