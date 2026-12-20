// KERNEL32: process/heap/TLS/sync basics needed by the MSVC 2015 CRT startup and the game.
#define _GNU_SOURCE
#include "hle_k32.h"
#include <pthread.h>
#include <time.h>
#include <unistd.h>

// ---- errors / ids ---------------------------------------------------------------------------
void gfx_idle(u32 ms);   // runtime/gfx_draw.c
HLE(kernel32, GetLastError, 0) { return GU32(teb() + TEB_LASTERROR); }
HLE(kernel32, SetLastError, 1) { set_last_error(a[0]); return 0; }
HLE(kernel32, GetCurrentProcessId, 0) { return 0x1000; }
HLE(kernel32, GetCurrentThreadId, 0) { return GU32(teb() + 0x24); }
HLE(kernel32, GetCurrentProcess, 0) { return 0xFFFFFFFF; }
HLE(kernel32, IsDebuggerPresent, 0) { return 0; }
HLE(kernel32, IsProcessorFeaturePresent, 1) {
    switch (a[0]) { case 3: /*MMX*/ case 6: /*SSE*/ case 10: /*SSE2*/ return 1; }
    return 0;   // notably 23 (PF_FASTFAIL_AVAILABLE) = 0
}
// The game's other threads are still running when it exits. On Switch the C library's exit path tears the system
// services down under them and the console reports a crash; ending the process through the kernel does not.
static void process_end(u32 code) {
    fflush(NULL);
#ifdef __SWITCH__
    void nx_process_end(void); nx_process_end();
#endif
    _exit((int)code);
}
HLE(kernel32, ExitProcess, 1) { LOG("ExitProcess(%u)", a[0]); process_end(a[0]); return 0; }
HLE(kernel32, TerminateProcess, 2) { LOG("TerminateProcess(%u)", a[1]); process_end(a[1]); return 0; }
HLE(kernel32, SetUnhandledExceptionFilter, 1) { return 0; }
HLE(kernel32, UnhandledExceptionFilter, 1) { DIE("UnhandledExceptionFilter reached"); }
HLE(kernel32, RaiseException, 4) { DIE("RaiseException code=%08x from %08x (C++ throw?)", a[0], a[-1]); }
HLE(kernel32, EncodePointer, 1) { return a[0]; }
HLE(kernel32, DecodePointer, 1) { return a[0]; }
HLE(kernel32, OutputDebugStringA, 1) { char u[2048]; cp932_to_utf8(GS(a[0]), u, sizeof u); fprintf(stderr, "[dbg] %s", u); return 0; }
HLE_STUB(kernel32, OutputDebugStringW, 1, 0)

// ---- time -----------------------------------------------------------------------------------
static u64 now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (u64)ts.tv_sec * 1000000000ull + ts.tv_nsec; }
HLE(kernel32, QueryPerformanceCounter, 1) { *(u64 *)G(a[0]) = now_ns() / 100; return 1; }
HLE(kernel32, QueryPerformanceFrequency, 1) { *(u64 *)G(a[0]) = 10000000ull; return 1; }
HLE(kernel32, GetTickCount, 0) { return (u32)(now_ns() / 1000000); }
HLE(kernel32, GetSystemTimeAsFileTime, 1) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    *(u64 *)G(a[0]) = ((u64)ts.tv_sec + 11644473600ull) * 10000000ull + ts.tv_nsec / 100;
    return 0;
}
HLE(kernel32, Sleep, 1) {
    if (a[0] == 0) { gfx_idle(0); sched_yield(); return 0; }
    gfx_idle(a[0]);
    struct timespec ts = {a[0] / 1000, (a[0] % 1000) * 1000000}; nanosleep(&ts, NULL); return 0;
}

// ---- heap -----------------------------------------------------------------------------------
#define HEAP_ZERO_MEMORY 8
HLE(kernel32, GetProcessHeap, 0) { return 0x00110000; }
HLE(kernel32, HeapAlloc, 3) { return GA(galloc(a[2])); }   // galloc always zeroes
HLE(kernel32, HeapFree, 3) { if (a[2]) gfree(G(a[2])); return 1; }
HLE(kernel32, HeapReAlloc, 4) {
    u32 old = gsize(G(a[2]));
    u8 *p = grealloc(G(a[2]), a[3]);
    if (p && (a[1] & HEAP_ZERO_MEMORY) && a[3] > old) memset(p + old, 0, a[3] - old);
    return GA(p);
}
HLE(kernel32, HeapSize, 3) { return gsize(G(a[2])); }

