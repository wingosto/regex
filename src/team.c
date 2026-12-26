/* rx_team_find: all matches of one large text, by several threads.
 *
 * The text is cut into pieces. Each thread takes the next one and searches it as if no match went across its start: a guess, and
 * nearly always right. Then it waits for its turn, which is when it is known where the search really is after the piece before. If
 * that is past the start, it searches from there until it is where its guess was at some point; from there on both are the same. So
 * a wrong guess costs time and nothing else. The same goes for what a guess cannot tell, such as whether a quote is ever closed:
 * it stops there, and the rest is done when it is its turn. */
#if defined __linux__ && !defined _GNU_SOURCE
#define _GNU_SOURCE                     /* sched_getaffinity */
#elif defined __APPLE__ && !defined _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE                /* _SC_NPROCESSORS_ONLN: with _POSIX_C_SOURCE alone it is not there */
#elif !defined _WIN32 && !defined __linux__ && !defined __APPLE__ && !defined _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "rx_int.h"

struct worker;
#if RX_WITH_THREADS && defined _WIN32 && !defined RX_PTHREADS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
typedef SRWLOCK mutex;
typedef CONDITION_VARIABLE cond;
typedef HANDLE thread;
static void start_sync(mutex *m, cond *a, cond *b) { InitializeSRWLock(m); InitializeConditionVariable(a); InitializeConditionVariable(b); }
static void end_sync(mutex *m, cond *a, cond *b) { (void)m; (void)a; (void)b; }
static void lock(mutex *m) { AcquireSRWLockExclusive(m); }
static void unlock(mutex *m) { ReleaseSRWLockExclusive(m); }
static void wait_for(cond *c, mutex *m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }
static void wake_one(cond *c) { WakeConditionVariable(c); }
static void wake_all(cond *c) { WakeAllConditionVariable(c); }
static void live(struct worker *w);
static unsigned __stdcall entry(void *w) { live(w); return 0; }
static bool start(thread *t, struct worker *w) { *t = (HANDLE)_beginthreadex(NULL, 0, entry, w, 0, NULL); return *t != NULL; }
static void join(thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
static size_t processors(void)
{
    DWORD_PTR mine, all;
    return GetProcessAffinityMask(GetCurrentProcess(), &mine, &all) && mine ? (size_t)__builtin_popcountll(mine) : 1;
}
#elif RX_WITH_THREADS
#include <pthread.h>
#include <unistd.h>
#ifdef __linux__
#include <sched.h>
#endif
typedef pthread_mutex_t mutex;
typedef pthread_cond_t cond;
typedef pthread_t thread;
static void start_sync(mutex *m, cond *a, cond *b) { pthread_mutex_init(m, NULL); pthread_cond_init(a, NULL); pthread_cond_init(b, NULL); }
static void end_sync(mutex *m, cond *a, cond *b) { pthread_mutex_destroy(m); pthread_cond_destroy(a); pthread_cond_destroy(b); }
static void lock(mutex *m) { pthread_mutex_lock(m); }
static void unlock(mutex *m) { pthread_mutex_unlock(m); }
static void wait_for(cond *c, mutex *m) { pthread_cond_wait(c, m); }
static void wake_one(cond *c) { pthread_cond_signal(c); }
static void wake_all(cond *c) { pthread_cond_broadcast(c); }
static void live(struct worker *w);
static void *entry(void *w) { live(w); return NULL; }
static bool start(thread *t, struct worker *w) { return !pthread_create(t, NULL, entry, w); }
static void join(thread t) { pthread_join(t, NULL); }
static size_t processors(void)
{
#ifdef CPU_COUNT                        /* Linux, unless something included a header before _GNU_SOURCE was defined above */
    cpu_set_t mine;                     /* those that this process may use; fails if there are more than 1024 */
    if (!sched_getaffinity(0, sizeof mine, &mine)) return (size_t)CPU_COUNT(&mine);
#endif
#ifdef _SC_NPROCESSORS_ONLN
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (size_t)n : 1;
#else
    return 4;
#endif
}
#endif

enum { MOST_THREADS = 256, WORTH_IT = 1 << 16, SMALLEST = 1 << 15, LARGEST = 1 << 18, MANY = 256, FEW = 64, SPIN = 2000 };

/* What a guess found: all matches that start before `to`, or, if whole, before the end of the piece; then the search is at `to`. */
typedef struct { rx_match *v; size_t n, room, from, to; bool whole; } found;
typedef struct worker {
    rx_team  *t;
    rx_cache *c;
    found     as_is, inside;
#if RX_WITH_THREADS
    thread    th;
#endif
    char      apart[64];
} worker;

struct rx_team {
    const rx_regex *re;
    const rx_batch *q;
    size_t   nthreads, piece, look;     /* piece 0: by the length of the text. look 0: this pattern takes one thread */
    bool     both;                      /* also guess that a piece starts within quotes */
    /* the text at hand */
    const uint8_t *hay;
    size_t   len, size, npieces;
    rx_team_fn *fn;
    void    *user;
#if RX_WITH_THREADS
    mutex    m;
    cond     go, turn;
    unsigned job, inside;               /* inside: how many threads are at work on this one, but for the caller */
    bool     open, stop;
#endif
    char     apart1[64];
    size_t   next;                      /* the piece to be taken next */
    char     apart2[64];
    size_t   done, sleepers;            /* so many pieces are through, and then: */
    size_t   pos, count;                /* the search is at pos, or none starts before it; so many matches before that */
    char     apart3[64];
    worker   w[];
};

/* ---- searching a piece ---------------------------------------------------------------------- */

#if RX_WITH_THREADS
static bool member(const uint8_t *set, uint8_t b) { return b >= 0x80 || (set[b & 15] >> (b >> 4) & 1); }
/* BATCH_CHAIN, where matches can be long: could one that starts before stop, or an attempt at one, come as far as win? Then a search that ends there
 * may find something else, and only one that goes on to the end will do. */
static bool spans(const rx_team *t, size_t stop, size_t win)
{
    if (t->q->kind != BATCH_CHAIN || !t->q->chain->open || win == t->len) return false;
    while (stop < win && member(t->q->chain->all, t->hay[stop])) stop++;
    return stop == win;
}
/* A search from `at` up to win < len found nothing: could there be a match that starts before `stop` and ends past win? */
static bool pending(const rx_team *t, size_t at, size_t stop, size_t win)
{
    const rx_batch *const q = t->q;
    if (q->kind == BATCH_BETWEEN) return at < stop && memchr(t->hay + at, q->open, stop - at);
    if (q->kind != BATCH_PAIR && !(q->kind == BATCH_PHRASE && q->close != 0xFF)) return false;      /* of runs, something would have been found; the others are short */
    size_t i = q->kind == BATCH_PAIR ? stop : stop + 3 * BATCH_WORD_LEN;        /* the words of a phrase may have other bytes */
    while (i < win && (member(q->set[0], t->hay[i]) || t->hay[i] == q->close)) i++;
    return i + 3 >= win;
}
/* Whether m might be another one if the search did not end at win, which can be within a character. */
static bool cut(const rx_team *t, const rx_match *m, size_t win) { return win < t->len && m->end + 3 >= win; }

static bool make_room(found *f)
{
    if (f->room - f->n >= MANY) return true;
    const size_t room = f->room ? 2 * f->room : 16 * MANY;
    rx_match *const v = room > SIZE_MAX / sizeof *v ? NULL : realloc(f->v, room * sizeof *v);
    if (!v) return false;
    f->v = v;
    f->room = room;
    return true;
}
/* If there is no memory, that too is something that has to wait for its turn. */
static void guess(const rx_team *t, rx_cache *c, size_t at, size_t stop, found *f)
{
    const size_t win = t->len - stop > t->look ? stop + t->look : t->len;
    rx_iter it = rx_iter_of(t->hay, t->len);
    it.in.start = f->from = f->to = at;
    it.in.end = win;
    f->n = 0;
    f->whole = false;
    if (spans(t, stop, win)) return;
    while (f->to < stop) {
        if (!make_room(f)) return;
        rx_match *const m = f->v + f->n;
        const size_t k = rx_next_batch(t->re, c, &it, m, MANY, NULL, 0);
        if (!k) { if (win < t->len && pending(t, f->to, stop, win)) return; break; }
        if (m[k - 1].start < stop && !cut(t, &m[k - 1], win)) { f->n += k; f->to = m[k - 1].end; continue; }
        for (size_t i = 0; i < k && m[i].start < stop; i++) {
            if (cut(t, &m[i], win)) return;
            f->n++;
            f->to = m[i].end;
        }
        break;
    }
    f->whole = true;
}

/* Whether the search, being at `at`, will find what f has from *i on. */
static bool agrees(const found *f, size_t at, size_t *i)
{
    while (*i < f->n && f->v[*i].start < at) ++*i;
    return (*i ? f->v[*i - 1].end : f->from) <= at;
}
static void hand_over(const rx_team *t, size_t *count, const rx_match *m, size_t n)
{
    if (n && t->fn) t->fn(t->user, *count, m, n);
    *count += n;
}
/* The search itself, by the one whose turn it is: from `at` until it agrees with f (if not NULL), from *i on, or is past stop.
 * Returns where it is then. It looks far ahead only for one match at a time, and what it finds there is not looked for again. */
static size_t follow(const rx_team *t, rx_cache *c, size_t at, size_t stop, const found *f, size_t *i, size_t *count)
{
    const size_t win = t->len - stop > t->look ? stop + t->look : t->len;
    const bool blind = spans(t, stop, win);
    rx_match m[FEW];
    while (at < stop && !(f && agrees(f, at, i))) {
        rx_iter it = rx_iter_of(t->hay, t->len);
        it.in.start = at;
        it.in.end = win;
        size_t n = 0;
        const size_t k = blind ? 0 : rx_next_batch(t->re, c, &it, m, FEW, NULL, 0);
        while (n < k && m[n].start < stop && !cut(t, &m[n], win)) {
            at = m[n++].end;
            if (f && agrees(f, at, i)) break;
        }
        hand_over(t, count, m, n);
        if (n) continue;
        if (k ? m[0].start >= stop : !blind && (win == t->len || !pending(t, at, stop, win))) break;
        it.in.start = at;
        it.in.end = t->len;
        if (!rx_next_batch(t->re, c, &it, m, 1, NULL, 0)) return t->len;
        if (m[0].start >= stop) return m[0].start;
        hand_over(t, count, m, 1);
        at = m[0].end;
    }
    return at;
}

static size_t border(const rx_team *t, size_t k)
{
    if (!k) return 0;
    if (k >= t->npieces) return t->len;
    size_t at = k * t->size;
    const size_t most = t->size / 2 < 4096 ? t->size / 2 : 4096, n = t->len - at < most ? t->len - at : most;
    const uint8_t *const line = memchr(t->hay + at, '\n', n);       /* few matches go past the end of a line */
    if (line) return (size_t)(line - t->hay) + 1;
    for (const size_t to = at + (n < 3 ? n : 3); at < to && (t->hay[at] & 0xC0) == 0x80;) at++;
    return at;
}

static void wait_turn(rx_team *t, size_t k)
{
    for (int i = 0; i < SPIN; i++) {
        if (__atomic_load_n(&t->done, __ATOMIC_ACQUIRE) == k) return;
        RX_PAUSE();
    }
    lock(&t->m);
    __atomic_add_fetch(&t->sleepers, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&t->done, __ATOMIC_SEQ_CST) != k) wait_for(&t->turn, &t->m);
    __atomic_sub_fetch(&t->sleepers, 1, __ATOMIC_SEQ_CST);
    unlock(&t->m);
}
static void next_turn(rx_team *t, size_t pos, size_t count)
{
    t->count = count;
    __atomic_store_n(&t->pos, pos, __ATOMIC_RELAXED);
    __atomic_add_fetch(&t->done, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&t->sleepers, __ATOMIC_SEQ_CST)) { lock(&t->m); wake_all(&t->turn); unlock(&t->m); }
}

