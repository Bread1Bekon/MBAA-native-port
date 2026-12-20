// Core definitions shared by the whole HLE runtime.
//
// The runtime is written so the same code serves two execution modes:
//   NATIVE (now):   32-bit Linux process, MBAA.exe mapped at 0x400000 and executed directly.
//                   Guest pointer == host pointer.
//   RECOMP (later): 64-bit / AArch64 process, x86 code statically recompiled to C, guest memory
//                   lives at `gbase`. Guest pointers are 32-bit offsets.
//
// RULES (keep the code valid for both modes):
//   * Anything the guest can see is `u32`, never a host pointer type. Structs shared with the guest
//     must be declared with fixed-width fields (pointers as u32) so their layout matches Win32.
//   * Convert with G(addr) (guest -> host pointer) and GA(ptr) (host -> guest address).
//   * Memory the guest will read/write/free must come from galloc(), not malloc().
//   * Host-only state (SDL/GL objects, FILE*, pthread things) lives in host tables; the guest gets
//     a handle (u32) or a guest object whose fields are indices into those tables.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;   typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t i8;    typedef int16_t i16;  typedef int32_t i32;  typedef int64_t i64;

#ifdef RECOMP
extern u8 *gbase;
#define G(a)  ((void *)(gbase + (u32)(a)))
#define GA(p) ((u32)((u8 *)(p) - gbase))
#else
#define G(a)  ((void *)(uintptr_t)(u32)(a))
#define GA(p) ((u32)(uintptr_t)(p))
#endif
#define GN(a)   ((a) ? G(a) : NULL)          // NULL-preserving
#define GS(a)   ((char *)G(a))               // guest C string
#define GU32(a) (*(u32 *)G(a))
#define GU16(a) (*(u16 *)G(a))
#define GU8(a)  (*(u8 *)G(a))
#define GF32(a) (*(float *)G(a))

// ---- HLE function registration -------------------------------------------------------------
// Every Win32 import / COM method is a C function  u32 fn(u32 *a)  where a[0..] are the stack
// arguments exactly as the guest pushed them (a[-1] is the guest return address).
// The return value goes to EAX.
typedef u32 (*hle_fn)(u32 *a);
typedef struct hle_entry {
    const char *dll;   // normalised: lowercase, no ".dll", non-alnum -> '_'  (kernel32, d3dx9_36, ws2_32)
    const char *name;
    u32 ord;           // nonzero for imports that the exe references by ordinal
    hle_fn fn;         // NULL => unimplemented (abort with a message when called)
    int nargs;         // number of 4-byte stack slots (stdcall pops them)
    int flags;
} hle_entry;
#define HLE_CDECL 1    // caller cleans the stack
#define HLE_THIS  2    // thiscall: `this` arrives in ECX and is exposed as a[0]; nargs counts it

#define HLE_REG_(id, dllstr, namestr, ord_, nargs_, flags_)                                         \
    static u32 hle_##id(u32 *a);                                                                    \
    static const hle_entry hle_e_##id = {dllstr, namestr, ord_, hle_##id, nargs_, flags_};          \
    static const hle_entry *const hle_p_##id __attribute__((used, section("hle_tab"))) = &hle_e_##id; \
    static u32 hle_##id(u32 *a)

// stdcall import by name:            HLE(kernel32, Sleep, 1) { usleep(a[0]*1000); return 0; }
#define HLE(dll, name, nargs)            HLE_REG_(dll##_##name, #dll, #name, 0, nargs, 0)
// cdecl import by name (wsprintfA):   HLE_C(user32, wsprintfA) { ... }
#define HLE_C(dll, name)                 HLE_REG_(dll##_##name, #dll, #name, 0, 0, HLE_CDECL)
// stdcall import by ordinal:          HLE_ORD(ws2_32, 115, WSAStartup, 2) { ... }
#define HLE_ORD(dll, ord, name, nargs)   HLE_REG_(dll##_##name, #dll, #name, ord, nargs, 0)
// stub: logs the first call, returns a constant
#define HLE_STUB(dll, name, nargs, ret)                                                             \
    HLE(dll, name, nargs) { (void)a; static int once; if (!once) { once = 1; LOG("stub %s!%s", #dll, #name); } return (u32)(ret); }

// Tables of methods for host-implemented COM / C++ interfaces.
#define METHOD(iface, fn, nargs)       {#iface, #fn, 0, fn, nargs, 0}          // COM (stdcall, this on stack)
#define METHOD_THIS(iface, fn, nargs)  {#iface, #fn, 0, fn, nargs, HLE_THIS}   // C++ thiscall (Steam)
#define METHOD_TODO(iface, name, nargs){#iface, #name, 0, NULL, nargs, 0}      // aborts with the name if called
// Returns a guest address of a u32[n] vtable whose slots call the given entries. Cached per `ents`.
u32 hle_make_vtable(const hle_entry *ents, int n);
// For functions returning a 64-bit value (uint64 / SteamAPICall_t) in EDX:EAX: set the high half
// here before returning the low half. Reset to 0 before every HLE call.
extern __thread u32 hle_ret_hi;
// Guest-callable address for one entry.
u32 hle_thunk(const hle_entry *e);

// ---- calling back into the guest -----------------------------------------------------------
u32 guest_call(u32 fn, int nargs, ...);                 // stdcall guest function
u32 guest_call_this(u32 fn, u32 thisptr, int nargs, ...); // thiscall guest method (nargs excludes this)

// ---- guest memory --------------------------------------------------------------------------
void *galloc(u32 size);            // zero-initialised, guest-visible
void *grealloc(void *p, u32 size);
void  gfree(void *p);
u32   gsize(void *p);
u32   gstrdup(const char *s);

// ---- per-thread state ----------------------------------------------------------------------
void teb_destroy_for_this_thread(void);  // call last on a guest thread that returns
u32  teb_create_for_this_thread(void);   // allocates a TEB, points FS at it; call first on every guest thread
u32  teb(void);                          // guest address of the current thread's TEB
#define TEB_LASTERROR 0x34
#define TEB_TLSSLOTS  0xE10
static inline void set_last_error(u32 e) { GU32(teb() + TEB_LASTERROR) = e; }

// ---- paths ---------------------------------------------------------------------------------
// Translate a Windows path (".\System\x.dat", "C:\MBAA\0000.p", any case) to a host path relative
// to the game directory. Resolves case-insensitively. Returns 1 if the target exists.
int win_path(const char *win, char *out, size_t outsz);
#define GAME_ROOT_WIN "C:\\MBAA"
#define IMAGE_BASE 0x400000u

// ---- logging -------------------------------------------------------------------------------
extern int hle_trace;   // env MBAA_TRACE=1: log every HLE call
#define LOG(fmt, ...)  fprintf(stderr, "[hle] " fmt "\n", ##__VA_ARGS__)
#define DIE(fmt, ...)  do { fprintf(stderr, "[FATAL] " fmt "\n", ##__VA_ARGS__); fflush(stderr); abort(); } while (0)
