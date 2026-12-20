// KERNEL32: handle table, events / semaphores / mutexes, threads and the wait functions.
// All waitable state is guarded by one global mutex + condvar: every state change broadcasts and
// waiters re-evaluate their whole handle set. Simple, and correct for WaitForMultipleObjects.
#define _GNU_SOURCE
#include "hle_k32.h"
#include <errno.h>
#include <time.h>
#include <unistd.h>

pthread_mutex_t k32_mtx = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t  k32_cv;
static pthread_once_t cv_once = PTHREAD_ONCE_INIT;
static void cv_init(void) {
    pthread_condattr_t ca; pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&k32_cv, &ca);
}
void k32_signal_changed(void) { pthread_cond_broadcast(&k32_cv); }
u32 cur_tid(void) { return GU32(teb() + 0x24); }

// ---- handle table ---------------------------------------------------------------------------
#define MAX_HANDLES 4096
static kobj *htab[MAX_HANDLES];
static pthread_mutex_t htab_mtx = PTHREAD_MUTEX_INITIALIZER;
static kobj std_objs[3] = {{.type = HT_FILE, .fd = 0, .is_char = 1, .refs = 1},
                           {.type = HT_FILE, .fd = 1, .is_char = 1, .refs = 1},
                           {.type = HT_FILE, .fd = 2, .is_char = 1, .refs = 1}};

u32 h_alloc(kobj *o) {
    pthread_once(&cv_once, cv_init);
    o->refs = 1;
    pthread_mutex_lock(&htab_mtx);
    for (int i = 1; i < MAX_HANDLES; i++)
        if (!htab[i]) { htab[i] = o; pthread_mutex_unlock(&htab_mtx); return HANDLE_BASE + i * 4; }
    DIE("handle table full");
}
kobj *h_get(u32 h, int type) {
    kobj *o = NULL;
    if (h == STD_IN_H) o = &std_objs[0];
    else if (h == STD_OUT_H) o = &std_objs[1];
    else if (h == STD_ERR_H) o = &std_objs[2];
    else if (h >= HANDLE_BASE && !(h & 3) && (h - HANDLE_BASE) / 4 < MAX_HANDLES) {
        pthread_mutex_lock(&htab_mtx); o = htab[(h - HANDLE_BASE) / 4]; pthread_mutex_unlock(&htab_mtx);
    }
    if (o && type && o->type != type) o = NULL;
    return o;
}
static void obj_unref(kobj *o) {
    pthread_mutex_lock(&htab_mtx); int last = --o->refs == 0; pthread_mutex_unlock(&htab_mtx);
    if (!last) return;
    if (o->type == HT_FILE && o->fd > 2) close(o->fd);
    if (o->type == HT_THREAD) free(o->th);
    free(o->find);
    free(o);
}
void h_close(u32 h) {
    if (h < HANDLE_BASE || (h - HANDLE_BASE) / 4 >= MAX_HANDLES) return;
    pthread_mutex_lock(&htab_mtx);
    kobj *o = htab[(h - HANDLE_BASE) / 4]; htab[(h - HANDLE_BASE) / 4] = NULL;
    pthread_mutex_unlock(&htab_mtx);
    if (o) obj_unref(o);
}
HLE(kernel32, CloseHandle, 1) {
    if (a[0] == STD_IN_H || a[0] == STD_OUT_H || a[0] == STD_ERR_H) return 1;
    if (!h_get(a[0], 0)) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    h_close(a[0]); return 1;
}