static void work(rx_team *t, worker *w)
{
    for (;;) {
        const size_t k = __atomic_fetch_add(&t->next, 1, __ATOMIC_RELAXED);
        if (k >= t->npieces) return;
        const size_t from = border(t, k), stop = border(t, k + 1);
        found *f = &w->as_is, *const in = &w->inside;
        const bool through = __atomic_load_n(&t->pos, __ATOMIC_RELAXED) >= stop && from < stop;     /* it only ever grows */
        bool two = false;
        if (!through) {
            guess(t, w->c, from, stop, f);
            const uint8_t *const p = k && t->both ? memchr(t->hay + from, t->q->close, stop - from) : NULL;
            if (p) { two = true; guess(t, w->c, (size_t)(p - t->hay) + 1, stop, in); }
        }
        wait_turn(t, k);
        size_t at = t->pos, count = t->count, i = 0;
        if (through || (at >= stop && from < stop)) { next_turn(t, at, count); continue; }
        bool same = at <= from;
        if (!same) {
            size_t j = 0;
            if (two && agrees(in, at, &j)) { f = in; i = j; }
            at = follow(t, w->c, at, stop, f, &i, &count);
            same = at < stop && agrees(f, at, &i);
        }
        size_t n = 0;
        const size_t first = count;
        if (same) {
            n = f->n - i;
            count += n;
            if (n || at < f->to) at = f->to;
            if (!f->whole) at = follow(t, w->c, at, stop, NULL, NULL, &count);
        }
        next_turn(t, at, count);
        if (n && t->fn) t->fn(t->user, first, f->v + i, n);         /* while others go on */
    }
}

