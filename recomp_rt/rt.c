// Runtime for the statically recompiled code: indirect-call dispatch, HLE bridging, guest callbacks,
// per-thread CPU contexts. Used by the RECOMP32 test build (same 32-bit process layout as the native
// loader, guest base 0) and, later, by the 64-bit/AArch64 builds.
#define _GNU_SOURCE
#include "cpu.h"
#include "../runtime/guest.h"
#include <pthread.h>
#include <unistd.h>

extern const u32 recomp_text_start, recomp_text_end, recomp_nfuncs, recomp_faddr[];
extern const recomp_fn recomp_fptr[];
u64 hle_dispatch(const hle_entry *e, u32 *a);

#define HLE_BASE 0xF0000000u      // fake code addresses handed to the guest for HLE functions (never dereferenced)
#define MAX_HLE 8192
static const hle_entry *hle_reg[MAX_HLE]; static u32 hle_nreg;
static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;
static u16 *fidx;                 // text offset -> function index + 1
static __thread CPU *cur_cpu;
#define GUEST_STACK_SIZE (2u << 20)

u32 recomp_hle_addr(const hle_entry *e) {
    pthread_mutex_lock(&reg_lock);
    if (hle_nreg >= MAX_HLE) DIE("HLE registry full");
    hle_reg[hle_nreg] = e;
    u32 r = HLE_BASE + 4 * hle_nreg++;
    pthread_mutex_unlock(&reg_lock);
    return r;
}

static void dump_cpu(CPU *c) {
    fprintf(stderr, "  eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n", EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI);
    u8 *mem = c->base;
    fprintf(stderr, "  stack (code-looking words):");
    for (int i = 0, n = 0; i < 400 && n < 16; i++) { u32 v = M32(ESP + 4 * i); if (v >= recomp_text_start && v < recomp_text_end) { fprintf(stderr, " %08x", v); n++; } }
    fprintf(stderr, "\n");
}
// For crash reports: registers of the guest code running on this thread, and the return addresses on its stack
// (the guest stack is kept faithful, so these are the guest call chain).
void recomp_dump_guest(void) {
    CPU *c = cur_cpu;
    if (!c) { fprintf(stderr, "[CRASH] this thread runs no guest code\n"); return; }
    dump_cpu(c);
    u8 *mem = c->base; u32 sp = ESP;
    fprintf(stderr, "[CRASH] guest return addresses on the stack:");
    if (sp >= 0x10000 && sp < 0x3ff00000)
        for (u32 i = 0, n = 0; i < 2048 && n < 32; i++) {
            u32 v = M32(sp + i * 4);
            if (v >= recomp_text_start && v < recomp_text_end) { fprintf(stderr, " %08x", v); n++; }
        }
    fprintf(stderr, "\n");
}

void cpu_trap(CPU *c, u32 addr, const char *why) {
    fprintf(stderr, "\n[RECOMP TRAP] at %08x: %s\n", addr, why);
    dump_cpu(c);
    fflush(NULL); _exit(5);
}

static void hle_call(CPU *c, const hle_entry *e) {
    u8 *mem = c->base;
    if (e->flags & HLE_THIS) { u32 ret = M32(ESP); M32(ESP) = ECX; ESP -= 4; M32(ESP) = ret; }
    u32 sp = ESP;
    u64 r = hle_dispatch(e, (u32 *)(mem + sp + 4));
    EAX = (u32)r; EDX = (u32)(r >> 32);
    ESP = sp + 4 + ((e->flags & HLE_CDECL) ? 0 : (u32)e->nargs * 4);
}

void call_indirect(CPU *c, u32 t) {
    u32 off = t - recomp_text_start;
    if (off < recomp_text_end - recomp_text_start) {
        u16 i = fidx[off];
        if (i) { recomp_fptr[i - 1](c); return; }
    } else if (t - HLE_BASE < hle_nreg * 4) { hle_call(c, hle_reg[(t - HLE_BASE) / 4]); return; }
    cpu_trap(c, t, "indirect call/jump to an address that is not a known function");
}

