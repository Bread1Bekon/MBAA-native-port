// Small helpers shared by the host-implemented COM modules (d3d9, d3dx9, dsound, dinput).
//
// Vtable tables are written in header order with one entry per slot:
//     IMPL(IDirect3DDevice9, Clear, 7)           -> calls static u32 IDirect3DDevice9_Clear(u32 *a)
//     METHOD_TODO(IDirect3DDevice9, DrawPrimitive, 4)
// and tagged with a `// vtable: IFACE` comment on the line that opens the array, so
// `python3 tools/com_vtables.py check runtime/*.c` can verify names, order and nargs against the
// mingw-w64 headers. nargs counts `this`. A method shared by several interfaces is bound by
// defining an alias:  #define IDirect3DTexture9_AddRef com_AddRef
#pragma once
#include "guest.h"

#define IMPL(iface, m, nargs) {#iface, #m, 0, iface##_##m, nargs, 0}

typedef struct { u32 Data1; u16 Data2, Data3; u8 Data4[8]; } WGUID;
_Static_assert(sizeof(WGUID) == 16, "GUID");

static inline int guid_eq(u32 g, const WGUID *r) { return g && !memcmp(G(g), r, 16); }
static inline const char *guid_str(u32 g, char *buf) {   // buf >= 40
    if (!g) return "(null)";
    if (g < 0x10000) { sprintf(buf, "#%u", g); return buf; }   // DIPROP_* style MAKEDIPROP(n)
    const WGUID *p = G(g);
    sprintf(buf, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", p->Data1, p->Data2, p->Data3, p->Data4[0],
            p->Data4[1], p->Data4[2], p->Data4[3], p->Data4[4], p->Data4[5], p->Data4[6], p->Data4[7]);
    return buf;
}
static const WGUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

static inline float u2f(u32 u) { float f; memcpy(&f, &u, 4); return f; }
static inline u32 f2u(float f) { u32 u; memcpy(&u, &f, 4); return u; }

// Every guest COM object starts with { vtbl, refcount }.
typedef struct { u32 vtbl, refs; } com_hdr;
static inline void *com_new_(const hle_entry *tab, int n, u32 size) {
    com_hdr *o = galloc(size);
    o->vtbl = hle_make_vtable(tab, n);
    o->refs = 1;
    return o;
}
#define COM_NEW(tab, type) ((type *)com_new_(tab, (int)(sizeof(tab) / sizeof((tab)[0])), sizeof(type)))
#define COM_OBJ(type, a0)  ((type *)G(a0))
static inline u32 com_AddRef(u32 *a) { return ++((com_hdr *)G(a[0]))->refs; }
// Release for objects that are never destroyed (singletons) or whose memory may simply leak.
static inline u32 com_Release_keep(u32 *a) { com_hdr *o = G(a[0]); return o->refs ? --o->refs : 0; }

// Calls another module's HLE export directly (e.g. kernel32!SetEvent), with a[] as the guest
// argument array. Only for host threads that have a TEB (teb_create_for_this_thread).
extern const hle_entry *const __start_hle_tab[], *const __stop_hle_tab[];
static inline const hle_entry *hle_lookup(const char *dll, const char *name) {
    for (const hle_entry *const *p = __start_hle_tab; p < __stop_hle_tab; p++)
        if (!strcmp((*p)->dll, dll) && !strcmp((*p)->name, name)) return *p;
    return NULL;
}