static void live(worker *w)
{
    rx_team *const t = w->t;
    for (unsigned seen = 0;;) {
        for (int i = 0; i < SPIN && __atomic_load_n(&t->job, __ATOMIC_RELAXED) == seen; i++) RX_PAUSE();
        lock(&t->m);
        while (t->job == seen) wait_for(&t->go, &t->m);
        seen = t->job;
        const bool stop = t->stop, in = t->open;            /* not open: it was done before this one woke up */
        t->inside += in;
        unlock(&t->m);
        if (stop) return;
        if (!in) continue;
        work(t, w);
        lock(&t->m);
        if (!--t->inside) wake_all(&t->turn);
        unlock(&t->m);
    }
}
#endif

/* ---- the team ------------------------------------------------------------------------------- */

void rx_team_tune(rx_team *t, size_t piece, size_t look)
{
    t->piece = piece;
    if (t->look) t->look = look > rx_reach(t->re) ? look : rx_reach(t->re);
}

static void drop(rx_team *t, size_t n)
{
    for (size_t i = 0; i < n; i++) { rx_cache_free(t->w[i].c); free(t->w[i].as_is.v); free(t->w[i].inside.v); }
    free(t);
}
rx_team *rx_team_new(const rx_regex *re, size_t threads)
{
#if RX_WITH_THREADS
    if (!threads) threads = processors();
#endif
    if (!RX_WITH_THREADS || !threads || !rx_reach(re)) threads = 1;
    if (threads > MOST_THREADS) threads = MOST_THREADS;
    rx_team *const t = calloc(1, sizeof *t + threads * sizeof(worker));
    if (!t) return NULL;
    t->re = re;
    t->q = rx_batch_of(re);
    t->look = rx_reach(re) ? 4096 : 0;
    t->both = t->q->kind == BATCH_BETWEEN && t->q->open == t->q->close && !(t->q->set[0][0] >> 2 & 1);     /* with spaces, the text between two could be another */
    for (size_t i = 0; i < threads; i++) {
        t->w[i].t = t;
        if (!(t->w[i].c = rx_cache_new(re))) { drop(t, i); return NULL; }
    }
    t->nthreads = 1;
#if RX_WITH_THREADS
    start_sync(&t->m, &t->go, &t->turn);
    while (t->nthreads < threads && start(&t->w[t->nthreads].th, &t->w[t->nthreads])) t->nthreads++;
    for (size_t i = t->nthreads; i < threads; i++) { rx_cache_free(t->w[i].c); t->w[i].c = NULL; }
#endif
    RX_DEBUG("a team of %zu threads", t->nthreads);
    return t;
}
void rx_team_free(rx_team *t)
{
    if (!t) return;
#if RX_WITH_THREADS
    lock(&t->m);
    t->stop = true;
    t->open = false;
    __atomic_add_fetch(&t->job, 1, __ATOMIC_RELAXED);
    wake_all(&t->go);
    unlock(&t->m);
    for (size_t i = 1; i < t->nthreads; i++) join(t->w[i].th);
    end_sync(&t->m, &t->go, &t->turn);
#endif
    drop(t, t->nthreads);
}
size_t rx_team_threads(const rx_team *t) { return t->nthreads; }

