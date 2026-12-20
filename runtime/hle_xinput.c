// XINPUT1_3: XInputGetState (ordinal 2) on SDL_GameController. User index n = n-th SDL joystick that
// SDL recognises as a game controller (no hot-plug: the list is built on first use).
#include "platform.h"

#define ERROR_DEVICE_NOT_CONNECTED 1167u
typedef struct {
    u32 dwPacketNumber;
    u16 wButtons; u8 bLeftTrigger, bRightTrigger;
    i16 sThumbLX, sThumbLY, sThumbRX, sThumbRY;
} XINPUT_STATE;
_Static_assert(sizeof(XINPUT_STATE) == 16, "XINPUT_STATE");

static SDL_GameController *pads[4];
static XINPUT_STATE last[4];
static int scanned;

static void xi_scan(void) {
    scanned = 1;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER) && SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER)) {
        LOG("xinput: SDL init failed: %s", SDL_GetError()); return;
    }
    for (int i = 0, n = 0; i < SDL_NumJoysticks() && n < 4; i++)
        if (SDL_IsGameController(i) && (pads[n] = SDL_GameControllerOpen(i)))
            LOG("xinput: user %d = \"%s\"", n, SDL_GameControllerName(pads[n])), n++;
}
static i16 inv(i16 v) { return (i16)(-v - 1); }   // SDL Y grows downwards, XInput Y upwards

HLE_ORD(xinput1_3, 2, XInputGetState, 2) {   // (dwUserIndex, XINPUT_STATE *)
#ifdef __SWITCH__
    return ERROR_DEVICE_NOT_CONNECTED;   // see nx_pad_keys
#endif
    if (!scanned) xi_scan();
    if (a[0] >= 4 || !pads[a[0]] || !SDL_GameControllerGetAttached(pads[a[0]])) return ERROR_DEVICE_NOT_CONNECTED;
    if (!a[1]) return 87;   // ERROR_INVALID_PARAMETER
    SDL_GameController *c = pads[a[0]];
    SDL_GameControllerUpdate();
    static const struct { SDL_GameControllerButton b; u16 x; } map[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, 0x0001}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, 0x0002},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, 0x0004}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 0x0008},
        {SDL_CONTROLLER_BUTTON_START, 0x0010}, {SDL_CONTROLLER_BUTTON_BACK, 0x0020},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, 0x0040}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, 0x0080},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0x0100}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x0200},
        {SDL_CONTROLLER_BUTTON_A, 0x1000}, {SDL_CONTROLLER_BUTTON_B, 0x2000},
        {SDL_CONTROLLER_BUTTON_X, 0x4000}, {SDL_CONTROLLER_BUTTON_Y, 0x8000},
    };
    XINPUT_STATE s = {0};
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (SDL_GameControllerGetButton(c, map[i].b)) s.wButtons |= map[i].x;
    s.bLeftTrigger = (u8)(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7);
    s.bRightTrigger = (u8)(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7);
    s.sThumbLX = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
    s.sThumbLY = inv(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY));
    s.sThumbRX = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTX);
    s.sThumbRY = inv(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY));
    XINPUT_STATE *l = &last[a[0]];
    s.dwPacketNumber = l->dwPacketNumber;
    if (memcmp((u8 *)&s + 4, (u8 *)l + 4, 12)) s.dwPacketNumber++;
    *l = s;
    *(XINPUT_STATE *)G(a[1]) = s;
    return 0;
}