// ---- named objects (only used for the single-instance mutex, but kept generic) -------------
static struct { char name[128]; kobj *o; } names[64]; static int nnames;
static u32 named_lookup(u32 gname, int type) {   // returns a new handle to an existing object, or 0
    if (!gname) return 0;
    for (int i = 0; i < nnames; i++)
        if (names[i].o->type == type && !strcmp(names[i].name, GS(gname))) {
            pthread_mutex_lock(&htab_mtx); names[i].o->refs++; pthread_mutex_unlock(&htab_mtx);
            u32 h;   // h_alloc resets refs, so insert manually
            pthread_mutex_lock(&htab_mtx);
            for (int j = 1; j < MAX_HANDLES; j++) if (!htab[j]) { htab[j] = names[i].o; h = HANDLE_BASE + j * 4; goto found; }
            DIE("handle table full");
        found:
            pthread_mutex_unlock(&htab_mtx);
            set_last_error(ERROR_ALREADY_EXISTS);
            return h;
        }
    return 0;
}
static u32 named_new(u32 gname, kobj *o) {
    u32 h = h_alloc(o);
    if (gname && nnames < 64) {
        snprintf(names[nnames].name, sizeof names[0].name, "%s", GS(gname));
        o->refs++;   // the name table keeps the object alive
        names[nnames++].o = o;
    }
    set_last_error(0);
    return h;
}

// ---- events / semaphores / mutexes ----------------------------------------------------------
HLE(kernel32, CreateEventA, 4) {
    u32 h = named_lookup(a[3], HT_EVENT); if (h) return h;
    kobj *o = calloc(1, sizeof *o); o->type = HT_EVENT; o->manual = a[1] != 0; o->signaled = a[2] != 0;
    return named_new(a[3], o);
}
static u32 event_op(u32 h, int op) {
    kobj *o = h_get(h, HT_EVENT); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    pthread_mutex_lock(&k32_mtx);
    if (op == 0) o->signaled = 1;
    else if (op == 1) o->signaled = 0;
    else { o->pulse++; o->signaled = 0; }   // PulseEvent: wake current waiters, leave reset
    k32_signal_changed();
    pthread_mutex_unlock(&k32_mtx);
    return 1;
}
HLE(kernel32, SetEvent, 1)   { return event_op(a[0], 0); }
HLE(kernel32, ResetEvent, 1) { return event_op(a[0], 1); }
HLE(kernel32, PulseEvent, 1) { return event_op(a[0], 2); }

HLE(kernel32, CreateSemaphoreA, 4) {
    u32 h = named_lookup(a[3], HT_SEM); if (h) return h;
    kobj *o = calloc(1, sizeof *o); o->type = HT_SEM; o->count = a[1]; o->max = a[2];
    return named_new(a[3], o);
}
HLE(kernel32, ReleaseSemaphore, 3) {
    kobj *o = h_get(a[0], HT_SEM); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    pthread_mutex_lock(&k32_mtx);
    if (a[2]) GU32(a[2]) = o->count;
    int ok = o->count + (i32)a[1] <= o->max;
    if (ok) { o->count += a[1]; k32_signal_changed(); }
    pthread_mutex_unlock(&k32_mtx);
    if (!ok) set_last_error(298 /*ERROR_TOO_MANY_POSTS*/);
    return ok;
}

HLE(kernel32, CreateMutexA, 3) {
    u32 h = named_lookup(a[2], HT_MUTEX); if (h) return h;
    kobj *o = calloc(1, sizeof *o); o->type = HT_MUTEX;
    if (a[1]) { o->owner = cur_tid(); o->recursion = 1; }
    return named_new(a[2], o);
}
HLE(kernel32, ReleaseMutex, 1) {
    kobj *o = h_get(a[0], HT_MUTEX); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    pthread_mutex_lock(&k32_mtx);
    int ok = o->owner == cur_tid();
    if (ok && --o->recursion == 0) { o->owner = 0; k32_signal_changed(); }
    pthread_mutex_unlock(&k32_mtx);
    if (!ok) set_last_error(ERROR_NOT_OWNER);
    return ok;
}

