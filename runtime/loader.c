// NATIVE mode core: maps MBAA.exe at its preferred base inside a 32-bit Linux process, binds its
// imports to HLE functions through small generated thunks, sets up a TEB behind FS and jumps to
// the entry point. No Wine involved.
#define _GNU_SOURCE
#include "guest.h"
#include <stdarg.h>
#include <pthread.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <unistd.h>
#ifndef __SWITCH__
#include <signal.h>
#include <ucontext.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#else
#include <switch.h>
#endif
#include <sys/stat.h>
#ifndef RECOMP
#include <asm/ldt.h>
#endif

int hle_trace;
extern const hle_entry *const __start_hle_tab[], *const __stop_hle_tab[];

// ---------------------------------------------------------------------------------------------
// guest memory (native: plain libc heap)
#ifndef RECOMP
void *galloc(u32 size) { void *p = calloc(1, size ? size : 1); if (!p) DIE("galloc(%u) failed", size); return p; }
void *grealloc(void *p, u32 size) { return realloc(p, size ? size : 1); }
void gfree(void *p) { free(p); }
u32 gsize(void *p) { return malloc_usable_size(p); }
#endif
u32 gstrdup(const char *s) { char *p = galloc(strlen(s) + 1); strcpy(p, s); return GA(p); }

// ---------------------------------------------------------------------------------------------
// TEB / FS
static __thread u32 cur_teb;
#ifdef RECOMP_EXEC   // same process layout, but the x86 code is replaced by its recompiled C (recomp_rt/rt.c)
void recomp_thread_init(u32 teb);
u32 recomp_hle_addr(const hle_entry *e);
u32 recomp_guest_call(u32 fn, int nargs, const u32 *v, int has_this, u32 thisptr);
void recomp_run(u32 entry);
#endif
u32 teb(void) { return cur_teb; }

// The game starts a short-lived thread for every archive read, so per-thread blocks must be released.
static pthread_key_t teb_key; static pthread_once_t teb_once = PTHREAD_ONCE_INIT;
static void teb_release(void *p) { gfree(p); }
static void teb_key_init(void) { pthread_key_create(&teb_key, teb_release); }

// Called by a guest thread just before it returns: frees its TEB and, for recompiled code, its CPU state and stack.
void teb_destroy_for_this_thread(void) {
    pthread_once(&teb_once, teb_key_init);
    void *t = pthread_getspecific(teb_key);
#ifdef RECOMP_EXEC
    void recomp_thread_exit(void);
    recomp_thread_exit();
#endif
    if (t) { pthread_setspecific(teb_key, NULL); gfree(t); }
}

u32 teb_create_for_this_thread(void) {
    static u32 peb;
    u32 *t = galloc(0x1000);
    pthread_once(&teb_once, teb_key_init); pthread_setspecific(teb_key, t);
    if (!peb) peb = GA(galloc(0x1000));
    u32 sp = (u32)(uintptr_t)__builtin_frame_address(0);   // placeholder; the recomp runtime overwrites base/limit
    t[0x00 / 4] = 0xFFFFFFFF;            // SEH chain end
    t[0x04 / 4] = sp + 0x1000;           // stack base (approx)
    t[0x08 / 4] = sp - 0x100000;         // stack limit (approx)
    t[0x18 / 4] = GA(t);                 // self
    t[0x20 / 4] = 0x1000;                // pid
#ifdef __SWITCH__
    { static u32 next_tid = 0x2000; t[0x24 / 4] = __atomic_add_fetch(&next_tid, 4, __ATOMIC_SEQ_CST); }
#else
    t[0x24 / 4] = (u32)syscall(SYS_gettid);
#endif
    t[0x30 / 4] = peb;                   // PEB (dummy, shared)
#ifndef RECOMP_EXEC
    struct user_desc d = {0};
    // A new pthread inherits FS and a copy of its creator's TLS descriptors: reuse that slot
    // (only 3 exist per thread) instead of allocating a fresh one.
    unsigned short fs; __asm__ volatile("movw %%fs, %0" : "=r"(fs));
    d.entry_number = fs ? (fs >> 3) : -1; d.base_addr = GA(t); d.limit = 0xfff; d.seg_32bit = 1; d.useable = 1;
    if (syscall(SYS_set_thread_area, &d)) DIE("set_thread_area failed");
    unsigned sel = d.entry_number * 8 + 3;
    __asm__ volatile("movw %w0, %%fs" : : "r"(sel));
#endif
    cur_teb = GA(t);
#ifdef RECOMP_EXEC
    recomp_thread_init(cur_teb);
#endif
    return cur_teb;
}

