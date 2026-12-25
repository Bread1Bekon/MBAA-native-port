// USER32: windows (the game's main window is an SDL window), a Win32 message queue fed from SDL
// events, timers, menus-as-state, fake dialogs, MessageBox, misc.
//
// Game structure (MBAA.exe): the main thread registers class "MELTY BLOOD Actress Again Current
// Code", creates a 0x0 WS_POPUP|WS_CAPTION window, resizes it via SetWindowLong/MoveWindow/
// SetWindowPos once the config is loaded, then runs a PeekMessage/Dispatch loop (with Sleep(16))
// while a separate game thread runs the frame loop. The loop ends on WM_QUIT.
//
// Window rect == client rect: we report no decorations (AdjustWindowRect is the identity) so that
// the sizes the game computes map 1:1 onto the SDL window's client area.
#define _GNU_SOURCE
#include "platform.h"
#include "hle_k32.h"
#include <stdarg.h>
#include <time.h>

SDL_Window *g_window;
u32 g_hwnd;

#define WM_CREATE 0x01
#define WM_DESTROY 0x02
#define WM_MOVE 0x03
#define WM_SIZE 0x05
#define WM_ACTIVATE 0x06
#define WM_SETFOCUS 0x07
#define WM_KILLFOCUS 0x08
#define WM_SETTEXT 0x0C
#define WM_PAINT 0x0F
#define WM_CLOSE 0x10
#define WM_QUIT 0x12
#define WM_ERASEBKGND 0x14
#define WM_SHOWWINDOW 0x18
#define WM_ACTIVATEAPP 0x1C
#define WM_NCCREATE 0x81
#define WM_NCDESTROY 0x82
#define WM_KEYDOWN 0x100
#define WM_KEYUP 0x101
#define WM_CHAR 0x102
#define WM_SYSKEYDOWN 0x104
#define WM_SYSKEYUP 0x105
#define WM_SYSCHAR 0x106
#define WM_INITDIALOG 0x110
#define WM_COMMAND 0x111
#define WM_SYSCOMMAND 0x112
#define WM_TIMER 0x113
#define WM_MOUSEMOVE 0x200
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define CW_USEDEFAULT 0x80000000u

static u32 now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (u32)(ts.tv_sec * 1000ull + ts.tv_nsec / 1000000); }

// ---- SDL --------------------------------------------------------------------------------------
static void sdl_init(void) {
    static int done;
    if (done) return;
    done = 1;
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS))
        DIE("SDL_Init: %s", SDL_GetError());
}
static void desktop_size(int *w, int *h) {
    sdl_init();
    SDL_DisplayMode m;
    if (SDL_GetDesktopDisplayMode(0, &m)) { m.w = 1920; m.h = 1080; }
    *w = m.w; *h = m.h;
}

// ---- classes / windows -----------------------------------------------------------------------------
typedef struct { char name[64]; u32 atom, wndproc, hinst, cls_extra, wnd_extra; } wclass;
static wclass classes[32]; static int nclasses;

typedef struct {
    int used, visible, enabled, is_dialog, dlg_ended, shown_once;
    u32 hwnd, wndproc, dlgproc, style, exstyle, parent, id, hinst, userdata, owner_tid, dlg_result;
    u32 dwl_msgresult, dwl_user;
    i32 x, y, w, h;
    char cls[64], text[256];
    u8 extra[64];
    SDL_Window *sdl;
} wnd;
#define MAXWND 64
#define HWND_BASE 0x20000u
#define DESKTOP_HWND 0x1FFF0u
static wnd wins[MAXWND];
static wnd *W(u32 h) {
    if (h < HWND_BASE || (h - HWND_BASE) / 4 >= MAXWND || (h & 3)) return NULL;
    wnd *w = &wins[(h - HWND_BASE) / 4];
    return w->used ? w : NULL;
}
static const char *cls_name(u32 g) { static char buf[16]; if (g < 0x10000) { snprintf(buf, sizeof buf, "#%u", g); return buf; } return GS(g); }

HLE(user32, RegisterClassExA, 1) {
    u32 *wc = G(a[0]);   // cbSize, style, lpfnWndProc, cbClsExtra, cbWndExtra, hInstance, hIcon, hCursor, hbrBackground, lpszMenuName, lpszClassName, hIconSm
    if (nclasses >= 32) return 0;
    wclass *c = &classes[nclasses];
    snprintf(c->name, sizeof c->name, "%s", cls_name(wc[10]));
    c->wndproc = wc[2]; c->cls_extra = wc[3]; c->wnd_extra = wc[4]; c->hinst = wc[5];
    c->atom = 0xC000 + nclasses++;
    LOG("RegisterClassExA(\"%s\", wndproc=%08x)", c->name, c->wndproc);
    return c->atom;
}
static wclass *find_class(u32 g) {
    for (int i = 0; i < nclasses; i++)
        if (g < 0x10000 ? classes[i].atom == g : !strcasecmp(classes[i].name, GS(g))) return &classes[i];
    return NULL;
}
static wnd *new_wnd(void) {
    for (int i = 0; i < MAXWND; i++)
        if (!wins[i].used) { memset(&wins[i], 0, sizeof wins[i]); wins[i].used = 1; wins[i].enabled = 1; wins[i].hwnd = HWND_BASE + i * 4; wins[i].owner_tid = cur_tid(); return &wins[i]; }
    DIE("too many windows");
}