// ---- waiting ----------------------------------------------------------------------------------
#define WAIT_TIMEOUT 0x102u
#define WAIT_FAILED  0xFFFFFFFFu
#define INFINITE     0xFFFFFFFFu
static int obj_ready(kobj *o, u32 tid, u32 pulse0) {
    switch (o->type) {
    case HT_EVENT:  return o->signaled || o->pulse != pulse0;
    case HT_SEM:    return o->count > 0;
    case HT_MUTEX:  return !o->owner || o->owner == tid;
    case HT_THREAD: return o->th->done;
    default:        return 1;
    }
}
static void obj_take(kobj *o, u32 tid) {
    if (o->type == HT_EVENT && !o->manual) o->signaled = 0;
    else if (o->type == HT_SEM) o->count--;
    else if (o->type == HT_MUTEX) { o->owner = tid; o->recursion++; }
}
void gfx_idle(u32 ms);
static u32 do_wait(u32 n, const u32 *hs, int all, u32 ms) {
    if (ms) gfx_idle(ms);
    kobj *o[64]; u32 p0[64], tid = cur_tid();
    if (n == 0 || n > 64) { set_last_error(ERROR_INVALID_PARAMETER); return WAIT_FAILED; }
    for (u32 i = 0; i < n; i++) {
        u32 h = hs[i] == CUR_THREAD_H ? 0 : hs[i];
        if (!(o[i] = h_get(h, 0))) { set_last_error(ERROR_INVALID_HANDLE); return WAIT_FAILED; }
    }
    pthread_once(&cv_once, cv_init);
    struct timespec dl; clock_gettime(CLOCK_MONOTONIC, &dl);
    if (ms != INFINITE) { dl.tv_sec += ms / 1000; dl.tv_nsec += (ms % 1000) * 1000000L; if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; } }
    pthread_mutex_lock(&k32_mtx);
    for (u32 i = 0; i < n; i++) p0[i] = o[i]->pulse;
    u32 r;
    for (;;) {
        if (all) {
            u32 i; for (i = 0; i < n && obj_ready(o[i], tid, p0[i]); i++) {}
            if (i == n) { for (i = 0; i < n; i++) obj_take(o[i], tid); r = 0; break; }
        } else {
            u32 i; for (i = 0; i < n && !obj_ready(o[i], tid, p0[i]); i++) {}
            if (i < n) { obj_take(o[i], tid); r = i; break; }
        }
        if (ms == 0) { r = WAIT_TIMEOUT; break; }
        if (ms == INFINITE) pthread_cond_wait(&k32_cv, &k32_mtx);
        else if (pthread_cond_timedwait(&k32_cv, &k32_mtx, &dl) == ETIMEDOUT) ms = 0;   // one last check
    }
    pthread_mutex_unlock(&k32_mtx);
    return r;
}
HLE(kernel32, WaitForSingleObject, 2)   { return do_wait(1, &a[0], 0, a[1]); }
HLE(kernel32, WaitForSingleObjectEx, 3) { return do_wait(1, &a[0], 0, a[1]); }
HLE(kernel32, WaitForMultipleObjects, 4) { return do_wait(a[0], G(a[1]), a[2], a[3]); }

// ---- threads ----------------------------------------------------------------------------------
#define CREATE_SUSPENDED 4
#define STILL_ACTIVE 259
static __thread gthread *self_th;

static u32 next_tid = 0x2000;

