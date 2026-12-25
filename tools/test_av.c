// Standalone self-test for the dsound mixer, the d3dx9 math HLE functions and dinput/xinput (through an
// SDL virtual joystick). Calls the HLE entry
// points / COM vtables directly (no guest code), with a stub of the loader's guest API.
//
// Build + run (from the project root, after `make build/hle_dsound.o build/hle_d3dx9.o`), with the 32-bit
// compiler and libraries from the top of the Makefile (CC, LIBS):
//   $CC -std=gnu11 -O1 -g -fno-pie -no-pie -msse2 -mfpmath=sse -Iruntime
//       tools/test_av.c build/hle_dsound.o build/hle_d3dx9.o build/hle_dinput.o build/hle_xinput.o -o build/test_av $LIBS && ./build/test_av
// Does not link at the moment: hle_d3dx9.o now needs gfx functions that this file does not stub.
#define _GNU_SOURCE
#include "../runtime/com_util.h"
#include "../runtime/d3d9_types.h"
#include <malloc.h>
#include <math.h>
#include <stdarg.h>
#include <SDL2/SDL.h>

// ---- stub guest API ---------------------------------------------------------------------------------
int hle_trace;
void *galloc(u32 n) { return calloc(1, n ? n : 1); }
void *grealloc(void *p, u32 n) { return realloc(p, n ? n : 1); }
void gfree(void *p) { free(p); }
u32 gsize(void *p) { return malloc_usable_size(p); }
u32 gstrdup(const char *s) { return GA(strdup(s)); }
u32 hle_make_vtable(const hle_entry *e, int n) {   // slots hold the entry pointers (called via call())
    u32 *vt = galloc(n * 4);
    for (int i = 0; i < n; i++) vt[i] = GA(&e[i]);
    return GA(vt);
}
u32 hle_thunk(const hle_entry *e) { return GA(e); }
u32 guest_call(u32 fn, int nargs, ...) {   // native mode: "guest" callbacks are host stdcall functions here
    va_list ap; va_start(ap, nargs); u32 x = va_arg(ap, u32), y = va_arg(ap, u32); va_end(ap);
    if (nargs != 2) abort();
    return ((u32 __attribute__((stdcall)) (*)(u32, u32))(uintptr_t)fn)(x, y);
}
u32 guest_call_this(u32 fn, u32 t, int nargs, ...) { abort(); }
static u32 fake_teb[0x400];
u32 teb(void) { return GA(fake_teb); }
u32 teb_create_for_this_thread(void) { return teb(); }
int win_path(const char *w, char *o, size_t n) { return 0; }

static int events[8];
HLE(kernel32, SetEvent, 1) { if (a[0] < 8) events[a[0]]++; return 1; }

extern int dsound_manual_mix;
void dsound_mix(i16 *out, int frames);

// ---- helpers ------------------------------------------------------------------------------------------
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static u32 vcall(const hle_entry *e, int n, u32 *args) {
    u32 buf[16] = {0};
    memcpy(buf + 1, args, n * 4);
    return e->fn(buf + 1);
}
static u32 imp(const char *dll, const char *name, int n, ...) {
    const hle_entry *e = hle_lookup(dll, name);
    if (!e) { printf("missing %s!%s\n", dll, name); exit(1); }
    if (e->nargs != n) { printf("%s!%s nargs %d != %d\n", dll, name, e->nargs, n); exit(1); }
    u32 args[16]; va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) args[i] = va_arg(ap, u32);
    va_end(ap);
    return vcall(e, n, args);
}
// COM call: slot index, nargs including this; checks the table agrees with the caller's count
static u32 com(u32 obj, int slot, const char *name, int n, ...) {
    const hle_entry *e = G(GU32(GU32(obj) + slot * 4));
    if (strcmp(e->name, name) || e->nargs != n) { printf("vtable slot %d is %s/%d, expected %s/%d\n", slot, e->name, e->nargs, name, n); exit(1); }
    if (!e->fn) { printf("%s not implemented\n", name); exit(1); }
    u32 args[16]; va_list ap; va_start(ap, n);
    args[0] = obj;
    for (int i = 1; i < n; i++) args[i] = va_arg(ap, u32);
    va_end(ap);
    return vcall(e, n, args);
}
static u32 *gu32(void) { return galloc(4); }

