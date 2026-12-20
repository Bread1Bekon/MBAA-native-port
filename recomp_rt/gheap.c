#include <stdio.h>
// Guest address space + heap for RECOMP builds: one flat block at `gbase`; guest addresses are
// offsets into it. The PE image sits at its preferred base, the heap above it.
#define _GNU_SOURCE
#include "../runtime/guest.h"
#include <pthread.h>
#ifdef __SWITCH__
#include <malloc.h>
#else
#include <sys/mman.h>
#endif

u8 *gbase;
static u32 GUEST_SIZE = 0x40000000u;  // 1 GiB of guest address space (committed lazily on Linux)
#define HEAP_START 0x02000000u

// Boundary-tag allocator. Chunk: [u32 prev_size][u32 size|used] payload...   (sizes include the header)
typedef struct { u32 prev_size, size; } chunk;
typedef struct { u32 next, prev; } flink;        // lives in the payload of a free chunk (guest offsets)
#define NBINS 32
static u32 bins[NBINS], heap_top, heap_peak;
static pthread_mutex_t hlock = PTHREAD_MUTEX_INITIALIZER;
#define CH(off)   ((chunk *)(gbase + (off)))
#define FL(off)   ((flink *)(gbase + (off) + 8))
#define SZ(off)   (CH(off)->size & ~1u)
#define USED(off) (CH(off)->size & 1u)
static int bin_of(u32 sz) { return 31 - __builtin_clz(sz); }

void gheap_init(void) {
#ifdef __SWITCH__
    // No lazy commit here: take one block from the libnx heap. Needs application mode (title override);
    // applet mode only has ~400 MB.
    extern char *fake_heap_start, *fake_heap_end;   // libnx heap bounds
    void nx_fatal_screen(const char *msg);
    int nx_applet_type(void);
    unsigned long long heap = (unsigned long long)(fake_heap_end - fake_heap_start);
    LOG("switch: applet type %d, process heap %llu MiB", nx_applet_type(), heap >> 20);
    static char msg[512];
    if (heap < (900ull << 20)) {
        snprintf(msg, sizeof msg,
                 "Not enough memory: this process only has %llu MiB.\n\n"
                 "Homebrew started from the Album runs in applet mode with very little memory.\n"
                 "Start the homebrew menu through a game instead: hold R while launching any\n"
                 "installed game, then run mbaacc from there.", heap >> 20);
        nx_fatal_screen(msg);
    }
    // The game peaks at roughly 250 MiB of guest address space in a match; textures and thread stacks need the rest.
    GUEST_SIZE = heap >= (2048ull << 20) ? 0x40000000u : 0x20000000u;
    for (; GUEST_SIZE >= 0x18000000u; GUEST_SIZE -= 0x08000000u)
        if ((gbase = memalign(0x10000, GUEST_SIZE))) break;
    if (!gbase) { snprintf(msg, sizeof msg, "Cannot allocate the game's memory block (heap %llu MiB).", heap >> 20); nx_fatal_screen(msg); }
    memset(gbase, 0, 0x02000000u);
    LOG("guest memory: %u MiB", GUEST_SIZE >> 20);
#else
    gbase = mmap(NULL, GUEST_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (gbase == MAP_FAILED) DIE("cannot reserve guest memory");
    mprotect(gbase, 0x10000, PROT_NONE);        // null-pointer guard
#endif
    heap_top = HEAP_START + 8;                  // payloads end up 16-byte aligned
}
static void unlink_free(u32 c) {
    flink *f = FL(c);
    if (f->prev) FL(f->prev)->next = f->next; else bins[bin_of(SZ(c))] = f->next;
    if (f->next) FL(f->next)->prev = f->prev;
}
static void link_free(u32 c) {
    int b = bin_of(SZ(c)); flink *f = FL(c);
    f->prev = 0; f->next = bins[b];
    if (bins[b]) FL(bins[b])->prev = c;
    bins[b] = c;
}
static u32 alloc_chunk(u32 need) {
    for (int b = bin_of(need); b < NBINS; b++) {
        int scan = 0;
        for (u32 c = bins[b]; c && scan < 64; c = FL(c)->next, scan++) {
            u32 sz = SZ(c);
            if (sz < need) continue;
            unlink_free(c);
            if (sz - need >= 32) {              // split
                u32 r = c + need;
                CH(r)->prev_size = need; CH(r)->size = sz - need;
                if (r + (sz - need) < heap_top) CH(r + (sz - need))->prev_size = sz - need;
                link_free(r); sz = need;
            }
            CH(c)->size = sz | 1;
            return c;
        }
    }
    u32 c = heap_top;
    if ((u64)c + need + 16 > GUEST_SIZE) return 0;
    u32 prev = CH(c)->prev_size;                // set when the previous top chunk was created
    heap_top += need;
    CH(c)->prev_size = prev; CH(c)->size = need | 1;
    CH(heap_top)->prev_size = need;
    if (heap_top > heap_peak) heap_peak = heap_top;
    return c;
}
void *galloc(u32 size) {
    u32 need = (size + 8 + 15) & ~15u; if (need < 32) need = 32;
    pthread_mutex_lock(&hlock);
    u32 c = alloc_chunk(need);
    pthread_mutex_unlock(&hlock);
    if (!c) DIE("guest heap exhausted (request %u bytes)", size);
    memset(gbase + c + 8, 0, SZ(c) - 8);
    return gbase + c + 8;
}
void gfree(void *p) {
    if (!p) return;
    u32 c = GA(p) - 8;
    pthread_mutex_lock(&hlock);
    if (!USED(c)) DIE("double free of guest block %08x", c + 8);
    u32 sz = SZ(c), n = c + sz;
    if (n < heap_top && !USED(n)) { unlink_free(n); sz += SZ(n); }
    u32 ps = CH(c)->prev_size;
    if (ps && !USED(c - ps)) { c -= ps; unlink_free(c); sz += ps; }
    if (c + sz >= heap_top) { heap_top = c; }                    // give back to the wilderness
    else { CH(c)->size = sz; CH(c + sz)->prev_size = sz; link_free(c); }
    pthread_mutex_unlock(&hlock);
}
u32 gsize(void *p) { return SZ(GA(p) - 8) - 8; }
void *grealloc(void *p, u32 size) {
    if (!p) return galloc(size);
    u32 old = gsize(p);
    if (size <= old) return p;
    void *q = galloc(size > old * 2 ? size : old * 2 > size ? (size + old / 2) : size);
    memcpy(q, p, old);
    gfree(p);
    return q;
}
u32 gheap_peak_bytes(void) { return heap_peak - HEAP_START; }
