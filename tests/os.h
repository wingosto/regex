/* What the tests and measurements need from the system. */
#ifndef RX_TEST_OS_H
#define RX_TEST_OS_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static inline double now(void)          /* milliseconds */
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1e3 / (double)f.QuadPart;
}
typedef HANDLE os_thread;
#define OS_THREAD(name, arg) DWORD WINAPI name(void *arg)       /* what a thread does; returns 0 */
static inline os_thread os_start(LPTHREAD_START_ROUTINE fn, void *arg)
{
    const os_thread t = CreateThread(NULL, 0, fn, arg, 0, NULL);
    if (!t) { puts("no thread"); exit(2); }
    return t;
}
static inline void os_join(os_thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
#include <time.h>
typedef pthread_t os_thread;
#define OS_THREAD(name, arg) void *name(void *arg)
static inline os_thread os_start(void *(*fn)(void *), void *arg)
{
    os_thread t;
    if (pthread_create(&t, NULL, fn, arg)) { puts("no thread"); exit(2); }
    return t;
}
static inline void os_join(os_thread t) { pthread_join(t, NULL); }
static inline double now(void)
{
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}
#endif

static inline int64_t file_size(FILE *f)        /* goes back to the start */
{
#ifdef _WIN32                           /* long has 32 bits there */
    _fseeki64(f, 0, SEEK_END);
    const int64_t n = _ftelli64(f);
#else
    fseek(f, 0, SEEK_END);
    const int64_t n = ftell(f);
#endif
    rewind(f);
    return n;
}
#endif