// IDirectSound8 / IDirectSoundBuffer8 / IDirectSoundNotify slots
enum { QI = 0, ADDREF = 1, RELEASE = 2 };
enum { DS_CREATESOUNDBUFFER = 3, DS_DUPLICATE = 5, DS_SETCOOP = 6 };
enum { B_GETCURPOS = 4, B_GETFORMAT = 5, B_GETFREQ = 8, B_GETSTATUS = 9, B_LOCK = 11, B_PLAY = 12, B_SETCURPOS = 13,
       B_SETFORMAT = 14, B_SETVOLUME = 15, B_SETPAN = 16, B_SETFREQ = 17, B_STOP = 18, B_UNLOCK = 19 };
static const WGUID IID_Notify = {0xB0210783, 0x89CD, 0x11D0, {0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16}};

typedef struct __attribute__((packed)) { u16 tag, ch; u32 rate, avg; u16 align, bits, cb; } WFX;
typedef struct { u32 dwSize, dwFlags, dwBufferBytes, dwReserved, lpwfxFormat; WGUID g; } DESC;

static u32 make_buf(u32 ds, u32 flags, int ch, int bits, u32 rate, u32 bytes) {
    WFX *w = galloc(sizeof *w);
    *w = (WFX){1, ch, rate, rate * ch * bits / 8, ch * bits / 8, bits, 0};
    DESC *d = galloc(sizeof *d);
    *d = (DESC){36, flags, bytes, 0, GA(w)};
    u32 *out = gu32();
    u32 r = com(ds, DS_CREATESOUNDBUFFER, "CreateSoundBuffer", 4, GA(d), GA(out), 0);
    CHECK(r == 0, "CreateSoundBuffer -> %x", r);
    return *out;
}
static void cursors(u32 b, u32 *p, u32 *w) {
    u32 *pp = gu32(), *pw = gu32();
    com(b, B_GETCURPOS, "GetCurrentPosition", 3, GA(pp), GA(pw));
    *p = *pp; *w = *pw;
}
static void fill16(u32 b, u32 bytes, i16 (*f)(u32 i)) {
    u32 *p1 = gu32(), *n1 = gu32(), *p2 = gu32(), *n2 = gu32();
    u32 r = com(b, B_LOCK, "Lock", 8, 0, bytes, GA(p1), GA(n1), GA(p2), GA(n2), 2 /*ENTIREBUFFER*/);
    CHECK(r == 0 && *n1 == bytes && *n2 == 0, "Lock entire");
    i16 *s = G(*p1);
    for (u32 i = 0; i < bytes / 2; i++) s[i] = f(i);
    com(b, B_UNLOCK, "Unlock", 5, *p1, *n1, 0, 0);
}
static i16 half(u32 i) { return 16384; }
static i16 alt(u32 i) { return i & 1 ? 1000 : 0; }
static i16 big(u32 i) { return 30000; }

