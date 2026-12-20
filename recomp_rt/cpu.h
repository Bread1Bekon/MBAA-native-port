// CPU state + helper semantics used by the statically recompiled x86 code (tools/recomp/emit.py output).
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef uint8_t u8;   typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t i8;    typedef int16_t i16;  typedef int32_t i32;  typedef int64_t i64;

typedef union { u32 d; u16 w; struct { u8 l, h; }; } reg_t;
typedef union {
    u8 b[16]; i8 sb[16]; u16 w[8]; i16 sw[8]; u32 d[4]; i32 sd[4]; u64 q[2]; i64 sq[2]; float f[4]; double pd[2];
} xmm_t;

typedef struct CPU {
    reg_t r[8];                 // eax ecx edx ebx esp ebp esi edi
    u8 cf, pf, af, zf, sf, of, df, pad_;
    u32 fs_base;
    u8 *base;                   // guest memory base
    u32 mxcsr; u16 fcw, fsw; int ftop;
    double st[8];
    xmm_t xmm[8] __attribute__((aligned(16)));
    u32 tid;
} CPU;

#define EAX c->r[0].d
#define ECX c->r[1].d
#define EDX c->r[2].d
#define EBX c->r[3].d
#define ESP c->r[4].d
#define EBP c->r[5].d
#define ESI c->r[6].d
#define EDI c->r[7].d
#define AX c->r[0].w
#define CX c->r[1].w
#define DX c->r[2].w
#define BX c->r[3].w
#define SP c->r[4].w
#define BP c->r[5].w
#define SI c->r[6].w
#define DI c->r[7].w
#define AL c->r[0].l
#define CL c->r[1].l
#define DL c->r[2].l
#define BL c->r[3].l
#define AH c->r[0].h
#define CH c->r[1].h
#define DH c->r[2].h
#define BH c->r[3].h
#define X(n) c->xmm[n]

typedef u8 __attribute__((may_alias)) a_u8;
typedef u16 __attribute__((may_alias, aligned(1))) a_u16;
typedef u32 __attribute__((may_alias, aligned(1))) a_u32;
typedef u64 __attribute__((may_alias, aligned(1))) a_u64;
typedef float __attribute__((may_alias, aligned(1))) a_f32;
typedef double __attribute__((may_alias, aligned(1))) a_f64;
typedef xmm_t __attribute__((may_alias, aligned(1))) a_xmm;
// `mem` is a local `u8 *const mem = c->base` in every generated function
#define M8(a)   (*(a_u8 *)(mem + (u32)(a)))
#define M16(a)  (*(a_u16 *)(mem + (u32)(a)))
#define M32(a)  (*(a_u32 *)(mem + (u32)(a)))
#define M64(a)  (*(a_u64 *)(mem + (u32)(a)))
#define MF32(a) (*(a_f32 *)(mem + (u32)(a)))
#define MF64(a) (*(a_f64 *)(mem + (u32)(a)))
#define MX(a)   (*(a_xmm *)(mem + (u32)(a)))
#define PAR(x)  ((u8)!__builtin_parity((u8)(x)))

typedef void (*recomp_fn)(CPU *);
void call_indirect(CPU *c, u32 target);   // return address already pushed
void cpu_trap(CPU *c, u32 addr, const char *why) __attribute__((noreturn, cold));
void cpu_cpuid(CPU *c);
#ifdef RECOMP_TRACE
void cpu_trace(CPU *c, u32 addr);
#define TR(a) cpu_trace(c, a)
#else
#define TR(a)
#endif

// ---- division ---------------------------------------------------------------------------------
static inline void op_div32(CPU *c, u32 d, u32 at) {
    if (!d) cpu_trap(c, at, "div by zero");
    u64 n = ((u64)EDX << 32) | EAX, q = n / d;
    if (q > 0xffffffffu) cpu_trap(c, at, "div overflow");
    EAX = (u32)q; EDX = (u32)(n % d);
}
static inline void op_idiv32(CPU *c, i32 d, u32 at) {
    if (!d) cpu_trap(c, at, "idiv by zero");
    i64 n = (i64)(((u64)EDX << 32) | EAX);
    if (d == -1 && n == INT64_MIN) cpu_trap(c, at, "idiv overflow");
    i64 q = n / d;
    if (q != (i32)q) cpu_trap(c, at, "idiv overflow");
    EAX = (u32)q; EDX = (u32)(n % d);
}
static inline void op_div16(CPU *c, u16 d, u32 at) {
    if (!d) cpu_trap(c, at, "div by zero");
    u32 n = ((u32)DX << 16) | AX, q = n / d;
    if (q > 0xffff) cpu_trap(c, at, "div overflow");
    AX = (u16)q; DX = (u16)(n % d);
}
static inline void op_idiv16(CPU *c, i16 d, u32 at) {
    if (!d) cpu_trap(c, at, "idiv by zero");
    i32 n = (i32)(((u32)DX << 16) | AX), q = n / d;
    if (q != (i16)q) cpu_trap(c, at, "idiv overflow");
    AX = (u16)q; DX = (u16)(n % d);
}
static inline void op_div8(CPU *c, u8 d, u32 at) {
    if (!d) cpu_trap(c, at, "div by zero");
    u16 n = AX, q = n / d;
    if (q > 0xff) cpu_trap(c, at, "div overflow");
    AL = (u8)q; AH = (u8)(n % d);
}
static inline void op_idiv8(CPU *c, i8 d, u32 at) {
    if (!d) cpu_trap(c, at, "idiv by zero");
    i16 n = (i16)AX, q = n / d;
    if (q != (i8)q) cpu_trap(c, at, "idiv overflow");
    AL = (u8)q; AH = (u8)(n % d);
}