#ifdef RECOMP_EXEC
void recomp_set_fcw(u16 cw);
void plat_set_x87_cw(u16 cw) { recomp_set_fcw(cw); }
#else
void plat_set_x87_cw(u16 cw) { __asm__ volatile("fldcw %0" : : "m"(cw)); }
#endif

// ---------------------------------------------------------------------------------------------
// HLE dispatch + thunks
__thread u32 hle_ret_hi;
// ---- where the time goes: per-call accounting of every import / COM method -------------------------------------
// On with MBAA_HLEPROF=1 (always on for Switch while the port is being tuned). Column 1 is the thread that presents
// frames, column 0 every other thread. Reported and reset by the renderer every 300 frames (hle_prof_report).
int hle_prof;
__thread int hle_prof_render;
typedef struct { const hle_entry *e; u64 ns[2]; u32 n[2]; } hp_slot;
#define HP_N 2048
static hp_slot hp[HP_N];
static pthread_mutex_t hp_mtx = PTHREAD_MUTEX_INITIALIZER;
static inline u64 hp_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + t.tv_nsec; }
static hp_slot *hp_find(const hle_entry *e) {
    u32 h = (u32)(((uintptr_t)e >> 4) * 2654435761u) % HP_N;
    for (u32 i = 0; i < HP_N; i++, h = (h + 1) % HP_N) {
        if (hp[h].e == e) return &hp[h];
        if (!hp[h].e) {
            pthread_mutex_lock(&hp_mtx);
            if (!hp[h].e) hp[h].e = e;
            pthread_mutex_unlock(&hp_mtx);
            if (hp[h].e == e) return &hp[h];
        }
    }
    return &hp[0];
}
static int hp_cmp(const void *a, const void *b) {
    const hp_slot *x = *(hp_slot *const *)a, *y = *(hp_slot *const *)b;
    u64 kx = x->ns[1] > x->ns[0] ? x->ns[1] : x->ns[0], ky = y->ns[1] > y->ns[0] ? y->ns[1] : y->ns[0];
    return kx < ky ? 1 : kx > ky ? -1 : 0;
}
// Called at every present: for a frame that took over 20 ms, one line with where the render thread spent it.
static u64 hp_snap[HP_N]; static u32 hp_snapn[HP_N]; static int hp_slow_lines;
void hle_prof_frame(u32 frame, double frame_ms) {
    if (!hle_prof) return;
    if (frame_ms > 20 && hp_slow_lines < 12) {
        hp_slow_lines++;
        int top[5] = {-1, -1, -1, -1, -1}; u64 tot = 0;
        for (int i = 0; i < HP_N; i++) {
            if (!hp[i].e) continue;
            u64 d = hp[i].ns[1] - hp_snap[i]; tot += d;
            if (!d) continue;
            for (int k = 0; k < 5; k++) if (top[k] < 0 || d > hp[top[k]].ns[1] - hp_snap[top[k]]) { for (int j = 4; j > k; j--) top[j] = top[j - 1]; top[k] = i; break; }
        }
        char b[400]; int o = 0;
        for (int k = 0; k < 5 && top[k] >= 0; k++)
            o += snprintf(b + o, sizeof b - o, " %s %.1f x%u,", hp[top[k]].e->name, (hp[top[k]].ns[1] - hp_snap[top[k]]) * 1e-6, hp[top[k]].n[1] - hp_snapn[top[k]]);
        extern unsigned long long gfx_sub_ns[5]; extern unsigned gfx_sub_n[5];
        fprintf(stderr, "[slow] frame %u: %.1f ms = game code %.1f + calls %.1f:%s | GL: new textures %.1f x%u, uploads %.1f x%u, buffers %.1f, draw calls %.1f, lock wait %.1f\n",
                frame, frame_ms, frame_ms - tot * 1e-6, tot * 1e-6, b, gfx_sub_ns[0] * 1e-6, gfx_sub_n[0], gfx_sub_ns[1] * 1e-6, gfx_sub_n[1],
                gfx_sub_ns[2] * 1e-6, gfx_sub_ns[3] * 1e-6, gfx_sub_ns[4] * 1e-6);
    }
    { extern unsigned long long gfx_sub_ns[5]; extern unsigned gfx_sub_n[5]; for (int i = 0; i < 5; i++) { gfx_sub_ns[i] = 0; gfx_sub_n[i] = 0; } }
    for (int i = 0; i < HP_N; i++) { hp_snap[i] = hp[i].ns[1]; hp_snapn[i] = hp[i].n[1]; }
}
void hle_prof_report(u32 frames, double frame_ms) {
    if (!hle_prof || !frames) return;
    hp_slot *v[HP_N]; int n = 0; u64 tot[2] = {0, 0}, sleep_ns = 0;
    for (int i = 0; i < HP_N; i++) if (hp[i].e && (hp[i].n[0] || hp[i].n[1])) {
        v[n++] = &hp[i]; tot[0] += hp[i].ns[0]; tot[1] += hp[i].ns[1];
        if (!strncmp(hp[i].e->name, "Sleep", 5) || !strncmp(hp[i].e->name, "WaitFor", 7)) sleep_ns += hp[i].ns[1];
    }
    qsort(v, n, sizeof *v, hp_cmp);
    double f = 1e-6 / frames;
    fprintf(stderr, "[prof] frame %.2f ms = game code %.2f + calls %.2f (of which waiting %.2f); other threads' calls %.2f ms/frame\n",
            frame_ms, frame_ms - tot[1] * f, tot[1] * f, sleep_ns * f, tot[0] * f);
    for (int i = 0; i < n && i < 14; i++)
        fprintf(stderr, "[prof]   %-34s render %7.3f ms/frame x%-7.1f  others %7.3f ms/frame x%.1f\n", v[i]->e->name,
                v[i]->ns[1] * f, (double)v[i]->n[1] / frames, v[i]->ns[0] * f, (double)v[i]->n[0] / frames);
    for (int i = 0; i < HP_N; i++) { hp[i].ns[0] = hp[i].ns[1] = 0; hp[i].n[0] = hp[i].n[1] = 0; hp_snap[i] = 0; hp_snapn[i] = 0; }
    hp_slow_lines = 0;
}