static u32 send_msg(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    wnd *w = W(hwnd);
    if (!w) return 0;
    if (w->is_dialog) return w->dlgproc ? guest_call(w->dlgproc, 4, hwnd, msg, wp, lp) : 0;
    return w->wndproc ? guest_call(w->wndproc, 4, hwnd, msg, wp, lp) : 0;
}
static void sync_sdl_size(wnd *w) {
    if (w->sdl && w->w > 0 && w->h > 0) SDL_SetWindowSize(w->sdl, w->w, w->h);
}

static u32 show_window(u32 hwnd, u32 cmd);
static u32 destroy_window_internal(u32 hwnd);
HLE(user32, CreateWindowExA, 12) {
    u32 exstyle = a[0], gcls = a[1], gtitle = a[2], style = a[3], parent = a[8];
    wclass *c = find_class(gcls);
    if (!c) { LOG("CreateWindowExA: unknown class %s", cls_name(gcls)); set_last_error(1407); return 0; }
    wnd *w = new_wnd();
    snprintf(w->cls, sizeof w->cls, "%s", c->name);
    if (gtitle) snprintf(w->text, sizeof w->text, "%s", GS(gtitle));
    w->wndproc = c->wndproc; w->style = style; w->exstyle = exstyle; w->parent = parent; w->id = a[9]; w->hinst = a[10] ? a[10] : c->hinst;
    w->x = a[4] == CW_USEDEFAULT ? 0 : (i32)a[4]; w->y = a[4] == CW_USEDEFAULT ? 0 : (i32)a[5];
    w->w = a[6] == CW_USEDEFAULT ? 640 : (i32)a[6]; w->h = a[6] == CW_USEDEFAULT ? 480 : (i32)a[7];
    LOG("CreateWindowExA(class=\"%s\", title=\"%s\", style=%08x, %d,%d %dx%d) -> %x", w->cls, w->text, style, w->x, w->y, w->w, w->h, w->hwnd);
    if (!g_window && !(style & WS_CHILD) && !parent) {
        sdl_init();
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        const char *hid = getenv("MBAA_HIDDEN");
        u32 fl = SDL_WINDOW_OPENGL | ((hid && *hid == '1') ? SDL_WINDOW_HIDDEN : 0);
        // A 0x0 window is legal in Win32 (the game sizes it later); SDL needs >= 1.
        w->sdl = SDL_CreateWindow(w->text, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  w->w > 0 ? w->w : 640, w->h > 0 ? w->h : 480, fl | SDL_WINDOW_HIDDEN);
        if (!w->sdl) DIE("SDL_CreateWindow: %s", SDL_GetError());
        g_window = w->sdl; g_hwnd = w->hwnd;
    }
    // CREATESTRUCTA
    u32 *cs = galloc(48);
    cs[0] = a[11]; cs[1] = w->hinst; cs[2] = a[9]; cs[3] = parent;
    cs[4] = w->h; cs[5] = w->w; cs[6] = w->y; cs[7] = w->x; cs[8] = style; cs[9] = gtitle; cs[10] = gcls; cs[11] = exstyle;
    u32 hwnd = w->hwnd;
    if (!send_msg(hwnd, WM_NCCREATE, 0, GA(cs)) || send_msg(hwnd, WM_CREATE, 0, GA(cs)) == 0xFFFFFFFF) {
        LOG("CreateWindowExA: window procedure rejected creation");
        gfree(cs); w->used = 0; if (w->sdl == g_window && w->sdl) { SDL_DestroyWindow(w->sdl); g_window = NULL; g_hwnd = 0; }
        return 0;
    }
    gfree(cs);
    send_msg(hwnd, WM_SIZE, 0, (u32)(w->h & 0xFFFF) << 16 | (w->w & 0xFFFF));
    send_msg(hwnd, WM_MOVE, 0, (u32)(w->y & 0xFFFF) << 16 | (w->x & 0xFFFF));
    if (style & WS_VISIBLE) { w->style &= ~WS_VISIBLE; show_window(hwnd, 5); }
    return hwnd;
}

static u32 show_window(u32 hwnd, u32 cmd) {
    wnd *w = W(hwnd); if (!w) return 0;
    int was = w->visible, vis = cmd != 0;
    w->visible = vis;
    if (vis) w->style |= WS_VISIBLE; else w->style &= ~WS_VISIBLE;
    if (w->sdl) { if (vis) { const char *hid = getenv("MBAA_HIDDEN"); if (!(hid && *hid == '1')) SDL_ShowWindow(w->sdl); } else SDL_HideWindow(w->sdl); }
    if (was != vis) send_msg(hwnd, WM_SHOWWINDOW, vis, 0);
    if (vis && !w->shown_once && !w->is_dialog && !(w->style & WS_CHILD)) {
        w->shown_once = 1;
        send_msg(hwnd, WM_ACTIVATEAPP, 1, 0);
        send_msg(hwnd, WM_ACTIVATE, 1 /*WA_ACTIVE*/, 0);
        send_msg(hwnd, WM_SETFOCUS, 0, 0);
        send_msg(hwnd, WM_SIZE, 0, (u32)(w->h & 0xFFFF) << 16 | (w->w & 0xFFFF));
    }
    return was;
}
HLE(user32, ShowWindow, 2) { return show_window(a[0], a[1]); }
HLE(user32, UpdateWindow, 1) { if (W(a[0])) send_msg(a[0], WM_PAINT, 0, 0); return W(a[0]) != NULL; }

