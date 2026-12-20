// Shared kernel object / handle table for the kernel32 HLE modules.
// Handles handed to the guest are small integers (index*4 + HANDLE_BASE); the objects themselves
// (fds, pthread state, find iterators) live host-side.
#pragma once
#include "guest.h"
#include <pthread.h>
#include <setjmp.h>

enum { HT_NONE, HT_FILE, HT_EVENT, HT_SEM, HT_MUTEX, HT_THREAD, HT_FIND };

typedef struct gthread {
    pthread_t pt;
    u32 start, param, tid;
    int suspend, done;
    u32 exit_code;
    jmp_buf exit_jb;
} gthread;

typedef struct kobj {
    int type, refs;
    // HT_FILE
    int fd, is_char, readonly;
    // waitables (event/sem/mutex) -- protected by k32_mtx
    int signaled, manual;
    i32 count, max;
    u32 owner, recursion;        // mutex: owning thread id (TEB id), 0 = free
    u32 pulse;                   // event: PulseEvent generation counter
    // HT_THREAD
    gthread *th;
    // HT_FIND
    struct find_state *find;
} kobj;

#define HANDLE_BASE 0x1000u
#define STD_IN_H    0x0F00u      // fixed fake std handles (distinct, nonzero, not -1)
#define STD_OUT_H   0x0F04u
#define STD_ERR_H   0x0F08u
#define INVALID_HANDLE 0xFFFFFFFFu
#define CUR_THREAD_H   0xFFFFFFFEu

extern pthread_mutex_t k32_mtx;          // guards waitable state; broadcast k32_cv on any change
extern pthread_cond_t  k32_cv;
u32   h_alloc(kobj *o);                  // takes ownership of a malloc'd kobj (refs = 1)
kobj *h_get(u32 h, int type);            // type 0 = any; NULL if invalid. Std handles map to kobjs.
void  h_close(u32 h);
void  k32_signal_changed(void);          // call with k32_mtx held
u32   cur_tid(void);                     // TEB thread id

// Win32 error codes used across modules
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED  5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NO_MORE_FILES  18
#define ERROR_HANDLE_EOF     38
#define ERROR_FILE_EXISTS    80
#define ERROR_INVALID_PARAMETER 87
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_ALREADY_EXISTS 183
#define ERROR_NOT_OWNER      288

// UTF-16 helpers (guest wide strings)
u32  wstrlen(const u16 *s);
void wstr_to_utf8(const u16 *s, char *out, size_t outsz);   // for paths/logging

// Shift-JIS (CP932) -> UTF-8, for logging game strings
void cp932_to_utf8(const char *in, char *out, size_t outsz);