// ---- rare shifts (flags: CF/OF only where cheap) ------------------------------------------------
static inline u32 op_rcl(CPU *c, u32 a, u32 n, int bits) {
    n = (n & 31) % (bits + 1); if (!n) return a;
    u64 mask = (1ull << (bits + 1)) - 1, t = ((u64)c->cf << bits) | a;
    t = ((t << n) | (t >> (bits + 1 - n))) & mask;
    c->cf = (u8)(t >> bits); u32 r = (u32)(t & (mask >> 1));
    c->of = (u8)(((r >> (bits - 1)) & 1) ^ c->cf);
    return r;
}
static inline u32 op_rcr(CPU *c, u32 a, u32 n, int bits) {
    n = (n & 31) % (bits + 1); if (!n) return a;
    u64 mask = (1ull << (bits + 1)) - 1, t = ((u64)c->cf << bits) | a;
    c->of = (u8)(((a >> (bits - 1)) & 1) ^ c->cf);
    t = ((t >> n) | (t << (bits + 1 - n))) & mask;
    c->cf = (u8)(t >> bits);
    return (u32)(t & (mask >> 1));
}
static inline u32 op_shld32(CPU *c, u32 a, u32 b, u32 n) {
    n &= 31; if (!n) return a;
    u32 r = (a << n) | (b >> (32 - n));
    c->cf = (a >> (32 - n)) & 1; c->zf = r == 0; c->sf = r >> 31; c->pf = PAR(r); c->of = ((a ^ r) >> 31) & 1;
    return r;
}
static inline u32 op_shrd32(CPU *c, u32 a, u32 b, u32 n) {
    n &= 31; if (!n) return a;
    u32 r = (a >> n) | (b << (32 - n));
    c->cf = (a >> (n - 1)) & 1; c->zf = r == 0; c->sf = r >> 31; c->pf = PAR(r); c->of = ((a ^ r) >> 31) & 1;
    return r;
}

// ---- string ops ---------------------------------------------------------------------------------
static inline void op_rep_movs(CPU *c, int sz) {
    u8 *mem = c->base; u32 n = ECX;
    if (!n) return;
    if (!c->df) {
        u32 bytes = n * sz;
        if (EDI <= ESI || EDI - ESI >= bytes) memmove(mem + EDI, mem + ESI, bytes);
        else for (u32 i = 0; i < bytes; i += sz) memcpy(mem + (u32)(EDI + i), mem + (u32)(ESI + i), sz);   // overlapping forward copy replicates
        ESI += bytes; EDI += bytes;
    } else {
        for (u32 i = 0; i < n; i++) { memmove(mem + EDI, mem + ESI, sz); ESI -= sz; EDI -= sz; }
    }
    ECX = 0;
}
static inline void op_rep_stos(CPU *c, int sz) {
    u8 *mem = c->base; u32 n = ECX; i32 step = c->df ? -sz : sz;
    for (; n; n--) { memcpy(mem + EDI, &c->r[0], sz); EDI += step; }
    ECX = 0;
}
static inline void op_flags_sub(CPU *c, u32 a, u32 b, int bits) {
    u32 m = bits == 32 ? 0xffffffffu : (1u << bits) - 1; u32 r = (a - b) & m;
    c->cf = a < b; c->zf = r == 0; c->sf = (r >> (bits - 1)) & 1; c->pf = PAR(r);
    c->of = (((a ^ b) & (a ^ r)) >> (bits - 1)) & 1; c->af = ((a ^ b ^ r) >> 4) & 1;
}
static inline u32 ld_sz(u8 *p, int sz) { u32 v = 0; memcpy(&v, p, sz); return v; }
// rep: 0 none, 1 repe, 2 repne
static inline void op_cmps(CPU *c, int sz, int rep) {
    u8 *mem = c->base; i32 step = c->df ? -sz : sz;
    if (rep && !ECX) return;
    for (;;) {
        u32 a = ld_sz(mem + ESI, sz), b = ld_sz(mem + EDI, sz);
        ESI += step; EDI += step; op_flags_sub(c, a, b, sz * 8);
        if (!rep) break;
        if (!--ECX) break;
        if ((rep == 1) != c->zf) break;
    }
}
static inline void op_scas(CPU *c, int sz, int rep) {
    u8 *mem = c->base; i32 step = c->df ? -sz : sz;
    u32 a = sz == 4 ? EAX : sz == 2 ? AX : AL;
    if (rep && !ECX) return;
    for (;;) {
        u32 b = ld_sz(mem + EDI, sz);
        EDI += step; op_flags_sub(c, a, b, sz * 8);
        if (!rep) break;
        if (!--ECX) break;
        if ((rep == 1) != c->zf) break;
    }
}