HLE(user32, DestroyWindow, 1) {
    wnd *w = W(a[0]); if (!w) { set_last_error(1400); return 0; }
    LOG("DestroyWindow(%x)", a[0]);
    send_msg(a[0], WM_DESTROY, 0, 0);
    send_msg(a[0], WM_NCDESTROY, 0, 0);
    // The SDL window (and the GL context on it) stays alive until exit; just hide it.
    if (w->sdl) SDL_HideWindow(w->sdl);
    w->used = 0;
    return 1;
}

HLE(user32, DefWindowProcA, 4) {
    u32 hwnd = a[0], msg = a[1];
    switch (msg) {
    case WM_NCCREATE: return 1;
    case WM_CLOSE: return destroy_window_internal(hwnd);
    case WM_ERASEBKGND: return 1;
    case WM_SETTEXT: { wnd *w = W(hwnd); if (w && a[3]) snprintf(w->text, sizeof w->text, "%s", GS(a[3])); return 1; }
    case WM_SYSCOMMAND: if ((a[2] & 0xFFF0) == 0xF060 /*SC_CLOSE*/) send_msg(hwnd, WM_CLOSE, 0, 0); return 0;
    case WM_SYSKEYDOWN: if (a[2] == 0x73 /*VK_F4*/) send_msg(hwnd, WM_SYSCOMMAND, 0xF060, 0); return 0;
    }
    return 0;
}
static u32 destroy_window_internal(u32 hwnd) { u32 a[2] = {hwnd, 0}; return hle_user32_DestroyWindow(a); }

// ---- window properties -----------------------------------------------------------------------
#define GWL_WNDPROC -4
#define GWL_HINSTANCE -6
#define GWL_HWNDPARENT -8
#define GWL_ID -12
#define GWL_STYLE -16
#define GWL_EXSTYLE -20
#define GWL_USERDATA -21
static u32 *wlong(wnd *w, i32 idx) {
    switch (idx) {
    case GWL_WNDPROC: return w->is_dialog ? &w->dlgproc : &w->wndproc;
    case GWL_HINSTANCE: return &w->hinst;
    case GWL_HWNDPARENT: return &w->parent;
    case GWL_ID: return &w->id;
    case GWL_STYLE: return &w->style;
    case GWL_EXSTYLE: return &w->exstyle;
    case GWL_USERDATA: return &w->userdata;
    }
    if (w->is_dialog && idx == 0) return &w->dwl_msgresult;
    if (w->is_dialog && idx == 4) return &w->dlgproc;
    if (w->is_dialog && idx == 8) return &w->dwl_user;
    if (idx >= 0 && idx + 4 <= (i32)sizeof w->extra) return (u32 *)(w->extra + idx);
    return NULL;
}
HLE(user32, GetWindowLongA, 2) {
    wnd *w = W(a[0]); u32 *p = w ? wlong(w, a[1]) : NULL;
    if (!p) { set_last_error(1413); return 0; }
    return *p;
}
HLE(user32, SetWindowLongA, 3) {
    wnd *w = W(a[0]); u32 *p = w ? wlong(w, a[1]) : NULL;
    if (!p) { set_last_error(1413); return 0; }
    u32 old = *p; *p = a[2];
    if ((i32)a[1] == GWL_STYLE) { w->visible = (a[2] & WS_VISIBLE) != 0; LOG("SetWindowLongA(GWL_STYLE, %08x)", a[2]); }
    return old;
}
HLE(user32, SetWindowTextA, 2) {
    wnd *w = W(a[0]); if (!w) return 0;
    snprintf(w->text, sizeof w->text, "%s", a[1] ? GS(a[1]) : "");
    if (w->sdl) { char u[512]; cp932_to_utf8(w->text, u, sizeof u); SDL_SetWindowTitle(w->sdl, u); }
    return 1;
}
typedef struct { i32 l, t, r, b; } RECT32;
typedef struct { i32 x, y; } POINT32;
HLE(user32, GetClientRect, 2) {
    wnd *w = W(a[0]); RECT32 *r = G(a[1]);
    if (a[0] == DESKTOP_HWND || !a[0]) { int dw, dh; desktop_size(&dw, &dh); *r = (RECT32){0, 0, dw, dh}; return 1; }
    if (!w) { set_last_error(1400); return 0; }
    *r = (RECT32){0, 0, w->w, w->h}; return 1;
}
HLE(user32, GetWindowRect, 2) {
    wnd *w = W(a[0]); RECT32 *r = G(a[1]);
    if (a[0] == DESKTOP_HWND) { int dw, dh; desktop_size(&dw, &dh); *r = (RECT32){0, 0, dw, dh}; return 1; }
    if (!w) { set_last_error(1400); return 0; }
    *r = (RECT32){w->x, w->y, w->x + w->w, w->y + w->h}; return 1;
}
HLE(user32, AdjustWindowRect, 3) { return 1; }   // no decorations: window rect == client rect
HLE(user32, SetRect, 5) { *(RECT32 *)G(a[0]) = (RECT32){(i32)a[1], (i32)a[2], (i32)a[3], (i32)a[4]}; return 1; }
static void move_resize(wnd *w, i32 x, i32 y, i32 cx, i32 cy, int move, int size) {
    if (move && (x != w->x || y != w->y)) {
        w->x = x; w->y = y;
        if (w->sdl) SDL_SetWindowPosition(w->sdl, x, y);
        send_msg(w->hwnd, WM_MOVE, 0, (u32)(y & 0xFFFF) << 16 | (x & 0xFFFF));
    }
    if (size && (cx != w->w || cy != w->h)) {
        w->w = cx; w->h = cy;
        LOG("window %x resized to %dx%d", w->hwnd, cx, cy);
        sync_sdl_size(w);
        send_msg(w->hwnd, WM_SIZE, 0, (u32)(cy & 0xFFFF) << 16 | (cx & 0xFFFF));
    }
}
HLE(user32, MoveWindow, 6) {
    wnd *w = W(a[0]); if (!w) return 0;
    move_resize(w, a[1], a[2], a[3], a[4], 1, 1);
    return 1;
}
HLE(user32, SetWindowPos, 7) {
    wnd *w = W(a[0]); if (!w) return 0;
    u32 fl = a[6];
    move_resize(w, a[2], a[3], a[4], a[5], !(fl & 2), !(fl & 1));
    if (fl & 0x40) show_window(a[0], 5);
    if (fl & 0x80) show_window(a[0], 0);
    return 1;
}
HLE(user32, IsWindowVisible, 1) { wnd *w = W(a[0]); return w && w->visible; }
HLE(user32, IsWindowEnabled, 1) { wnd *w = W(a[0]); return w && w->enabled; }
HLE(user32, EnableWindow, 2) { wnd *w = W(a[0]); if (!w) return 0; int was = !w->enabled; w->enabled = a[1] != 0; return was; }
HLE(user32, GetParent, 1) { wnd *w = W(a[0]); return w ? w->parent : 0; }
HLE(user32, GetDesktopWindow, 0) { return DESKTOP_HWND; }
HLE(user32, GetActiveWindow, 0) { return g_hwnd; }
static u32 focus_hwnd;
HLE(user32, SetFocus, 1) { u32 old = focus_hwnd; focus_hwnd = a[0]; return old; }
HLE(user32, SetForegroundWindow, 1) { if (g_window) SDL_RaiseWindow(g_window); return 1; }
HLE(user32, GetLastActivePopup, 1) { return a[0]; }
HLE(user32, FindWindowA, 2) {
    for (int i = 0; i < MAXWND; i++)
        if (wins[i].used && (!a[0] || !strcasecmp(wins[i].cls, cls_name(a[0]))) && (!a[1] || !strcmp(wins[i].text, GS(a[1])))) return wins[i].hwnd;
    return 0;
}