static void test_dsound(void) {
    static i16 out[2 * 50000];
    dsound_manual_mix = 1;
    u32 *pds = gu32();
    CHECK(imp("dsound", "DirectSoundCreate8", 3, 0, GA(pds), 0) == 0, "DirectSoundCreate8");
    u32 ds = *pds;
    CHECK(com(ds, DS_SETCOOP, "SetCooperativeLevel", 3, 0x1234, 1) == 0, "SetCooperativeLevel");

    // primary buffer: SetFormat / GetFormat round trip
    u32 prim = make_buf(ds, 1, 0, 0, 0, 0);
    WFX *w = galloc(sizeof *w); *w = (WFX){1, 2, 44100, 176400, 4, 16, 0};
    CHECK(com(prim, B_SETFORMAT, "SetFormat", 2, GA(w)) == 0, "primary SetFormat");
    WFX *w2 = galloc(sizeof *w2);
    CHECK(com(prim, B_GETFORMAT, "GetFormat", 4, GA(w2), 18, 0) == 0 && w2->rate == 44100 && w2->ch == 2, "primary GetFormat");
    CHECK(com(prim, B_PLAY, "Play", 4, 0, 0, 1) == 0, "primary Play");

    // A: 16-bit mono 22050 Hz, 1 s, looping, notifications at 0, half, stop
    u32 A = make_buf(ds, 0x81e0 | 0x100, 1, 16, 22050, 44100);
    fill16(A, 44100, half);
    u32 *pn = gu32();
    CHECK(com(A, QI, "QueryInterface", 3, GA(&IID_Notify), GA(pn)) == 0 && *pn, "QI IDirectSoundNotify");
    u32 *pos = galloc(24);
    pos[0] = 0; pos[1] = 1; pos[2] = 22050; pos[3] = 2; pos[4] = 0xFFFFFFFF; pos[5] = 3;
    CHECK(com(*pn, 3, "SetNotificationPositions", 3, 3, GA(pos)) == 0, "SetNotificationPositions");
    com(*pn, RELEASE, "Release", 1);
    CHECK(com(A, B_PLAY, "Play", 4, 0, 0, 1) == 0, "Play looping");
    u32 *st = gu32();
    com(A, B_GETSTATUS, "GetStatus", 2, GA(st));
    CHECK((*st & 5) == 5, "status playing|looping (%x)", *st);

    dsound_mix(out, 4410);   // 0.1 s -> 2205 source frames = 4410 bytes
    CHECK(out[0] == 16384 && out[1] == 16384 && out[2 * 4409] == 16384, "mix value %d %d", out[0], out[1]);
    u32 p, wc;
    cursors(A, &p, &wc);
    CHECK(p == 4410 && wc == 4410, "cursor after 0.1s: play=%u write=%u", p, wc);
    CHECK(events[1] == 1 && events[2] == 0, "notify after 0.1s: %d %d", events[1], events[2]);

    dsound_mix(out, 44100 - 4410);   // to exactly one second -> wrapped to 0
    cursors(A, &p, &wc);
    CHECK(p == 0 && wc == 0, "cursor after 1s (wrap): %u %u", p, wc);
    CHECK(events[1] == 1 && events[2] == 1, "notify after 1s: %d %d", events[1], events[2]);
    dsound_mix(out, 2);
    CHECK(events[1] == 2, "notify at 0 after wrap: %d", events[1]);

    // two-part lock across the end
    u32 *p1 = gu32(), *n1 = gu32(), *p2 = gu32(), *n2 = gu32();
    CHECK(com(A, B_LOCK, "Lock", 8, 40000, 8000, GA(p1), GA(n1), GA(p2), GA(n2), 0) == 0, "Lock wrap");
    CHECK(*n1 == 4100 && *n2 == 3900 && *p2 == *p1 - 40000, "Lock wrap parts %u %u", *n1, *n2);
    com(A, B_UNLOCK, "Unlock", 5, *p1, *n1, *p2, *n2);

    // volume -6 dB, pan full right
    com(A, B_SETVOLUME, "SetVolume", 2, (u32)-600);
    dsound_mix(out, 4);
    CHECK(abs(out[0] - (int)(16384 * powf(10, -0.3f))) <= 1, "volume -600 -> %d", out[0]);
    com(A, B_SETVOLUME, "SetVolume", 2, 0);
    com(A, B_SETPAN, "SetPan", 2, 10000);
    dsound_mix(out, 4);
    CHECK(out[0] == 0 && out[1] == 16384, "pan right -> %d %d", out[0], out[1]);
    com(A, B_SETPAN, "SetPan", 2, 0);

    // frequency: 44100 -> one source frame per output frame
    com(A, B_SETCURPOS, "SetCurrentPosition", 2, 0);
    com(A, B_SETFREQ, "SetFrequency", 2, 44100);
    u32 *fq = gu32(); com(A, B_GETFREQ, "GetFrequency", 2, GA(fq));
    CHECK(*fq == 44100, "GetFrequency %u", *fq);
    dsound_mix(out, 1000);
    cursors(A, &p, &wc);
    CHECK(p == 2000, "cursor at 44100 Hz: %u", p);
    com(A, B_SETFREQ, "SetFrequency", 2, 0);

    // duplicate shares the sample data
    u32 *pd = gu32();
    CHECK(com(ds, DS_DUPLICATE, "DuplicateSoundBuffer", 3, A, GA(pd)) == 0, "DuplicateSoundBuffer");
    com(A, B_STOP, "Stop", 1);
    CHECK(events[3] == 1, "DSBPN_OFFSETSTOP on Stop: %d", events[3]);
    fill16(A, 44100, big);
    com(*pd, B_PLAY, "Play", 4, 0, 0, 0);
    dsound_mix(out, 2);
    CHECK(out[0] == 30000, "duplicate sees new data: %d", out[0]);
    // saturation: A + dup = 60000 -> 32767
    com(A, B_PLAY, "Play", 4, 0, 0, 1);
    dsound_mix(out, 2);
    CHECK(out[0] == 32767 && out[1] == 32767, "saturation: %d", out[0]);
    com(A, B_STOP, "Stop", 1);
    CHECK(com(A, RELEASE, "Release", 1) == 0, "release A");   // dup keeps the data alive
    dsound_mix(out, 2);
    CHECK(out[0] == 30000, "dup after original released: %d", out[0]);
    CHECK(com(*pd, RELEASE, "Release", 1) == 0, "release dup");

    // B: 8-bit stereo 11025 Hz, 100 frames, one-shot -> 400 output frames then stop
    u32 B = make_buf(ds, 0xe0, 2, 8, 11025, 200);
    u32 r = com(B, B_LOCK, "Lock", 8, 0, 200, GA(p1), GA(n1), GA(p2), GA(n2), 0);
    CHECK(r == 0, "Lock B");
    memset(G(*p1), 0xC0, 200);   // +64 -> 0.5
    com(B, B_PLAY, "Play", 4, 0, 0, 0);
    memset(out, 0x55, sizeof out);
    dsound_mix(out, 1000);
    CHECK(out[0] == 16384 && out[2 * 399] == 16384 && out[2 * 400] == 0, "8-bit one-shot: %d %d %d", out[0], out[798], out[800]);
    com(B, B_GETSTATUS, "GetStatus", 2, GA(st));
    cursors(B, &p, &wc);
    CHECK((*st & 1) == 0 && p == 0, "one-shot stopped at end: status %x play %u", *st, p);
    com(B, RELEASE, "Release", 1);

    // C: linear interpolation, 22050 Hz alternating 0/1000 -> 0 500 1000 500 0 ...
    u32 C = make_buf(ds, 0xe0, 1, 16, 22050, 64);
    fill16(C, 64, alt);
    com(C, B_PLAY, "Play", 4, 0, 0, 1);
    dsound_mix(out, 8);
    CHECK(out[0] == 0 && out[2] == 500 && out[4] == 1000 && out[6] == 500 && out[8] == 0, "interp %d %d %d %d %d", out[0], out[2], out[4], out[6], out[8]);
    com(C, RELEASE, "Release", 1);
}