u64 hle_dispatch(const hle_entry *e, u32 *a) {   // EDX:EAX; EDX = hle_ret_hi (0 unless set)
    if (!e->fn) {
        fprintf(stderr, "\n[UNIMPLEMENTED] %s!%s (nargs=%d) called from %08x\n   args: %08x %08x %08x %08x %08x %08x\n",
                e->dll, e->name, e->nargs, a[-1], a[0], a[1], a[2], a[3], a[4], a[5]);
        exit(3);
    }
    if (hle_trace) {
        fprintf(stderr, "[%08x] %s!%s(", a[-1], e->dll, e->name);
        for (int i = 0; i < e->nargs && i < 8; i++) fprintf(stderr, i ? ",%x" : "%x", a[i]);
        fprintf(stderr, ")\n");
    }
    hle_ret_hi = 0;
    if (hle_prof) {
        u64 t0 = hp_now();
        u32 r = e->fn(a);
        hp_slot *s = hp_find(e); int k = hle_prof_render;
        s->ns[k] += hp_now() - t0; s->n[k]++;
        return (u64)hle_ret_hi << 32 | r;
    }
    u32 r = e->fn(a);
    if (hle_trace) fprintf(stderr, "    %s = %x\n", e->name, r);
    return (u64)hle_ret_hi << 32 | r;
}