// screen <-> client: the client origin is the SDL window position
static void client_origin(u32 hwnd, int *x, int *y) {
    wnd *w = W(hwnd); *x = *y = 0;
    if (!w) return;
    if (w->sdl) SDL_GetWindowPosition(w->sdl, x, y); else { *x = w->x; *y = w->y; }
}
HLE(user32, ScreenToClient, 2) { int x, y; client_origin(a[0], &x, &y); POINT32 *p = G(a[1]); p->x -= x; p->y -= y; return 1; }
HLE(user32, ClientToScreen, 2) { int x, y; client_origin(a[0], &x, &y); POINT32 *p = G(a[1]); p->x += x; p->y += y; return 1; }
HLE(user32, MapWindowPoints, 4) {
    int fx, fy, tx, ty; client_origin(a[0], &fx, &fy); client_origin(a[1], &tx, &ty);
    POINT32 *p = G(a[2]);
    for (u32 i = 0; i < a[3]; i++) { p[i].x += fx - tx; p[i].y += fy - ty; }
    return (u32)((fy - ty) & 0xFFFF) << 16 | ((fx - tx) & 0xFFFF);
}
// Global cursor position, sampled on the window thread in plat_pump_events (X11 calls stay there).
static volatile int cursor_x, cursor_y;
HLE(user32, GetCursorPos, 1) { *(POINT32 *)G(a[0]) = (POINT32){cursor_x, cursor_y}; return 1; }
static int cursor_count;
HLE(user32, ShowCursor, 1) {
    cursor_count += a[0] ? 1 : -1;
    if (g_window) SDL_ShowCursor(cursor_count >= 0 ? SDL_ENABLE : SDL_DISABLE);
    return (u32)cursor_count;
}
HLE(user32, GetSystemMetrics, 1) {
    int w, h;
    switch (a[0]) {
    case 0: case 16: case 78: desktop_size(&w, &h); return w;   // SM_CXSCREEN, SM_CXFULLSCREEN, SM_CXVIRTUALSCREEN
    case 1: case 17: case 79: desktop_size(&w, &h); return h;   // SM_CYSCREEN, SM_CYFULLSCREEN, SM_CYVIRTUALSCREEN
    case 80: return 1;                                         // SM_CMONITORS
    case 11: case 12: return 32;                               // SM_CXICON / SM_CYICON
    case 13: case 14: return 32;                               // SM_CXCURSOR / SM_CYCURSOR
    }
    return 0;   // borders, caption etc.: none
}
HLE(user32, LoadIconA, 2) { return 0x60000 + (a[1] & 0xFFFF); }
HLE(user32, LoadCursorA, 2) { return 0x61000 + (a[1] & 0xFFFF); }