// ---- d3dx9 math ---------------------------------------------------------------------------------------
static int meq(const D3DMATRIX *x, const D3DMATRIX *y, float eps) {
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) if (fabsf(x->m[i][j] - y->m[i][j]) > eps) return 0;
    return 1;
}
static void test_d3dx(void) {
    D3DMATRIX *m1 = galloc(64), *m2 = galloc(64), *m3 = galloc(64), *rz = galloc(64), *rx = galloc(64), *ry = galloc(64);
    float yaw = 0.3f, pitch = -0.7f, roll = 1.1f;
    imp("d3dx9_36", "D3DXMatrixRotationZ", 2, GA(rz), f2u(roll));
    imp("d3dx9_36", "D3DXMatrixRotationX", 2, GA(rx), f2u(pitch));
    imp("d3dx9_36", "D3DXMatrixRotationY", 2, GA(ry), f2u(yaw));
    CHECK(fabsf(rz->m[0][1] - sinf(roll)) < 1e-6f && fabsf(rx->m[1][2] - sinf(pitch)) < 1e-6f && fabsf(ry->m[2][0] - sinf(yaw)) < 1e-6f, "rotation signs");
    imp("d3dx9_36", "D3DXMatrixMultiply", 3, GA(m1), GA(rz), GA(rx));
    imp("d3dx9_36", "D3DXMatrixMultiply", 3, GA(m1), GA(m1), GA(ry));   // aliasing out == m1
    imp("d3dx9_36", "D3DXMatrixRotationYawPitchRoll", 4, GA(m2), f2u(yaw), f2u(pitch), f2u(roll));
    CHECK(meq(m1, m2, 1e-5f), "YawPitchRoll == Rz*Rx*Ry");

    imp("d3dx9_36", "D3DXMatrixPerspectiveFovLH", 5, GA(m3), f2u(0.785398f), f2u(4.0f / 3), f2u(1.0f), f2u(100.0f));
    float ys = 1.0f / tanf(0.785398f / 2);
    CHECK(fabsf(m3->m[1][1] - ys) < 1e-5f && fabsf(m3->m[0][0] - ys * 0.75f) < 1e-5f && fabsf(m3->m[2][2] - 100.0f / 99) < 1e-5f &&
          m3->m[2][3] == 1.0f && fabsf(m3->m[3][2] + 100.0f / 99) < 1e-5f && m3->m[3][3] == 0.0f, "PerspectiveFovLH");

    float *eye = galloc(12), *at = galloc(12), *up = galloc(12);
    eye[2] = -5; up[1] = 1;
    imp("d3dx9_36", "D3DXMatrixLookAtLH", 4, GA(m3), GA(eye), GA(at), GA(up));
    D3DMATRIX la = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 5, 1}}};
    CHECK(meq(m3, &la, 1e-6f), "LookAtLH");

    imp("d3dx9_36", "D3DXMatrixTranslation", 4, GA(m1), f2u(1), f2u(2), f2u(3));
    imp("d3dx9_36", "D3DXMatrixScaling", 4, GA(m2), f2u(2), f2u(2), f2u(2));
    imp("d3dx9_36", "D3DXMatrixMultiply", 3, GA(m3), GA(m2), GA(m1));   // scale then translate
    // 3 input vectors with stride 16, outputs with stride 12 (coord) and 20 (vec4)
    float *in = galloc(48), *oc = galloc(36), *o4 = galloc(60);
    for (int i = 0; i < 3; i++) { in[i * 4] = i; in[i * 4 + 1] = 1; in[i * 4 + 2] = -1; in[i * 4 + 3] = 99; }
    imp("d3dx9_36", "D3DXVec3TransformCoordArray", 6, GA(oc), 12, GA(in), 16, GA(m3), 3);
    imp("d3dx9_36", "D3DXVec3TransformArray", 6, GA(o4), 20, GA(in), 16, GA(m3), 3);
    CHECK(oc[6] == 5 && oc[7] == 4 && oc[8] == 1, "TransformCoordArray %g %g %g", oc[6], oc[7], oc[8]);
    CHECK(o4[10] == 5 && o4[11] == 4 && o4[12] == 1 && o4[13] == 1, "TransformArray %g %g %g %g", o4[10], o4[11], o4[12], o4[13]);
    m3->m[3][3] = 2;   // w = 2 -> coord divides
    imp("d3dx9_36", "D3DXVec3TransformCoord", 3, GA(oc), GA(in + 4), GA(m3));
    CHECK(oc[0] == 1.5f && oc[1] == 2 && oc[2] == 0.5f, "TransformCoord w-divide %g %g %g", oc[0], oc[1], oc[2]);
    imp("d3dx9_36", "D3DXVec3Transform", 3, GA(o4), GA(in + 4), GA(m3));
    CHECK(o4[0] == 3 && o4[3] == 2, "Transform -> vec4");
    float *v = galloc(12); v[0] = 3; v[1] = 4;
    imp("d3dx9_36", "D3DXVec3Normalize", 2, GA(v), GA(v));
    CHECK(fabsf(v[0] - 0.6f) < 1e-6f && fabsf(v[1] - 0.8f) < 1e-6f, "Normalize");
    v[0] = v[1] = v[2] = 0;
    imp("d3dx9_36", "D3DXVec3Normalize", 2, GA(v), GA(v));
    CHECK(v[0] == 0 && v[1] == 0 && v[2] == 0, "Normalize zero");
}

