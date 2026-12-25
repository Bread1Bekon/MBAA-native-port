// Host platform objects shared between the HLE modules (SDL2 + desktop OpenGL 3.3 core).
#pragma once
#include "guest.h"
#include <SDL2/SDL.h>

// user32 (hle_user32.c) owns these. The game's main window is an SDL window created with
// SDL_WINDOW_OPENGL after requesting a 3.3 core context; d3d9 creates the GL context on it.
extern SDL_Window *g_window;
extern u32 g_hwnd;                 // HWND value handed to the guest for g_window
// Polls SDL events and turns them into queued Win32 messages. Main thread only.
void plat_pump_events(void);
// Queues a message for a window's thread, like PostMessage. Any thread.
void plat_post_message(u32 hwnd, u32 msg, u32 wp, u32 lp);
// env MBAA_HIDDEN=1 -> create the window hidden (used for automated runs)

// Sets the guest's x87 control word (real FPU natively, emulated CPU in recompiled builds).
void plat_set_x87_cw(u16 cw);