// ---- painting / DCs ---------------------------------------------------------------------------
extern u32 gdi_get_dc(u32 hwnd);
HLE(user32, GetDC, 1) { return gdi_get_dc(a[0]); }
HLE(user32, ReleaseDC, 2) { return 1; }
HLE(user32, BeginPaint, 2) {
    wnd *w = W(a[0]); u32 *ps = G(a[1]); memset(ps, 0, 64);
    ps[0] = gdi_get_dc(a[0]);
    if (w) { ps[4] = w->w; ps[5] = w->h; }
    return ps[0];
}
HLE(user32, EndPaint, 2) { return 1; }

// ---- keyboard ---------------------------------------------------------------------------------
static u8 sc_to_vk(SDL_Scancode s) {
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) return 'A' + (s - SDL_SCANCODE_A);
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return '1' + (s - SDL_SCANCODE_1);
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F12) return 0x70 + (s - SDL_SCANCODE_F1);
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9) return 0x61 + (s - SDL_SCANCODE_KP_1);
    switch (s) {
    case SDL_SCANCODE_0: return '0';
    case SDL_SCANCODE_KP_0: return 0x60;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x0D;
    case SDL_SCANCODE_ESCAPE: return 0x1B;
    case SDL_SCANCODE_BACKSPACE: return 0x08;
    case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_SPACE: return 0x20;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_BACKSLASH: return 0xDC;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_CAPSLOCK: return 0x14;
    case SDL_SCANCODE_PRINTSCREEN: return 0x2C;
    case SDL_SCANCODE_SCROLLLOCK: return 0x91;
    case SDL_SCANCODE_PAUSE: return 0x13;
    case SDL_SCANCODE_INSERT: return 0x2D;
    case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_PAGEUP: return 0x21;
    case SDL_SCANCODE_DELETE: return 0x2E;
    case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_PAGEDOWN: return 0x22;
    case SDL_SCANCODE_RIGHT: return 0x27;
    case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_DOWN: return 0x28;
    case SDL_SCANCODE_UP: return 0x26;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x90;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6F;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6A;
    case SDL_SCANCODE_KP_MINUS: return 0x6D;
    case SDL_SCANCODE_KP_PLUS: return 0x6B;
    case SDL_SCANCODE_KP_PERIOD: return 0x6E;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
    case SDL_SCANCODE_LGUI: return 0x5B;
    case SDL_SCANCODE_RGUI: return 0x5C;
    case SDL_SCANCODE_APPLICATION: return 0x5D;
    default: return 0;
    }
}
static int vk_down(u32 vk) {
    if (!g_window) return 0;
    SDL_Keymod m = SDL_GetModState();
    switch (vk) {
    case 0x10: return (m & KMOD_SHIFT) != 0;
    case 0x11: return (m & KMOD_CTRL) != 0;
    case 0x12: return (m & KMOD_ALT) != 0;
    case 0xA0: return (m & KMOD_LSHIFT) != 0;
    case 0xA1: return (m & KMOD_RSHIFT) != 0;
    case 0xA2: return (m & KMOD_LCTRL) != 0;
    case 0xA3: return (m & KMOD_RCTRL) != 0;
    case 0xA4: return (m & KMOD_LALT) != 0;
    case 0xA5: return (m & KMOD_RALT) != 0;
    }
    int n; const u8 *ks = SDL_GetKeyboardState(&n);
    for (int s = 0; s < n; s++) if (ks[s] && sc_to_vk(s) == vk) return 1;
    return 0;
}
HLE(user32, GetKeyState, 1) {
    u32 r = vk_down(a[0]) ? 0xFFFF8000u : 0;
    if (a[0] == 0x14 && (SDL_GetModState() & KMOD_CAPS)) r |= 1;
    return r;
}

// ---- message queue ------------------------------------------------------------------------------
typedef struct { u32 hwnd, message, wParam, lParam, time; i32 x, y; } MSG32;
typedef struct { MSG32 m; u32 tid; } qmsg;
#define QMAX 1024
static qmsg queue[QMAX]; static int qlen;
static pthread_mutex_t q_mtx = PTHREAD_MUTEX_INITIALIZER;

static void post(u32 tid, u32 hwnd, u32 msg, u32 wp, u32 lp) {
    pthread_mutex_lock(&q_mtx);
    if (qlen < QMAX) {
        qmsg *q = &queue[qlen++];
        q->tid = tid; q->m = (MSG32){hwnd, msg, wp, lp, now_ms(), 0, 0};
        q->m.x = cursor_x; q->m.y = cursor_y;
    } else LOG("message queue overflow, dropping %x", msg);
    pthread_mutex_unlock(&q_mtx);
}
static void post_wnd(u32 hwnd, u32 msg, u32 wp, u32 lp) { wnd *w = W(hwnd); if (w) post(w->owner_tid, hwnd, msg, wp, lp); }
void plat_post_message(u32 hwnd, u32 msg, u32 wp, u32 lp) { post_wnd(hwnd, msg, wp, lp); }

HLE(user32, PostQuitMessage, 1) { post(cur_tid(), 0, WM_QUIT, a[0], 0); return 0; }
HLE(user32, PostThreadMessageA, 4) { post(a[0], 0, a[1], a[2], a[3]); return 1; }
HLE(user32, SendMessageA, 4) {
    if (!W(a[0])) { if (hle_trace) LOG("SendMessageA(%x, %x) to unknown window", a[0], a[1]); return 0; }
    return send_msg(a[0], a[1], a[2], a[3]);
}