static u8 *thunk_mem; static size_t thunk_used, thunk_cap;
u32 hle_thunk(const hle_entry *e) {
#ifdef RECOMP_EXEC
    return recomp_hle_addr(e);
#else
    if (!thunk_mem) {
        thunk_cap = 1 << 20;
        thunk_mem = mmap(NULL, thunk_cap, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (thunk_mem == MAP_FAILED) DIE("thunk mmap");
    }
    if (thunk_used + 48 > thunk_cap) DIE("out of thunk space");
    u8 *p = thunk_mem + thunk_used, *s = p;
    if (e->flags & HLE_THIS) { *p++ = 0x58; *p++ = 0x51; *p++ = 0x50; }   // pop eax; push ecx; push eax
    *p++ = 0x89; *p++ = 0xE0;                 // mov eax, esp
    *p++ = 0x83; *p++ = 0xE4; *p++ = 0xF0;    // and esp, -16
    *p++ = 0x83; *p++ = 0xEC; *p++ = 0x04;    // sub esp, 4
    *p++ = 0x50;                              // push eax            (saved esp)
    *p++ = 0x83; *p++ = 0xC0; *p++ = 0x04;    // add eax, 4
    *p++ = 0x50;                              // push eax            (args)
    *p++ = 0x68; memcpy(p, &e, 4); p += 4;    // push entry
    *p++ = 0xE8; { i32 rel = (i32)((u8 *)hle_dispatch - (p + 4)); memcpy(p, &rel, 4); p += 4; }
    *p++ = 0x8B; *p++ = 0x64; *p++ = 0x24; *p++ = 0x08;   // mov esp, [esp+8]
    if ((e->flags & HLE_CDECL) || e->nargs == 0) *p++ = 0xC3;
    else { u16 n = (u16)(e->nargs * 4); *p++ = 0xC2; memcpy(p, &n, 2); p += 2; }
    thunk_used += (p - s + 15) & ~15u;
    return GA(s);
#endif
}

u32 hle_make_vtable(const hle_entry *ents, int n) {
    static struct { const hle_entry *ents; u32 vt; } cache[64]; static int ncache;
    for (int i = 0; i < ncache; i++) if (cache[i].ents == ents) return cache[i].vt;
    u32 *vt = galloc(n * 4);
    for (int i = 0; i < n; i++) vt[i] = hle_thunk(&ents[i]);
    if (ncache < 64) { cache[ncache].ents = ents; cache[ncache].vt = GA(vt); ncache++; }
    return GA(vt);
}

// guest_call_raw(fn, ecx, n, v): pushes v[n-1]..v[0], loads ECX, calls fn, then restores ESP from
// EBP. Like Windows' own callback thunks this tolerates callees that pop the wrong number of bytes:
// the game passes cdecl functions as DLGPROC (0x4f0990) and as thread procs (0x46b770).
#ifndef RECOMP_EXEC
u32 guest_call_raw(u32 fn, u32 ecx, int n, const u32 *v);
__asm__(".text\n.globl guest_call_raw\n.type guest_call_raw,@function\nguest_call_raw:\n"
        "push %ebp\nmov %esp,%ebp\npush %ebx\npush %esi\npush %edi\n"
        "mov 16(%ebp),%eax\nmov 20(%ebp),%edx\n"
        "1: test %eax,%eax\njz 2f\npush -4(%edx,%eax,4)\ndec %eax\njmp 1b\n"
        "2: mov 12(%ebp),%ecx\ncall *8(%ebp)\n"
        "lea -12(%ebp),%esp\npop %edi\npop %esi\npop %ebx\npop %ebp\nret\n");
static u32 call_n(u32 fn, int n, u32 *v) { return guest_call_raw(fn, 0, n, v); }
#endif
u32 guest_call(u32 fn, int nargs, ...) {
    u32 v[8]; va_list ap; va_start(ap, nargs);
    for (int i = 0; i < nargs; i++) v[i] = va_arg(ap, u32);
    va_end(ap);
#ifdef RECOMP_EXEC
    return recomp_guest_call(fn, nargs, v, 0, 0);
#else
    return call_n(fn, nargs, v);
#endif
}
u32 guest_call_this(u32 fn, u32 thisptr, int nargs, ...) {
    u32 v[8]; va_list ap; va_start(ap, nargs);
    for (int i = 0; i < nargs; i++) v[i] = va_arg(ap, u32);
    va_end(ap);
#ifdef RECOMP_EXEC
    return recomp_guest_call(fn, nargs, v, 1, thisptr);
#else
    return guest_call_raw(fn, thisptr, nargs, v);
#endif
}

// ---------------------------------------------------------------------------------------------
// path translation
static int resolve_ci(char *path) {   // fix the case of each component in-place; 1 if it exists
    struct stat st;
    if (!lstat(path, &st) || !stat(path, &st)) return 1;
    char *slash = strrchr(path, '/');
    const char *dir = "."; char *leaf = path;
    if (slash) {
        *slash = 0;
        int ok = (slash == path) ? 1 : resolve_ci(path);
        if (!ok) { *slash = '/'; return 0; }
        dir = (slash == path) ? "/" : path; leaf = slash + 1;
    }
    DIR *d = opendir(dir); int found = 0;
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) if (!strcasecmp(de->d_name, leaf)) { memcpy(leaf, de->d_name, strlen(leaf)); found = 1; break; }
        closedir(d);
    }
    if (slash) *slash = '/';
    return found;
}
int win_path(const char *win, char *out, size_t outsz) {
    size_t rl = strlen(GAME_ROOT_WIN);
    if (!strncasecmp(win, GAME_ROOT_WIN, rl)) { win += rl; while (*win == '\\' || *win == '/') win++; }
    else if (win[0] && win[1] == ':') { win += 2; while (*win == '\\' || *win == '/') win++; }
    while (win[0] == '.' && (win[1] == '\\' || win[1] == '/')) win += 2;
    snprintf(out, outsz, "%s", *win ? win : ".");
    for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
    size_t n = strlen(out); while (n > 1 && out[n - 1] == '/') out[--n] = 0;
    return resolve_ci(out);
}

