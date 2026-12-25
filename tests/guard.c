/* A memory checker for want of AddressSanitizer in MinGW (build.ps1 -Guard): every allocation ends
 * where an inaccessible page begins, new memory is filled with garbage, and freed memory can no
 * longer be touched. So reading or writing past an end, or after a free, stops the program there and
 * then, with the address to give to addr2line. Writing before a block is only noticed on free. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { PAGE = 4096, HEAD = 32, KEEP = 4096 };
#define MARK 0xA110C8EDBEEFu
typedef struct { uint64_t mark; size_t size; uint8_t *base; uint64_t mark2; } head;

static void *freed[KEEP];               /* address space is only given back after a while */
static LONG64 nfreed;
static LONG live;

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

long guard_left = -1;
int guard_all;

void *guard_malloc(size_t n)
{
    if (guard_left == 0) { if (!guard_all) guard_left = -1; return NULL; }
    if (guard_left > 0) guard_left--;
    static LONG once;
    if (!InterlockedExchange(&once, 1)) AddVectoredExceptionHandler(1, report);
    size_t align = n ? n & (~n + 1) : 1;                /* sizes are multiples of what they need */
    if (align > 16) align = 16;
    if (n > SIZE_MAX / 2) return NULL;
    size_t data = (n + HEAD + 16 + PAGE - 1) / PAGE * PAGE;
    uint8_t *base = VirtualAlloc(NULL, data + PAGE, MEM_RESERVE, PAGE_NOACCESS);
    if (!base || !VirtualAlloc(base, data, MEM_COMMIT, PAGE_READWRITE)) return NULL;
    uint8_t *p = base + data - n;
    p -= (uintptr_t)p % align;
    memset(base, 0xCD, data > 1 << 20 ? 1 << 20 : data);
    head h = {MARK, n, base, MARK};
    memcpy(p - HEAD, &h, sizeof h);
    InterlockedIncrement(&live);
    return p;
}

static head check(void *p)
{
    head h;
    memcpy(&h, (uint8_t *)p - HEAD, sizeof h);
    if (h.mark != MARK || h.mark2 != MARK) { printf("GUARD: the bytes before a block were overwritten\n"); fflush(stdout); __debugbreak(); ExitProcess(98); }
    return h;
}

void guard_free(void *p)
{
    if (!p) return;
    head h = check(p);
    VirtualFree(h.base, (h.size + HEAD + 16 + PAGE - 1) / PAGE * PAGE, MEM_DECOMMIT);
    /* atomic: were two threads to release the same address, it could by then be another block, still in use */
    void *const old = InterlockedExchangePointer(&freed[(uint64_t)InterlockedIncrement64(&nfreed) % KEEP], h.base);
    if (old) VirtualFree(old, 0, MEM_RELEASE);
    InterlockedDecrement(&live);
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

long guard_live(void) { return live; }