// timers
typedef struct { int used; u32 hwnd, id, ms, proc, next; } timer;
static timer timers[32];
HLE(user32, SetTimer, 4) {
    u32 id = a[0] ? a[1] : 0x7000 + (u32)(now_ms() & 0xFFF);
    for (int i = 0; i < 32; i++) if (timers[i].used && timers[i].hwnd == a[0] && timers[i].id == id) { timers[i] = (timer){1, a[0], id, a[2], a[3], now_ms() + a[2]}; return id; }
    for (int i = 0; i < 32; i++) if (!timers[i].used) { timers[i] = (timer){1, a[0], id, a[2], a[3], now_ms() + a[2]}; return id; }
    return 0;
}
HLE(user32, KillTimer, 2) {
    for (int i = 0; i < 32; i++) if (timers[i].used && timers[i].hwnd == a[0] && timers[i].id == a[1]) { timers[i].used = 0; return 1; }
    return 0;
}

static u32 key_lparam(SDL_Scancode s, int up, int repeat) {
    return 1 | (u32)(s & 0xFF) << 16 | (repeat || up ? 1u << 30 : 0) | (up ? 1u << 31 : 0);
}
void plat_pump_events(void) {
    SDL_Event e;
#ifdef __SWITCH__
    { void nx_tick(void); nx_tick(); }
#endif
    { int x, y; SDL_GetGlobalMouseState(&x, &y); cursor_x = x; cursor_y = y; }
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT: if (g_hwnd) post_wnd(g_hwnd, WM_CLOSE, 0, 0); break;
        case SDL_KEYDOWN: case SDL_KEYUP: {
            u8 vk = sc_to_vk(e.key.keysym.scancode);
            if (!vk || !g_hwnd) break;
            int up = e.type == SDL_KEYUP, alt = (e.key.keysym.mod & KMOD_ALT) || vk == 0x12 || vk == 0x79;
            u32 msg = alt ? (up ? WM_SYSKEYUP : WM_SYSKEYDOWN) : (up ? WM_KEYUP : WM_KEYDOWN);
            post_wnd(g_hwnd, msg, vk, key_lparam(e.key.keysym.scancode, up, e.key.repeat) | (alt && vk != 0x12 ? 1u << 29 : 0));
            break;
        }
        case SDL_WINDOWEVENT: {
            if (!g_hwnd) break;
            wnd *w = W(g_hwnd); if (!w) break;
            switch (e.window.event) {
            case SDL_WINDOWEVENT_FOCUS_GAINED:
                post_wnd(g_hwnd, WM_ACTIVATEAPP, 1, 0); post_wnd(g_hwnd, WM_ACTIVATE, 1, 0); post_wnd(g_hwnd, WM_SETFOCUS, 0, 0); break;
            case SDL_WINDOWEVENT_FOCUS_LOST:
                post_wnd(g_hwnd, WM_ACTIVATE, 0, 0); post_wnd(g_hwnd, WM_ACTIVATEAPP, 0, 0); post_wnd(g_hwnd, WM_KILLFOCUS, 0, 0); break;
            case SDL_WINDOWEVENT_MOVED:
                w->x = e.window.data1; w->y = e.window.data2;
                post_wnd(g_hwnd, WM_MOVE, 0, (u32)(w->y & 0xFFFF) << 16 | (w->x & 0xFFFF)); break;
            case SDL_WINDOWEVENT_EXPOSED: post_wnd(g_hwnd, WM_PAINT, 0, 0); break;
            }
            break;
        }
        case SDL_MOUSEMOTION:
            if (g_hwnd) post_wnd(g_hwnd, WM_MOUSEMOVE, 0, (u32)(e.motion.y & 0xFFFF) << 16 | (e.motion.x & 0xFFFF));
            break;
        case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
            static const u32 base[4] = {0, 0x201, 0x207, 0x204};   // L, M, R button-down messages
            if (!g_hwnd || e.button.button > 3) break;
            post_wnd(g_hwnd, base[e.button.button] + (e.type == SDL_MOUSEBUTTONUP), 0, (u32)(e.button.y & 0xFFFF) << 16 | (e.button.x & 0xFFFF));
            break;
        }
        }
    }
}