static size_t alone(const rx_team *t, const void *hay, size_t len, rx_team_fn *fn, void *user)
{
    rx_match m[MANY];
    rx_iter it = rx_iter_of(hay, len);
    size_t count = 0;
    for (size_t k; (k = rx_next_batch(t->re, t->w[0].c, &it, m, MANY, NULL, 0)); count += k) if (fn) fn(user, count, m, k);
    return count;
}

size_t rx_team_find(rx_team *t, const void *hay, size_t len, rx_team_fn *fn, void *user)
{
#if RX_WITH_THREADS
    size_t size = t->piece;
    if (!size) {
        size = len < WORTH_IT ? len : len / (4 * t->nthreads);
        size = size < SMALLEST ? SMALLEST : size > LARGEST ? LARGEST : size;
    }
    if (t->nthreads > 1 && len > size && (t->piece || len >= WORTH_IT)) {
        lock(&t->m);
        t->hay = hay; t->len = len; t->fn = fn; t->user = user;
        t->size = size;
        t->npieces = len / size + (len % size != 0);
        t->next = t->done = t->pos = t->count = 0;
        t->open = true;
        __atomic_add_fetch(&t->job, 1, __ATOMIC_RELAXED);
        if (t->npieces >= t->nthreads) wake_all(&t->go);
        else for (size_t i = 1; i < t->npieces; i++) wake_one(&t->go);
        unlock(&t->m);
        work(t, &t->w[0]);
        lock(&t->m);
        t->open = false;
        while (t->inside) wait_for(&t->turn, &t->m);
        unlock(&t->m);
        return t->count;
    }
#endif
    return alone(t, hay, len, fn, user);
}