// Finished guest threads are joined by the next CreateThread. The game starts a thread for every archive read, and
// detached threads are not available everywhere (on Switch an unjoined thread keeps its stack and kernel handle).
static pthread_mutex_t reap_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t *reap_list; static int reap_n, reap_cap;
static void reap_add_self(void) {
    pthread_mutex_lock(&reap_mtx);
    if (reap_n == reap_cap) { reap_cap = reap_cap ? reap_cap * 2 : 16; reap_list = realloc(reap_list, reap_cap * sizeof *reap_list); }
    reap_list[reap_n++] = pthread_self();
    pthread_mutex_unlock(&reap_mtx);
}
static void reap_finished(void) {
    pthread_mutex_lock(&reap_mtx);
    int n = reap_n; pthread_t *l = NULL;
    if (n) { l = malloc(n * sizeof *l); memcpy(l, reap_list, n * sizeof *l); reap_n = 0; }
    pthread_mutex_unlock(&reap_mtx);
    for (int i = 0; i < n; i++) pthread_join(l[i], NULL);
    free(l);
}
static void *thread_main(void *arg) {
    kobj *o = arg; gthread *t = o->th;
#ifdef __SWITCH__
    { void nx_thread_role(int render); nx_thread_role(0); }
#endif
    teb_create_for_this_thread();
    GU32(teb() + 0x24) = t->tid;
    pthread_mutex_lock(&k32_mtx);
    while (t->suspend) pthread_cond_wait(&k32_cv, &k32_mtx);
    pthread_mutex_unlock(&k32_mtx);
    self_th = t;
    u32 code;
    if (!setjmp(t->exit_jb)) code = guest_call(t->start, 1, t->param);   // ESP-tolerant (some thread procs are cdecl)
    else code = t->exit_code;   // ExitThread
    { void gfx_thread_exit(void); gfx_thread_exit(); }
    pthread_mutex_lock(&k32_mtx);
    t->exit_code = code; t->done = 1; k32_signal_changed();
    pthread_mutex_unlock(&k32_mtx);
    obj_unref(o);
    teb_destroy_for_this_thread();
    reap_add_self();
    return NULL;
}
HLE(kernel32, CreateThread, 6) {
    pthread_once(&cv_once, cv_init);
    reap_finished();
    kobj *o = calloc(1, sizeof *o); gthread *t = calloc(1, sizeof *t);
    o->type = HT_THREAD; o->th = t;
    t->start = a[2]; t->param = a[3]; t->suspend = (a[4] & CREATE_SUSPENDED) ? 1 : 0;
    pthread_mutex_lock(&k32_mtx); t->tid = next_tid += 4; pthread_mutex_unlock(&k32_mtx);
    u32 h = h_alloc(o);
    o->refs++;   // reference held by the running thread
    pthread_attr_t at; pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, a[1] > (8u << 20) ? a[1] : (8u << 20));
    { int e = pthread_create(&t->pt, &at, thread_main, o); if (e) DIE("pthread_create failed: %s (thread %u)", strerror(e), (t->tid - 0x2000) / 4); }
    pthread_attr_destroy(&at);
    if (a[5]) GU32(a[5]) = t->tid;
    static u32 seen[32]; int i;   // log each distinct start routine once (file reads spawn one per read)
    for (i = 0; i < 32 && seen[i] && seen[i] != a[2]; i++) {}
    if (hle_trace || (i < 32 && !seen[i])) { if (i < 32) seen[i] = a[2]; LOG("CreateThread start=%08x param=%08x%s -> tid %x", a[2], a[3], t->suspend ? " (suspended)" : "", t->tid); }
    return h;
}
HLE(kernel32, ResumeThread, 1) {
    kobj *o = h_get(a[0], HT_THREAD); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0xFFFFFFFF; }
    pthread_mutex_lock(&k32_mtx);
    u32 prev = o->th->suspend;
    if (prev) { o->th->suspend--; k32_signal_changed(); }
    pthread_mutex_unlock(&k32_mtx);
    return prev;
}
HLE(kernel32, ExitThread, 1) {
    if (!self_th) { LOG("ExitThread(%u) on the main thread", a[0]); fflush(NULL); _exit(a[0]); }
    self_th->exit_code = a[0];
    longjmp(self_th->exit_jb, 1);
}
HLE(kernel32, GetExitCodeThread, 2) {
    kobj *o = h_get(a[0], HT_THREAD); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    pthread_mutex_lock(&k32_mtx);
    GU32(a[1]) = o->th->done ? o->th->exit_code : STILL_ACTIVE;
    pthread_mutex_unlock(&k32_mtx);
    return 1;
}
HLE(kernel32, SetThreadPriority, 2) { return 1; }   // host scheduler decides
// Only used for the "+connect_lobby <pid>" relaunch path: we never find another process.
HLE(kernel32, OpenProcess, 3) { set_last_error(ERROR_INVALID_PARAMETER); return 0; }