static int msg_match(const MSG32 *m, u32 hwnd, u32 lo, u32 hi) {
    if (hwnd == 0xFFFFFFFF) { if (m->hwnd) return 0; }
    else if (hwnd && m->hwnd != hwnd) return 0;
    if ((lo || hi) && (m->message < lo || m->message > hi)) return 0;
    return 1;
}
#define PM_REMOVE 1
HLE(user32, PeekMessageA, 5) {
    u32 tid = cur_tid();
    if (g_hwnd && W(g_hwnd) && W(g_hwnd)->owner_tid == tid) plat_pump_events();
    MSG32 *out = G(a[0]);
    pthread_mutex_lock(&q_mtx);
    for (int i = 0; i < qlen; i++) {
        if (queue[i].tid != tid || !msg_match(&queue[i].m, a[1], a[2], a[3])) continue;
        *out = queue[i].m;
        if (a[4] & PM_REMOVE) { memmove(&queue[i], &queue[i + 1], (qlen - i - 1) * sizeof(qmsg)); qlen--; }
        pthread_mutex_unlock(&q_mtx);
        return 1;
    }
    pthread_mutex_unlock(&q_mtx);
    // nothing queued: due timers of windows owned by this thread
    u32 t = now_ms();
    for (int i = 0; i < 32; i++) {
        timer *tm = &timers[i];
        if (!tm->used || (i32)(t - tm->next) < 0) continue;
        wnd *w = W(tm->hwnd);
        if (tm->hwnd && (!w || w->owner_tid != tid)) continue;
        MSG32 m = {tm->hwnd, WM_TIMER, tm->id, tm->proc, t, 0, 0};
        if (!msg_match(&m, a[1], a[2], a[3])) continue;
        if (a[4] & PM_REMOVE) tm->next = t + tm->ms;
        *out = m;
        return 1;
    }
    return 0;
}
HLE(user32, TranslateMessage, 1) {
    MSG32 *m = G(a[0]);
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return 0;
    u32 vk = m->wParam, ch = 0;
    int shift = vk_down(0x10), caps = g_window && (SDL_GetModState() & KMOD_CAPS);
    if (vk >= 'A' && vk <= 'Z') ch = (shift ^ caps) ? vk : vk + 32;
    else if (vk >= '0' && vk <= '9') ch = shift ? ")!@#$%^&*("[vk - '0'] : vk;
    else if (vk >= 0x60 && vk <= 0x69) ch = '0' + vk - 0x60;
    else switch (vk) {
        case 0x0D: case 0x08: case 0x09: case 0x1B: case 0x20: ch = vk; break;
        case 0xBA: ch = shift ? ':' : ';'; break;
        case 0xBB: ch = shift ? '+' : '='; break;
        case 0xBC: ch = shift ? '<' : ','; break;
        case 0xBD: ch = shift ? '_' : '-'; break;
        case 0xBE: ch = shift ? '>' : '.'; break;
        case 0xBF: ch = shift ? '?' : '/'; break;
        case 0xC0: ch = shift ? '~' : '`'; break;
        case 0xDB: ch = shift ? '{' : '['; break;
        case 0xDC: ch = shift ? '|' : '\\'; break;
        case 0xDD: ch = shift ? '}' : ']'; break;
        case 0xDE: ch = shift ? '"' : '\''; break;
        }
    if (!ch) return 0;
    post(cur_tid(), m->hwnd, m->message == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR, ch, m->lParam);
    return 1;
}
HLE(user32, DispatchMessageA, 1) {
    MSG32 *m = G(a[0]);
    if (m->message == WM_TIMER && m->lParam) return guest_call(m->lParam, 4, m->hwnd, WM_TIMER, m->wParam, now_ms());
    return W(m->hwnd) ? send_msg(m->hwnd, m->message, m->wParam, m->lParam) : 0;
}

// ---- menus: no native menu UI; only the item state is kept ---------------------------------------
// The main window's WM_CREATE does LoadMenuA(0x6d), GetSubMenu(menu, 2) and uses that submenu's
// check marks (ids 0x8004..0x801a, toggled from WM_COMMAND) as option state. The menu is never
// attached to the window, so a state table is all that is needed.
typedef struct { u32 parent, pos, h; } menu;
static menu menus[64]; static int nmenus;
typedef struct { u32 menu, id, state; } mitem;
static mitem mitems[256]; static int nmitems;
static u32 menu_new(u32 parent, u32 pos) {
    if (nmenus >= 64) DIE("too many menus");
    menus[nmenus] = (menu){parent, pos, 0x30000 + nmenus * 4};
    return menus[nmenus++].h;
}
HLE(user32, LoadMenuA, 2) { u32 h = menu_new(0, a[1]); LOG("LoadMenuA(%u) -> %x (state-only menu)", a[1], h); return h; }
HLE(user32, GetSubMenu, 2) {
    for (int i = 0; i < nmenus; i++) if (menus[i].parent == a[0] && menus[i].pos == a[1]) return menus[i].h;
    return menu_new(a[0], a[1]);
}
HLE(user32, DestroyMenu, 1) { return 1; }
static mitem *mitem_get(u32 m, u32 id) {
    for (int i = 0; i < nmitems; i++) if (mitems[i].menu == m && mitems[i].id == id) return &mitems[i];
    if (nmitems >= 256) return NULL;
    mitems[nmitems] = (mitem){m, id, 0};
    return &mitems[nmitems++];
}
#define MF_CHECKED 8
HLE(user32, CheckMenuItem, 3) {
    mitem *it = mitem_get(a[0], a[1]); if (!it) return 0xFFFFFFFF;
    u32 old = it->state & MF_CHECKED;
    it->state = (it->state & ~MF_CHECKED) | (a[2] & MF_CHECKED);
    return old;
}
HLE(user32, GetMenuState, 3) { mitem *it = mitem_get(a[0], a[1]); return it ? it->state : 0xFFFFFFFF; }