// ---------------------------------------------------------------------------------------------
// crash reporting
#ifndef RECOMP
static void on_crash(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_; greg_t *r = uc->uc_mcontext.gregs;
    fprintf(stderr, "\n[CRASH] signal %d addr=%p eip=%08x\n  eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x\n",
            sig, si->si_addr, (u32)r[REG_EIP], (u32)r[REG_EAX], (u32)r[REG_EBX], (u32)r[REG_ECX], (u32)r[REG_EDX],
            (u32)r[REG_ESI], (u32)r[REG_EDI], (u32)r[REG_EBP], (u32)r[REG_ESP]);
    u32 *sp = (u32 *)r[REG_ESP];
    fprintf(stderr, "  stack (code-looking words):");
    for (int i = 0, n = 0; i < 400 && n < 16; i++) if (sp[i] >= 0x401000 && sp[i] < 0x56b000) { fprintf(stderr, " %08x", sp[i]); n++; }
    fprintf(stderr, "\n");
    _exit(4);
}

#else
void gheap_init(void);
#ifndef __SWITCH__
static void on_crash(int sig, siginfo_t *si, void *uc_) {
    (void)uc_;
    fprintf(stderr, "\n[CRASH] signal %d host addr=%p (guest %08lx)\n", sig, si->si_addr, (unsigned long)((u8 *)si->si_addr - gbase));
    _exit(4);
}
#endif
#endif
// ---------------------------------------------------------------------------------------------
// PE loading
static void norm_dll(const char *in, char *out) {
    size_t n = strlen(in);
    if (n > 4 && !strcasecmp(in + n - 4, ".dll")) n -= 4;
    for (size_t i = 0; i < n; i++) out[i] = isalnum((u8)in[i]) ? tolower((u8)in[i]) : '_';
    out[n] = 0;
}
static const hle_entry *hle_find(const char *dll, const char *name, u32 ord) {
    for (const hle_entry *const *p = __start_hle_tab; p < __stop_hle_tab; p++) {
        const hle_entry *e = *p;
        if (strcmp(e->dll, dll)) continue;
        if (name ? !strcmp(e->name, name) : (e->ord && e->ord == ord)) return e;
    }
    return NULL;
}