typedef struct { u32 pkt; u16 wButtons; u8 lt, rt; i16 lx, ly, rx, ry; } XINPUT_STATE_T;
// ---- dinput / xinput ----------------------------------------------------------------------------------
static int n_enum, n_obj; static u8 enum_guid[16]; static char enum_name[64]; static u32 obj_types[64];
static u32 __attribute__((stdcall)) enum_cb(u32 inst, u32 ref) {
    n_enum++; memcpy(enum_guid, G(inst + 4), 16); snprintf(enum_name, sizeof enum_name, "%s", GS(inst + 0x28));
    CHECK(GU32(inst) == 580 && ref == 0x1234, "DIDEVICEINSTANCEA size/ref");
    return 1;
}
static u32 __attribute__((stdcall)) obj_cb(u32 oi, u32 ref) {
    CHECK(GU32(oi) == 316, "DIDEVICEOBJECTINSTANCEA size %u", GU32(oi));
    if (n_obj < 64) obj_types[n_obj] = GU32(oi + 0x18);
    n_obj++; return 1;
}
enum { DI_CREATEDEVICE = 3, DI_ENUMDEVICES = 4 };
enum { D_ENUMOBJECTS = 4, D_GETPROPERTY = 5, D_SETPROPERTY = 6, D_ACQUIRE = 7, D_GETDEVICESTATE = 9, D_SETDATAFORMAT = 11, D_POLL = 25 };
static void test_dinput(void) {
    if (SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER)) { printf("skip dinput: %s\n", SDL_GetError()); return; }
    SDL_VirtualJoystickDesc vd = {SDL_VIRTUAL_JOYSTICK_DESC_VERSION, SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 15, 1, 0x1234, 0x5678};
    vd.name = "Virtual Pad";
    int vidx = SDL_JoystickAttachVirtualEx(&vd);
    SDL_Joystick *vj = SDL_JoystickOpen(vidx);
    CHECK(vj != NULL, "virtual joystick: %s", SDL_GetError());
    static const WGUID iid = {0xBF798030, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
    u32 *pdi = gu32();
    CHECK(imp("dinput8", "DirectInput8Create", 5, 0x400000, 0x800, GA(&iid), GA(pdi), 0) == 0, "DirectInput8Create");
    CHECK(com(*pdi, DI_ENUMDEVICES, "EnumDevices", 5, 4 /*GAMECTRL*/, GA(enum_cb), 0x1234, 1) == 0 && n_enum == 1, "EnumDevices GAMECTRL -> %d", n_enum);
    CHECK(!strcmp(enum_name, "Virtual Pad"), "name %s", enum_name);
    u32 *pdev = gu32();
    CHECK(com(*pdi, DI_CREATEDEVICE, "CreateDevice", 4, GA(enum_guid), GA(pdev), 0) == 0, "CreateDevice joystick");
    u32 dev = *pdev;
    u32 *fmt = galloc(24); fmt[0] = 24; fmt[1] = 16; fmt[2] = 1; fmt[3] = 272; fmt[4] = 164;
    CHECK(com(dev, D_SETDATAFORMAT, "SetDataFormat", 2, GA(fmt)) == 0, "SetDataFormat joy2");
    n_obj = 0; com(dev, D_ENUMOBJECTS, "EnumObjects", 4, GA(obj_cb), 0, 3 /*DIDFT_AXIS*/);
    int naxes = n_obj; u32 axt[8]; memcpy(axt, obj_types, sizeof axt);
    n_obj = 0; com(dev, D_ENUMOBJECTS, "EnumObjects", 4, GA(obj_cb), 0, 0xC /*BUTTON*/);
    int nbtn = n_obj;
    n_obj = 0; com(dev, D_ENUMOBJECTS, "EnumObjects", 4, GA(obj_cb), 0, 0x10 /*POV*/);
    CHECK(naxes == 6 && nbtn == 15 && n_obj == 1, "objects: %d axes %d buttons %d povs", naxes, nbtn, n_obj);
    i32 *pr = galloc(24);
    for (int i = 0; i < naxes; i++) {   // the game's way: DIPROP_RANGE by id, -1000..1000
        pr[0] = 24; pr[1] = 16; pr[2] = axt[i]; pr[3] = 2; pr[4] = -1000; pr[5] = 1000;
        CHECK(com(dev, D_SETPROPERTY, "SetProperty", 3, 4, GA(pr)) == 0, "SetProperty RANGE");
    }
    CHECK(com(dev, D_ACQUIRE, "Acquire", 1) == 0, "Acquire");
    SDL_JoystickSetVirtualAxis(vj, 0, 32767); SDL_JoystickSetVirtualAxis(vj, 1, -32768); SDL_JoystickSetVirtualAxis(vj, 2, 0);
    SDL_JoystickSetVirtualButton(vj, 3, 1); SDL_JoystickSetVirtualHat(vj, 0, SDL_HAT_RIGHT);
    CHECK(com(dev, D_POLL, "Poll", 1) == 0, "Poll");
    u8 *st = galloc(272);
    CHECK(com(dev, D_GETDEVICESTATE, "GetDeviceState", 3, 272, GA(st)) == 0, "GetDeviceState");
    i32 *l = (i32 *)st; u32 *pov = (u32 *)(st + 0x20);
    CHECK(l[0] == 1000 && l[1] == -1000 && l[2] == 0, "axes %d %d %d", l[0], l[1], l[2]);
    CHECK(pov[0] == 9000 && pov[1] == 0xFFFFFFFF, "pov %u %x", pov[0], pov[1]);
    CHECK(st[0x30 + 3] == 0x80 && st[0x30 + 2] == 0, "buttons");
    pr[2] = axt[0]; pr[4] = pr[5] = 0;
    CHECK(com(dev, D_GETPROPERTY, "GetProperty", 3, 4, GA(pr)) == 0 && pr[4] == -1000 && pr[5] == 1000, "GetProperty RANGE");
    u32 *dz = galloc(20); dz[0] = 20; dz[1] = 16; dz[2] = 0; dz[3] = 0 /*DIPH_DEVICE*/; dz[4] = 5000;
    CHECK(com(dev, D_SETPROPERTY, "SetProperty", 3, 5, GA(dz)) == 0, "SetProperty DEADZONE");
    SDL_JoystickSetVirtualAxis(vj, 0, 8000);
    com(dev, D_GETDEVICESTATE, "GetDeviceState", 3, 272, GA(st));
    CHECK(l[0] == 0, "deadzone -> %d", l[0]);

    XINPUT_STATE_T *xs = galloc(16);
    CHECK(imp("xinput1_3", "XInputGetState", 2, 0, GA(xs)) == 0, "XInputGetState(0)");
    CHECK(xs->wButtons == 0x8000 && xs->ly == 32767, "xinput buttons %04x LY %d", xs->wButtons, xs->ly);
    CHECK(imp("xinput1_3", "XInputGetState", 2, 1, GA(xs)) == 1167, "XInputGetState(1) not connected");
}

int main(void) {
    test_dsound();
    test_d3dx();
    test_dinput();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