// ---- dialogs ----------------------------------------------------------------------------------
// No native dialogs. The game has one modal dialog: DialogBoxParamA(template 0x66, proc 0x4f0990),
// called during startup (0x4f3090). It is a vestigial settings dialog: its WM_INITDIALOG sets the
// title, focuses IDOK, builds tab pages (CreateDialogParamA, via a table) only if control 0x3eb
// exists, and then immediately calls EndDialog(hDlg, 1). We run the dialog procedure on a fake
// window that has no controls (GetDlgItem -> NULL, so the tab pages are skipped) and return the
// EndDialog result. A dialog that does not end itself is "accepted" with a simulated IDOK click.
static wnd *dialog_create(u32 tmpl, u32 parent, u32 proc) {
    wnd *w = new_wnd();
    w->is_dialog = 1; w->dlgproc = proc; w->parent = parent;
    snprintf(w->cls, sizeof w->cls, "#32770");
    LOG("dialog template %u (proc %08x) -> fake hwnd %x", tmpl, proc, w->hwnd);
    return w;
}
HLE(user32, DialogBoxParamA, 5) {
    wnd *w = dialog_create(a[1], a[2], a[3]);
    u32 h = w->hwnd;
    send_msg(h, WM_INITDIALOG, 0, a[4]);
    if (!w->dlg_ended) { LOG("dialog %u did not end in WM_INITDIALOG; simulating IDOK", a[1]); send_msg(h, WM_COMMAND, 1, 0); }
    u32 r = w->dlg_ended ? w->dlg_result : 1;
    send_msg(h, WM_DESTROY, 0, 0);
    w->used = 0;
    LOG("DialogBoxParamA(%u) -> %u", a[1], r);
    return r;
}
HLE(user32, CreateDialogParamA, 5) {
    wnd *w = dialog_create(a[1], a[2], a[3]);
    send_msg(w->hwnd, WM_INITDIALOG, 0, a[4]);
    return w->hwnd;
}
HLE(user32, EndDialog, 2) { wnd *w = W(a[0]); if (!w) return 0; w->dlg_ended = 1; w->dlg_result = a[1]; return 1; }
HLE(user32, GetDlgItem, 2) { return 0; }   // fake dialogs have no controls
HLE(user32, GetDlgCtrlID, 1) { wnd *w = W(a[0]); return w ? w->id : 0; }
HLE(user32, SetDlgItemTextA, 3) { return 0; }
HLE(user32, GetDlgItemTextA, 4) { if (a[3]) GS(a[2])[0] = 0; return 0; }
HLE(user32, CheckDlgButton, 3) { return 0; }
HLE(user32, IsDlgButtonChecked, 2) { return 0; }
HLE(user32, CheckRadioButton, 4) { return 0; }
HLE(user32, SendDlgItemMessageA, 5) { return 0; }

// ---- MessageBox: logged, answered with the choice that lets the game continue --------------------
HLE(user32, MessageBoxA, 4) {
    char t[2048], c[256];
    cp932_to_utf8(a[1] ? GS(a[1]) : "", t, sizeof t);
    cp932_to_utf8(a[2] ? GS(a[2]) : "", c, sizeof c);
    u32 r;
    switch (a[3] & 0xF) {
    case 1: r = 1; break;   // MB_OKCANCEL -> IDOK
    case 2: r = 5; break;   // MB_ABORTRETRYIGNORE -> IDIGNORE
    case 3: case 4: r = 6; break;   // MB_YESNO(CANCEL) -> IDYES
    case 5: r = 2; break;   // MB_RETRYCANCEL -> IDCANCEL
    default: r = 1;         // MB_OK
    }
    fprintf(stderr, "[MessageBox] \"%s\": %s  -> %u\n", c, t, r);
    return r;
}

// ---- wsprintfA (cdecl, no floats) ---------------------------------------------------------------
HLE_C(user32, wsprintfA) {
    char *out = GS(a[0]); const char *f = GS(a[1]);
    u32 *arg = &a[2]; size_t o = 0; const size_t cap = 1024;
    while (*f && o < cap - 1) {
        if (*f != '%') { out[o++] = *f++; continue; }
        const char *st = f++;
        if (*f == '%') { out[o++] = '%'; f++; continue; }
        while (*f && strchr("-#0 +", *f)) f++;
        while (*f >= '0' && *f <= '9') f++;
        if (*f == '.') { f++; while (*f >= '0' && *f <= '9') f++; }
        char spec[32]; size_t sl = f - st; if (sl > 24) sl = 24;   // flags/width/precision only
        memcpy(spec, st, sl);
        if (*f == 'l' || *f == 'h') f++;   // all integer args are 32-bit; %ls/%hs treated as narrow
        char conv = *f ? *f++ : 0;
        char tmp[1024];
        switch (conv) {
        case 's': case 'S': spec[sl] = 's'; spec[sl + 1] = 0; snprintf(tmp, sizeof tmp, spec, *arg ? GS(*arg) : "(null)"); arg++; break;
        case 'c': case 'C': spec[sl] = 'c'; spec[sl + 1] = 0; snprintf(tmp, sizeof tmp, spec, (int)(u8)*arg++); break;
        case 'd': case 'i': spec[sl] = 'd'; spec[sl + 1] = 0; snprintf(tmp, sizeof tmp, spec, (i32)*arg++); break;
        case 'u': case 'x': case 'X': spec[sl] = conv; spec[sl + 1] = 0; snprintf(tmp, sizeof tmp, spec, *arg++); break;
        case 'p': snprintf(tmp, sizeof tmp, "%08X", *arg++); break;
        default: tmp[0] = 0;
        }
        for (char *p = tmp; *p && o < cap - 1; p++) out[o++] = *p;
    }
    out[o] = 0;
    return o;
}