// ---- eflags image ---------------------------------------------------------------------------------
static inline u32 op_get_eflags(CPU *c) {
    return 0x202 | c->cf | (c->pf << 2) | (c->af << 4) | (c->zf << 6) | (c->sf << 7) | (c->df << 10) | (c->of << 11);
}
static inline void op_set_eflags(CPU *c, u32 f) {
    c->cf = f & 1; c->pf = (f >> 2) & 1; c->af = (f >> 4) & 1; c->zf = (f >> 6) & 1; c->sf = (f >> 7) & 1; c->df = (f >> 10) & 1; c->of = (f >> 11) & 1;
}

// ---- SSE helpers ------------------------------------------------------------------------------------
static inline u32 op_cvtt32(double x) { return (x >= -2147483648.0 && x < 2147483648.0) ? (u32)(i32)x : 0x80000000u; }
static inline u32 op_cvt32(double x) { double r = nearbyint(x); return (r >= -2147483648.0 && r < 2147483648.0) ? (u32)(i32)r : 0x80000000u; }
#define COMI(a, b) do { __typeof__(a) a_ = (a), b_ = (b); if (a_ != a_ || b_ != b_) { c->zf = c->pf = c->cf = 1; } \
    else { c->zf = a_ == b_; c->pf = 0; c->cf = a_ < b_; } c->of = c->sf = c->af = 0; } while (0)

// ---- x87 ----------------------------------------------------------------------------------------------
#define ST(i) c->st[(c->ftop + (i)) & 7]
// precision control: 00 = 24-bit (what D3D9 selects unless FPU_PRESERVE), otherwise treat as double
static inline double fpr(CPU *c, double x) { return (c->fcw & 0x300) ? x : (double)(float)x; }
static inline void fpush(CPU *c, double v) { c->ftop = (c->ftop - 1) & 7; c->st[c->ftop] = v; }
static inline double fpop(CPU *c) { double v = c->st[c->ftop]; c->ftop = (c->ftop + 1) & 7; return v; }
static inline void fcompare(CPU *c, double a, double b) {
    c->fsw &= ~0x4500;
    if (a != a || b != b) c->fsw |= 0x4500; else if (a < b) c->fsw |= 0x0100; else if (a == b) c->fsw |= 0x4000;
}
static inline u16 fget_sw(CPU *c) { return (u16)((c->fsw & ~0x3800) | (c->ftop << 11)); }
static inline double fround(CPU *c, double x) {
    switch ((c->fcw >> 10) & 3) { case 1: return floor(x); case 2: return ceil(x); case 3: return trunc(x); }
    return nearbyint(x);
}
static inline u32 fto_i32(CPU *c, double x) { double r = fround(c, x); return (r >= -2147483648.0 && r < 2147483648.0) ? (u32)(i32)r : 0x80000000u; }
static inline u16 fto_i16(CPU *c, double x) { double r = fround(c, x); return (r >= -32768.0 && r < 32768.0) ? (u16)(i16)r : 0x8000; }
static inline u64 fto_i64(CPU *c, double x) { double r = fround(c, x); return (r >= -9223372036854775808.0 && r < 9223372036854775808.0) ? (u64)(i64)r : 0x8000000000000000ull; }
static inline void fxam(CPU *c) {
    double v = ST(0); c->fsw &= ~0x4700;
    if (signbit(v)) c->fsw |= 0x0200;
    if (v != v) c->fsw |= 0x0100; else if (isinf(v)) c->fsw |= 0x0500; else if (v == 0) c->fsw |= 0x4000; else c->fsw |= 0x0400;
}
double f80_load(const u8 *p);
void f80_store(u8 *p, double v);