// ---- TLS ------------------------------------------------------------------------------------
static u8 tls_used[64];
HLE(kernel32, TlsAlloc, 0) { for (int i = 0; i < 64; i++) if (!tls_used[i]) { tls_used[i] = 1; return i; } return 0xFFFFFFFF; }
HLE(kernel32, TlsFree, 1) { if (a[0] < 64) tls_used[a[0]] = 0; return 1; }
HLE(kernel32, TlsGetValue, 1) { set_last_error(0); return a[0] < 64 ? GU32(teb() + TEB_TLSSLOTS + a[0] * 4) : 0; }
HLE(kernel32, TlsSetValue, 2) { if (a[0] >= 64) return 0; GU32(teb() + TEB_TLSSLOTS + a[0] * 4) = a[1]; return 1; }

// ---- critical sections ------------------------------------------------------------------------
// Guest CRITICAL_SECTION is 24 bytes; we keep the real mutex host-side and store its index+1 in
// the LockSemaphore field (+0x10).
#define MAX_CS 4096
static pthread_mutex_t cs_tab[MAX_CS]; static int cs_count;
static pthread_mutex_t cs_tab_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *cs_get(u32 gcs) {
    u32 *f = G(gcs);
    if (!f[4]) {   // lazily initialise (also covers sections used before Initialize)
        pthread_mutex_lock(&cs_tab_lock);
        if (!f[4]) {
            if (cs_count >= MAX_CS) DIE("too many critical sections");
            pthread_mutexattr_t at; pthread_mutexattr_init(&at); pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
            pthread_mutex_init(&cs_tab[cs_count], &at);
            f[4] = ++cs_count;
        }
        pthread_mutex_unlock(&cs_tab_lock);
    }
    return &cs_tab[f[4] - 1];
}
HLE(kernel32, InitializeCriticalSection, 1) { memset(G(a[0]), 0, 24); cs_get(a[0]); return 0; }
HLE(kernel32, InitializeCriticalSectionAndSpinCount, 2) { memset(G(a[0]), 0, 24); cs_get(a[0]); return 1; }
HLE(kernel32, EnterCriticalSection, 1) {
    pthread_mutex_t *m = cs_get(a[0]);
    if (pthread_mutex_trylock(m)) { gfx_idle(0xffffffff); pthread_mutex_lock(m); }   // about to block: see gfx_idle
    return 0;
}
HLE(kernel32, LeaveCriticalSection, 1) { pthread_mutex_unlock(cs_get(a[0])); return 0; }
HLE(kernel32, DeleteCriticalSection, 1) { return 0; }   // slots are not recycled (few are ever deleted)

// ---- module / startup info --------------------------------------------------------------------
HLE(kernel32, GetModuleHandleA, 1) { return a[0] ? 0 : IMAGE_BASE; }
HLE(kernel32, GetModuleHandleW, 1) { return a[0] ? 0 : IMAGE_BASE; }
HLE(kernel32, GetModuleHandleExW, 3) { if (a[2]) GU32(a[2]) = 0; return 0; }
HLE(kernel32, GetModuleFileNameA, 3) {
    const char *p = GAME_ROOT_WIN "\\MBAA.exe"; u32 n = strlen(p);
    if (n >= a[2]) return 0;
    strcpy(GS(a[1]), p); return n;
}
HLE(kernel32, GetModuleFileNameW, 3) {
    const char *p = GAME_ROOT_WIN "\\MBAA.exe"; u32 n = strlen(p);
    if (n >= a[2]) return 0;
    u16 *o = G(a[1]); for (u32 i = 0; i <= n; i++) o[i] = (u8)p[i];
    return n;
}
HLE(kernel32, GetCommandLineA, 0) { static u32 s; if (!s) s = gstrdup("\"" GAME_ROOT_WIN "\\MBAA.exe\""); return s; }
HLE(kernel32, GetStartupInfoW, 1) { memset(G(a[0]), 0, 68); GU32(a[0]) = 68; return 0; }
HLE(kernel32, GetProcAddress, 2) { LOG("GetProcAddress(%s) -> NULL", a[1] > 0xffff ? GS(a[1]) : "<ord>"); return 0; }
HLE(kernel32, LoadLibraryExW, 3) { return 0; }