int main(int argc, char **argv) {
#ifdef __SWITCH__
    hle_prof = 1;
#else
    hle_prof = getenv("MBAA_HLEPROF") != NULL;
#endif
#ifdef __SWITCH__
    // Game files (MBAA.exe, *.p, System/, ...) are expected in sdmc:/switch/mbaacc/
    const char *dir = "sdmc:/switch/mbaacc", *exe = "sdmc:/switch/mbaacc/MBAA.exe";
    { void nx_log_init(void); nx_log_init(); }   // port_log.txt, or the PC when started with nxlink -s
#else
    const char *dir = getenv("MBAA_DIR"); if (!dir) dir = "gamedir";
    const char *exe = getenv("MBAA_EXE"); if (!exe) exe = "game/MBAA.exe";
#endif
    hle_trace = getenv("MBAA_TRACE") != NULL;
    (void)argc; (void)argv;

    int fd = open(exe, O_RDONLY); if (fd < 0) DIE("cannot open %s", exe);
    struct stat st; fstat(fd, &st);
    u8 *file = malloc(st.st_size);
    if (read(fd, file, st.st_size) != st.st_size) DIE("short read");
    close(fd);
    if (chdir(dir)) DIE("cannot chdir to %s", dir);

    u8 *nt = file + *(u32 *)(file + 0x3c);
    u16 nsec = *(u16 *)(nt + 6), optsz = *(u16 *)(nt + 0x14);
    u8 *opt = nt + 0x18;
    u32 entry = *(u32 *)(opt + 0x10), base = *(u32 *)(opt + 0x1c), imgsz = *(u32 *)(opt + 0x38), hdrsz = *(u32 *)(opt + 0x3c);
    if (base != IMAGE_BASE) DIE("unexpected image base %x", base);
#ifdef RECOMP
    gheap_init(); (void)imgsz;
    void *img = G(base);
#else
    void *img = mmap((void *)(uintptr_t)base, imgsz, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (img != (void *)(uintptr_t)base) DIE("cannot map image at %x", base);
#endif
    memcpy(img, file, hdrsz);
    u8 *sec = opt + optsz;
    for (int i = 0; i < nsec; i++, sec += 40) {
        u32 va = *(u32 *)(sec + 12), rawsz = *(u32 *)(sec + 16), raw = *(u32 *)(sec + 20), vsz = *(u32 *)(sec + 8);
        if (rawsz > vsz && vsz) rawsz = vsz;
        if (raw && rawsz) memcpy((u8 *)img + va, file + raw, rawsz);
    }

    // imports
    u32 imp_rva = *(u32 *)(opt + 0x60 + 8 * 1);
    int missing = 0, total = 0;
    for (u32 *d = (u32 *)((u8 *)img + imp_rva); d[3]; d += 5) {
        char dll[64]; norm_dll((char *)img + d[3], dll);
        u32 *names = (u32 *)((u8 *)img + (d[0] ? d[0] : d[4])), *iat = (u32 *)((u8 *)img + d[4]);
        for (; *names; names++, iat++) {
            const char *name = NULL; u32 ord = 0; total++;
            if (*names & 0x80000000u) ord = *names & 0xffff; else name = (char *)img + *names + 2;
            const hle_entry *e = hle_find(dll, name, ord);
            if (!e) {
                hle_entry *u = calloc(1, sizeof *u); char buf[32];
                u->dll = strdup(dll);
                if (name) u->name = strdup(name); else { snprintf(buf, sizeof buf, "ord%u", ord); u->name = strdup(buf); }
                e = u; missing++;
                if (getenv("MBAA_LIST_MISSING")) fprintf(stderr, "missing: %s!%s\n", u->dll, u->name);
            }
            *iat = hle_thunk(e);
        }
    }
    LOG("loaded %s: %d imports, %d not implemented yet", exe, total, missing);
    free(file);

#ifndef __SWITCH__
    struct sigaction sa = {0}; sa.sa_sigaction = on_crash; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGFPE, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
#endif

    teb_create_for_this_thread();
#ifdef RECOMP_EXEC
    recomp_run(base + entry);
#else
    ((void (*)(void))(uintptr_t)(base + entry))();
#endif
    return 0;
}