u32 recomp_guest_call(u32 fn, int nargs, const u32 *v, int has_this, u32 thisptr) {
    CPU *c = cur_cpu; u8 *mem = c->base;
    if (!c) DIE("guest_call on a thread without a CPU context");
    u32 saved_esp = ESP;      // restored afterwards: the game passes cdecl functions where stdcall is expected
    for (int i = nargs - 1; i >= 0; i--) { ESP -= 4; M32(ESP) = v[i]; }
    if (has_this) ECX = thisptr;
    ESP -= 4; M32(ESP) = 0xDEAD0000u;
    call_indirect(c, fn);
    ESP = saved_esp;
    return EAX;
}

static pthread_key_t cpu_key; static pthread_once_t cpu_once = PTHREAD_ONCE_INIT;
static u32 cpu_stack_of(CPU *c) { return c->tid; }   // guest address of the stack block (stored at init)
static void cpu_release(void *p) { CPU *c = p; gfree(G(cpu_stack_of(c))); free(c); }
static void cpu_key_init(void) { pthread_key_create(&cpu_key, cpu_release); }

// Explicit release at guest-thread exit (not every libc runs key destructors, e.g. newlib on Switch).
void recomp_thread_exit(void) {
    pthread_once(&cpu_once, cpu_key_init);
    CPU *c = pthread_getspecific(cpu_key);
    if (c) { pthread_setspecific(cpu_key, NULL); cur_cpu = NULL; cpu_release(c); }
}

void recomp_thread_init(u32 teb_addr) {
    if (!fidx) {
        pthread_mutex_lock(&reg_lock);
        if (!fidx) {
            u16 *t = calloc(recomp_text_end - recomp_text_start, sizeof(u16));
            for (u32 i = 0; i < recomp_nfuncs; i++) t[recomp_faddr[i] - recomp_text_start] = (u16)(i + 1);
            fidx = t;
        }
        pthread_mutex_unlock(&reg_lock);
    }
    CPU *c = aligned_alloc(64, (sizeof(CPU) + 63) & ~63u); memset(c, 0, sizeof *c);
#ifdef RECOMP
    c->base = gbase;
#else
    c->base = NULL;
#endif
    u8 *stk = galloc(GUEST_STACK_SIZE);
    c->r[4].d = (GA(stk) + GUEST_STACK_SIZE - 256) & ~15u;
    c->fs_base = teb_addr;
    GU32(teb_addr + 4) = GA(stk) + GUEST_STACK_SIZE; GU32(teb_addr + 8) = GA(stk);
    c->fcw = 0x027f; c->mxcsr = 0x1f80;
    c->tid = GA(stk);
    pthread_once(&cpu_once, cpu_key_init); pthread_setspecific(cpu_key, c);
    cur_cpu = c;
}
CPU *recomp_cpu(void) { return cur_cpu; }
void recomp_set_fcw(u16 cw) { if (cur_cpu) cur_cpu->fcw = cw; }

void recomp_run(u32 entry) {
    CPU *c = cur_cpu; u8 *mem = c->base;
    ESP -= 4; M32(ESP) = 0xDEAD0000u;
    call_indirect(c, entry);
}

void cpu_cpuid(CPU *c) {
    u32 leaf = EAX;
    EAX = EBX = ECX = EDX = 0;
    if (leaf == 0) { EAX = 1; EBX = 0x756e6547; EDX = 0x49656e69; ECX = 0x6c65746e; }    // "GenuineIntel"
    else if (leaf == 1) { EAX = 0x000006fb; EDX = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26); }
}

double f80_load(const u8 *p) {
    u64 m; u16 se; memcpy(&m, p, 8); memcpy(&se, p + 8, 2);
    int e = se & 0x7fff; double v;
    if (e == 0 && m == 0) v = 0.0;
    else if (e == 0x7fff) v = (m << 1) ? NAN : INFINITY;
    else v = ldexp((double)m, e - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}
void f80_store(u8 *p, double v) {
    u64 m = 0; u16 se = signbit(v) ? 0x8000 : 0; v = fabs(v);
    if (v != v) { m = 0xC000000000000000ull; se |= 0x7fff; }
    else if (isinf(v)) { m = 0x8000000000000000ull; se |= 0x7fff; }
    else if (v != 0) { int e; double f = frexp(v, &e); m = (u64)ldexp(f, 64); se |= (u16)(e - 1 + 16383); }
    memcpy(p, &m, 8); memcpy(p + 8, &se, 2);
}
#ifdef RECOMP_TRACE
void cpu_trace(CPU *c, u32 addr) { fprintf(stderr, "T %08x esp=%08x eax=%08x\n", addr, ESP, EAX); }
#endif
