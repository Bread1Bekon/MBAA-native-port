// DINPUT8: IDirectInput8A + IDirectInputDevice8A on SDL2 (system keyboard, system mouse, joysticks).
// Joysticks are the raw SDL joysticks (axes in SDL order -> X Y Z Rx Ry Rz Slider0 Slider1, hats -> POVs,
// buttons), which is what DirectInput shows for HID devices. The data format is recognised by its
// dwDataSize (c_dfDIKeyboard 256, c_dfDIJoystick 80, c_dfDIJoystick2 272, c_dfDIMouse 16, c_dfDIMouse2 20);
// GetDeviceData (buffered input) reports no events. No hot-plug.
#include "platform.h"
#include "com_util.h"
#include "d3d9_state.h"   // d3d_state.frame (Present count) for MBAA_KEYS
#include <strings.h>

#define DI_OK               0u
#define DI_NOEFFECT         1u   // = S_FALSE (also DI_NOTATTACHED, DI_BUFFEROVERFLOW)
#define DIERR_INVALIDPARAM  0x80070057u
#define DIERR_NOTACQUIRED   0x8007000Cu
#define DIERR_NOINTERFACE   0x80004002u
#define DIERR_DEVICENOTREG  0x80040154u
#define DIERR_UNSUPPORTED   0x80004001u
#define DIERR_OBJECTNOTFOUND 0x80070002u
#define DIERR_NOTFOUND      0x80070002u
#define DIERR_NOTINITIALIZED 0x80070015u
#define DIENUM_STOP         0u

#define DIDFT_RELAXIS   0x01u
#define DIDFT_ABSAXIS   0x02u
#define DIDFT_AXIS      0x03u
#define DIDFT_PSHBUTTON 0x04u
#define DIDFT_TGLBUTTON 0x08u
#define DIDFT_BUTTON    0x0Cu
#define DIDFT_POV       0x10u
#define DIDFT_INSTANCEMASK 0x00FFFF00u
#define DIDFT_MAKEINSTANCE(n) ((u32)(n) << 8)
#define DIDOI_ASPECTPOSITION 0x00000100u
#define DIPH_DEVICE   0
#define DIPH_BYOFFSET 1
#define DIPH_BYID     2
#define DIPH_BYUSAGE  3

#define DI8DEVCLASS_ALL       0
#define DI8DEVCLASS_DEVICE    1
#define DI8DEVCLASS_POINTER   2
#define DI8DEVCLASS_KEYBOARD  3
#define DI8DEVCLASS_GAMECTRL  4
#define DI8DEVTYPE_MOUSE      0x12
#define DI8DEVTYPE_KEYBOARD   0x13
#define DI8DEVTYPE_JOYSTICK   0x14
#define DI8DEVTYPE_GAMEPAD    0x15
#define DIDEVTYPE_HID         0x00010000u

#define DIPROP_BUFFERSIZE 1
#define DIPROP_AXISMODE   2
#define DIPROP_RANGE      4
#define DIPROP_DEADZONE   5
#define DIPROP_SATURATION 6
#define DIPROP_INSTANCENAME 13
#define DIPROP_PRODUCTNAME 14
#define DIPROP_VIDPID     24

typedef struct {
    u32 dwSize; WGUID guidInstance, guidProduct; u32 dwDevType;
    char tszInstanceName[260], tszProductName[260];
    WGUID guidFFDriver; u16 wUsagePage, wUsage;
} DIDEVICEINSTANCEA;
typedef struct {
    u32 dwSize; WGUID guidType; u32 dwOfs, dwType, dwFlags; char tszName[260];
    u32 dwFFMaxForce, dwFFForceResolution; u16 wCollectionNumber, wDesignatorIndex, wUsagePage, wUsage;
    u32 dwDimension; u16 wExponent, wReportId;
} DIDEVICEOBJECTINSTANCEA;
typedef struct {
    u32 dwSize, dwFlags, dwDevType, dwAxes, dwButtons, dwPOVs, dwFFSamplePeriod, dwFFMinTimeResolution;
    u32 dwFirmwareRevision, dwHardwareRevision, dwFFDriverVersion;
} DIDEVCAPS;
typedef struct { u32 dwSize, dwHeaderSize, dwObj, dwHow; } DIPROPHEADER;
typedef struct { u32 dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs, rgodf; } DIDATAFORMAT;
_Static_assert(sizeof(DIDEVICEINSTANCEA) == 580, "DIDEVICEINSTANCEA");
_Static_assert(sizeof(DIDEVICEOBJECTINSTANCEA) == 316, "DIDEVICEOBJECTINSTANCEA");
_Static_assert(offsetof(DIDEVICEOBJECTINSTANCEA, wUsage) == 0x132, "wUsage (game reads +0x132)");
_Static_assert(sizeof(DIDEVCAPS) == 44, "DIDEVCAPS");

#define G_(d1, d2, d3) {d1, d2, d3, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}}
static const WGUID GUID_SysMouse_ = G_(0x6F1D2B60, 0xD5A0, 0x11CF), GUID_SysKeyboard_ = G_(0x6F1D2B61, 0xD5A0, 0x11CF);
static const WGUID GUID_XAxis_ = G_(0xA36D02E0, 0xC9F3, 0x11CF), GUID_YAxis_ = G_(0xA36D02E1, 0xC9F3, 0x11CF),
    GUID_ZAxis_ = G_(0xA36D02E2, 0xC9F3, 0x11CF), GUID_RxAxis_ = G_(0xA36D02F4, 0xC9F3, 0x11CF),
    GUID_RyAxis_ = G_(0xA36D02F5, 0xC9F3, 0x11CF), GUID_RzAxis_ = G_(0xA36D02E3, 0xC9F3, 0x11CF),
    GUID_Slider_ = G_(0xA36D02E4, 0xC9F3, 0x11CF), GUID_Button_ = G_(0xA36D02F0, 0xC9F3, 0x11CF),
    GUID_Key_ = G_(0x55728220, 0xD33C, 0x11CF), GUID_POV_ = G_(0xA36D02F2, 0xC9F3, 0x11CF);
static const WGUID IID_IDirectInput8A_ = {0xBF798030, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const WGUID IID_IDirectInputDevice8A_ = {0x54D41080, 0xDC15, 0x4833, {0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79}};
// instance GUID of joystick n: {9E5C00nn-4D42-4141-8A4A-4D42414A4F59}
static WGUID joy_instance_guid(int n) { return (WGUID){0x9E5C0000u + n, 0x4D42, 0x4141, {0x8A, 0x4A, 'M', 'B', 'A', 'J', 'O', 'Y'}}; }

// ---- SDL scancode -> DIK ------------------------------------------------------------------------------
static const u8 sdl_to_dik[SDL_NUM_SCANCODES] = {
    [SDL_SCANCODE_ESCAPE] = 0x01, [SDL_SCANCODE_1] = 0x02, [SDL_SCANCODE_2] = 0x03, [SDL_SCANCODE_3] = 0x04,
    [SDL_SCANCODE_4] = 0x05, [SDL_SCANCODE_5] = 0x06, [SDL_SCANCODE_6] = 0x07, [SDL_SCANCODE_7] = 0x08,
    [SDL_SCANCODE_8] = 0x09, [SDL_SCANCODE_9] = 0x0A, [SDL_SCANCODE_0] = 0x0B, [SDL_SCANCODE_MINUS] = 0x0C,
    [SDL_SCANCODE_EQUALS] = 0x0D, [SDL_SCANCODE_BACKSPACE] = 0x0E, [SDL_SCANCODE_TAB] = 0x0F,
    [SDL_SCANCODE_Q] = 0x10, [SDL_SCANCODE_W] = 0x11, [SDL_SCANCODE_E] = 0x12, [SDL_SCANCODE_R] = 0x13,
    [SDL_SCANCODE_T] = 0x14, [SDL_SCANCODE_Y] = 0x15, [SDL_SCANCODE_U] = 0x16, [SDL_SCANCODE_I] = 0x17,
    [SDL_SCANCODE_O] = 0x18, [SDL_SCANCODE_P] = 0x19, [SDL_SCANCODE_LEFTBRACKET] = 0x1A,
    [SDL_SCANCODE_RIGHTBRACKET] = 0x1B, [SDL_SCANCODE_RETURN] = 0x1C, [SDL_SCANCODE_LCTRL] = 0x1D,
    [SDL_SCANCODE_A] = 0x1E, [SDL_SCANCODE_S] = 0x1F, [SDL_SCANCODE_D] = 0x20, [SDL_SCANCODE_F] = 0x21,
    [SDL_SCANCODE_G] = 0x22, [SDL_SCANCODE_H] = 0x23, [SDL_SCANCODE_J] = 0x24, [SDL_SCANCODE_K] = 0x25,
    [SDL_SCANCODE_L] = 0x26, [SDL_SCANCODE_SEMICOLON] = 0x27, [SDL_SCANCODE_APOSTROPHE] = 0x28,
    [SDL_SCANCODE_GRAVE] = 0x29, [SDL_SCANCODE_LSHIFT] = 0x2A, [SDL_SCANCODE_BACKSLASH] = 0x2B,
    [SDL_SCANCODE_NONUSHASH] = 0x2B, [SDL_SCANCODE_Z] = 0x2C, [SDL_SCANCODE_X] = 0x2D, [SDL_SCANCODE_C] = 0x2E,
    [SDL_SCANCODE_V] = 0x2F, [SDL_SCANCODE_B] = 0x30, [SDL_SCANCODE_N] = 0x31, [SDL_SCANCODE_M] = 0x32,
    [SDL_SCANCODE_COMMA] = 0x33, [SDL_SCANCODE_PERIOD] = 0x34, [SDL_SCANCODE_SLASH] = 0x35,
    [SDL_SCANCODE_RSHIFT] = 0x36, [SDL_SCANCODE_KP_MULTIPLY] = 0x37, [SDL_SCANCODE_LALT] = 0x38,
    [SDL_SCANCODE_SPACE] = 0x39, [SDL_SCANCODE_CAPSLOCK] = 0x3A, [SDL_SCANCODE_F1] = 0x3B, [SDL_SCANCODE_F2] = 0x3C,
    [SDL_SCANCODE_F3] = 0x3D, [SDL_SCANCODE_F4] = 0x3E, [SDL_SCANCODE_F5] = 0x3F, [SDL_SCANCODE_F6] = 0x40,
    [SDL_SCANCODE_F7] = 0x41, [SDL_SCANCODE_F8] = 0x42, [SDL_SCANCODE_F9] = 0x43, [SDL_SCANCODE_F10] = 0x44,
    [SDL_SCANCODE_NUMLOCKCLEAR] = 0x45, [SDL_SCANCODE_SCROLLLOCK] = 0x46, [SDL_SCANCODE_KP_7] = 0x47,
    [SDL_SCANCODE_KP_8] = 0x48, [SDL_SCANCODE_KP_9] = 0x49, [SDL_SCANCODE_KP_MINUS] = 0x4A, [SDL_SCANCODE_KP_4] = 0x4B,
    [SDL_SCANCODE_KP_5] = 0x4C, [SDL_SCANCODE_KP_6] = 0x4D, [SDL_SCANCODE_KP_PLUS] = 0x4E, [SDL_SCANCODE_KP_1] = 0x4F,
    [SDL_SCANCODE_KP_2] = 0x50, [SDL_SCANCODE_KP_3] = 0x51, [SDL_SCANCODE_KP_0] = 0x52, [SDL_SCANCODE_KP_PERIOD] = 0x53,
    [SDL_SCANCODE_NONUSBACKSLASH] = 0x56, [SDL_SCANCODE_F11] = 0x57, [SDL_SCANCODE_F12] = 0x58,
    [SDL_SCANCODE_F13] = 0x64, [SDL_SCANCODE_F14] = 0x65, [SDL_SCANCODE_F15] = 0x66,
    [SDL_SCANCODE_INTERNATIONAL2] = 0x70 /*KANA*/, [SDL_SCANCODE_INTERNATIONAL1] = 0x73 /*ABNT_C1 / ro*/,
    [SDL_SCANCODE_INTERNATIONAL4] = 0x79 /*CONVERT*/, [SDL_SCANCODE_INTERNATIONAL5] = 0x7B /*NOCONVERT*/,
    [SDL_SCANCODE_INTERNATIONAL3] = 0x7D /*YEN*/, [SDL_SCANCODE_KP_EQUALS] = 0x8D,
    [SDL_SCANCODE_AUDIOPREV] = 0x90, [SDL_SCANCODE_AUDIONEXT] = 0x99, [SDL_SCANCODE_KP_ENTER] = 0x9C,
    [SDL_SCANCODE_RCTRL] = 0x9D, [SDL_SCANCODE_AUDIOMUTE] = 0xA0, [SDL_SCANCODE_MUTE] = 0xA0,
    [SDL_SCANCODE_CALCULATOR] = 0xA1, [SDL_SCANCODE_AUDIOPLAY] = 0xA2, [SDL_SCANCODE_AUDIOSTOP] = 0xA4,
    [SDL_SCANCODE_VOLUMEDOWN] = 0xAE, [SDL_SCANCODE_VOLUMEUP] = 0xB0, [SDL_SCANCODE_AC_HOME] = 0xB2,
    [SDL_SCANCODE_KP_COMMA] = 0xB3, [SDL_SCANCODE_KP_DIVIDE] = 0xB5, [SDL_SCANCODE_PRINTSCREEN] = 0xB7,
    [SDL_SCANCODE_RALT] = 0xB8, [SDL_SCANCODE_PAUSE] = 0xC5, [SDL_SCANCODE_HOME] = 0xC7, [SDL_SCANCODE_UP] = 0xC8,
    [SDL_SCANCODE_PAGEUP] = 0xC9, [SDL_SCANCODE_LEFT] = 0xCB, [SDL_SCANCODE_RIGHT] = 0xCD, [SDL_SCANCODE_END] = 0xCF,
    [SDL_SCANCODE_DOWN] = 0xD0, [SDL_SCANCODE_PAGEDOWN] = 0xD1, [SDL_SCANCODE_INSERT] = 0xD2,
    [SDL_SCANCODE_DELETE] = 0xD3, [SDL_SCANCODE_LGUI] = 0xDB, [SDL_SCANCODE_RGUI] = 0xDC,
    [SDL_SCANCODE_APPLICATION] = 0xDD, [SDL_SCANCODE_POWER] = 0xDE, [SDL_SCANCODE_SLEEP] = 0xDF,
    [SDL_SCANCODE_AC_SEARCH] = 0xE5, [SDL_SCANCODE_AC_BOOKMARKS] = 0xE6, [SDL_SCANCODE_AC_REFRESH] = 0xE7,
    [SDL_SCANCODE_AC_STOP] = 0xE8, [SDL_SCANCODE_AC_FORWARD] = 0xE9, [SDL_SCANCODE_AC_BACK] = 0xEA,
    [SDL_SCANCODE_COMPUTER] = 0xEB, [SDL_SCANCODE_MAIL] = 0xEC, [SDL_SCANCODE_MEDIASELECT] = 0xED,
};

// ---- host device table --------------------------------------------------------------------------------
enum { DEV_KEYBOARD, DEV_MOUSE, DEV_JOY };
enum { FMT_NONE, FMT_KEYBOARD, FMT_MOUSE, FMT_MOUSE2, FMT_JOY, FMT_JOY2 };
#define MAX_JOYS   16
#define MAX_AXES   8
#define MAX_POVS   4
#define MAX_BTNS   128
typedef struct { i32 min, max; u32 deadzone, saturation; } axis_prop;
typedef struct {
    int used, kind, joy;            // joy: index into joys[]
    SDL_Joystick *sdl;
    int fmt, acquired;
    u32 bufsize;
    axis_prop axis[MAX_AXES];
    int mouse_x, mouse_y, mouse_init;
} didev;
static didev devs[64];
static struct { SDL_JoystickID id; char name[128]; u16 vid, pid; int axes, hats, buttons, gamepad; } joys[MAX_JOYS];
static int njoys;

typedef struct { u32 vtbl, refs, host; } di_obj;
extern const hle_entry di8_vt[], di8dev_vt[];
extern const int di8_vt_n, di8dev_vt_n;

static void di_sdl_init(void) {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_WasInit(SDL_INIT_JOYSTICK) && SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER))
        LOG("dinput: SDL joystick init failed: %s", SDL_GetError());
}
static void scan_joysticks(void) {
    int n = SDL_NumJoysticks();
    njoys = 0;
#ifdef __SWITCH__
    n = 0;   // the pads are presented to the game as its default keyboard keys instead (nx_pad_keys)
#endif
    for (int i = 0; i < n && njoys < MAX_JOYS; i++) {
        SDL_Joystick *j = SDL_JoystickOpen(i);   // opened for the lifetime of the process
        if (!j) continue;
        typeof(joys[0]) *e = &joys[njoys++];
        e->id = SDL_JoystickInstanceID(j);
        snprintf(e->name, sizeof e->name, "%s", SDL_JoystickName(j) ? SDL_JoystickName(j) : "Joystick");
        e->vid = SDL_JoystickGetVendor(j); e->pid = SDL_JoystickGetProduct(j);
        e->axes = SDL_JoystickNumAxes(j); if (e->axes > MAX_AXES) e->axes = MAX_AXES;
        e->hats = SDL_JoystickNumHats(j); if (e->hats > MAX_POVS) e->hats = MAX_POVS;
        e->buttons = SDL_JoystickNumButtons(j); if (e->buttons > MAX_BTNS) e->buttons = MAX_BTNS;
        e->gamepad = SDL_IsGameController(i);
        LOG("dinput: joystick %d \"%s\" %04x:%04x axes=%d hats=%d buttons=%d", njoys - 1, e->name, e->vid, e->pid,
            e->axes, e->hats, e->buttons);
    }
}
static u32 joy_devtype(int j) {
    return DIDEVTYPE_HID | (joys[j].gamepad ? (DI8DEVTYPE_GAMEPAD | 2 << 8) : (DI8DEVTYPE_JOYSTICK | 2 << 8));
}
static void fill_devinst(DIDEVICEINSTANCEA *d, int kind, int j) {
    u32 sz = d->dwSize;
    memset(d, 0, sizeof *d);
    d->dwSize = sz ? sz : sizeof *d;
    if (kind == DEV_KEYBOARD) {
        d->guidInstance = d->guidProduct = GUID_SysKeyboard_;
        d->dwDevType = DI8DEVTYPE_KEYBOARD | 4 << 8;   // DI8DEVTYPEKEYBOARD_PCENH
        strcpy(d->tszInstanceName, "Keyboard"); strcpy(d->tszProductName, "Keyboard");
        d->wUsagePage = 1; d->wUsage = 6;
    } else if (kind == DEV_MOUSE) {
        d->guidInstance = d->guidProduct = GUID_SysMouse_;
        d->dwDevType = DI8DEVTYPE_MOUSE | 1 << 8;      // DI8DEVTYPEMOUSE_UNKNOWN
        strcpy(d->tszInstanceName, "Mouse"); strcpy(d->tszProductName, "Mouse");
        d->wUsagePage = 1; d->wUsage = 2;
    } else {
        d->guidInstance = joy_instance_guid(j);
        d->guidProduct = (WGUID){(u32)joys[j].pid << 16 | joys[j].vid, 0, 0, {0, 0, 'P', 'I', 'D', 'V', 'I', 'D'}};
        d->dwDevType = joy_devtype(j);
        snprintf(d->tszInstanceName, 260, "%s", joys[j].name);
        snprintf(d->tszProductName, 260, "%s", joys[j].name);
        d->wUsagePage = 1; d->wUsage = joys[j].gamepad ? 5 : 4;
    }
}

// ---- joystick objects --------------------------------------------------------------------------------
// object list order: axes, POVs, buttons. Offsets are those of DIJOYSTATE(2).
static const WGUID *const axis_guid[MAX_AXES] = {&GUID_XAxis_, &GUID_YAxis_, &GUID_ZAxis_, &GUID_RxAxis_,
                                                 &GUID_RyAxis_, &GUID_RzAxis_, &GUID_Slider_, &GUID_Slider_};
static const char *const axis_name[MAX_AXES] = {"X Axis", "Y Axis", "Z Axis", "X Rotation", "Y Rotation",
                                                "Z Rotation", "Slider", "Slider"};
typedef struct { int type, n; } joyobj;   // type: DIDFT_ABSAXIS / DIDFT_POV / DIDFT_PSHBUTTON, instance n
static int joy_objects(int j, joyobj *o) {
    int k = 0;
    for (int i = 0; i < joys[j].axes; i++) o[k++] = (joyobj){DIDFT_ABSAXIS, i};
    for (int i = 0; i < joys[j].hats; i++) o[k++] = (joyobj){DIDFT_POV, i};
    for (int i = 0; i < joys[j].buttons; i++) o[k++] = (joyobj){DIDFT_PSHBUTTON, i};
    return k;
}
static u32 obj_ofs(joyobj o) {
    if (o.type == DIDFT_ABSAXIS) return o.n * 4;      // lX lY lZ lRx lRy lRz rglSlider[2]
    if (o.type == DIDFT_POV) return 0x20 + o.n * 4;   // rgdwPOV[4]
    return 0x30 + o.n;                                // rgbButtons[]
}
static void fill_objinst(DIDEVICEOBJECTINSTANCEA *d, joyobj o) {
    u32 sz = d->dwSize;
    memset(d, 0, sizeof *d);
    d->dwSize = sz ? sz : sizeof *d;
    d->dwOfs = obj_ofs(o);
    d->dwType = o.type | DIDFT_MAKEINSTANCE(o.n);
    d->wUsagePage = 1;
    if (o.type == DIDFT_ABSAXIS) {
        d->guidType = *axis_guid[o.n]; d->dwFlags = DIDOI_ASPECTPOSITION;
        strcpy(d->tszName, axis_name[o.n]); d->wUsage = 0x30 + (o.n < 6 ? o.n : 6);
    } else if (o.type == DIDFT_POV) {
        d->guidType = GUID_POV_; sprintf(d->tszName, "Hat Switch %d", o.n); d->wUsage = 0x39;
    } else {
        d->guidType = GUID_Button_; sprintf(d->tszName, "Button %d", o.n); d->wUsagePage = 9; d->wUsage = o.n + 1;
    }
}
// Find the joystick object addressed by (dwObj, dwHow); returns index into o[] or -1.
static int find_obj(int j, u32 obj, u32 how, joyobj *o, int n) {
    for (int i = 0; i < n; i++) {
        if (how == DIPH_BYOFFSET && obj_ofs(o[i]) == obj) return i;
        if (how == DIPH_BYID && (obj & 0xff & o[i].type) && ((obj & DIDFT_INSTANCEMASK) >> 8) == (u32)o[i].n) return i;
        if (how == DIPH_BYUSAGE) {
            DIDEVICEOBJECTINSTANCEA t = {0}; fill_objinst(&t, o[i]);
            if (obj == ((u32)t.wUsagePage | (u32)t.wUsage << 16)) return i;
        }
    }
    return -1;
}

// ---- IDirectInput8A -----------------------------------------------------------------------------------
static u32 di8_obj;
static u32 IDirectInput8A_QueryInterface(u32 *a) {
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirectInput8A_)) { com_AddRef(a); GU32(a[2]) = a[0]; return DI_OK; }
    char b[40]; LOG("IDirectInput8A::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], b));
    GU32(a[2]) = 0; return DIERR_NOINTERFACE;
}
#define IDirectInput8A_AddRef com_AddRef
#define IDirectInput8A_Release com_Release_keep
static u32 IDirectInput8A_CreateDevice(u32 *a) {   // (rguid, LPDIRECTINPUTDEVICE8A*, pUnkOuter)
    char b[40];
    if (!a[1] || !a[2]) return DIERR_INVALIDPARAM;
    int kind = -1, j = -1;
    if (guid_eq(a[1], &GUID_SysKeyboard_)) kind = DEV_KEYBOARD;
    else if (guid_eq(a[1], &GUID_SysMouse_)) kind = DEV_MOUSE;
    else for (int i = 0; i < njoys; i++) {
        WGUID g = joy_instance_guid(i);
        if (guid_eq(a[1], &g)) { kind = DEV_JOY; j = i; }
    }
    GU32(a[2]) = 0;
    if (kind < 0) { LOG("dinput: CreateDevice(%s): unknown device", guid_str(a[1], b)); return DIERR_DEVICENOTREG; }
    int h = 0;
    while (h < 64 && devs[h].used) h++;
    if (h == 64) DIE("dinput: too many devices");
    didev *d = &devs[h];
    memset(d, 0, sizeof *d);
    d->used = 1; d->kind = kind; d->joy = j;
    if (kind == DEV_JOY) d->sdl = SDL_JoystickFromInstanceID(joys[j].id);
    for (int i = 0; i < MAX_AXES; i++) d->axis[i] = (axis_prop){0, 65535, 0, 10000};
    di_obj *o = com_new_(di8dev_vt, di8dev_vt_n, sizeof(di_obj));
    o->host = h;
    GU32(a[2]) = GA(o);
    LOG("dinput: CreateDevice(%s) -> %s%s", guid_str(a[1], b), kind == DEV_KEYBOARD ? "keyboard" : kind == DEV_MOUSE ? "mouse" : "joystick ",
        kind == DEV_JOY ? joys[j].name : "");
    return DI_OK;
}
static int class_match(u32 filter, u32 devtype) {
    u32 t = devtype & 0xff;
    switch (filter) {
    case DI8DEVCLASS_ALL: return 1;
    case DI8DEVCLASS_DEVICE: return t == 0x11;
    case DI8DEVCLASS_POINTER: return t == DI8DEVTYPE_MOUSE || t == 0x1A;   // MOUSE, SCREENPOINTER
    case DI8DEVCLASS_KEYBOARD: return t == DI8DEVTYPE_KEYBOARD;
    case DI8DEVCLASS_GAMECTRL: return t >= DI8DEVTYPE_JOYSTICK && t <= 0x19;   // JOYSTICK..FLIGHT/1STPERSON range
    default: return t == (filter & 0xff);
    }
}
static u32 IDirectInput8A_EnumDevices(u32 *a) {   // (dwDevType, callback, pvRef, dwFlags)
    LOG("dinput: EnumDevices(type=%u flags=%x)", a[1], a[4]);
    DIDEVICEINSTANCEA *d = galloc(sizeof *d);
    u32 r = DI_OK;
    for (int i = -2; i < njoys; i++) {
        int kind = i == -2 ? DEV_KEYBOARD : i == -1 ? DEV_MOUSE : DEV_JOY;
        d->dwSize = sizeof *d;
        fill_devinst(d, kind, i);
        if (!class_match(a[1], d->dwDevType)) continue;
        if (guest_call(a[2], 2, GA(d), a[3]) == DIENUM_STOP) break;
    }
    gfree(d);
    return r;
}
static u32 IDirectInput8A_GetDeviceStatus(u32 *a) {
    if (guid_eq(a[1], &GUID_SysKeyboard_) || guid_eq(a[1], &GUID_SysMouse_)) return DI_OK;
    for (int i = 0; i < njoys; i++) { WGUID g = joy_instance_guid(i); if (guid_eq(a[1], &g)) return DI_OK; }
    return DI_NOEFFECT;   // DI_NOTATTACHED
}
static u32 IDirectInput8A_RunControlPanel(u32 *a) { return DI_OK; }
static u32 IDirectInput8A_Initialize(u32 *a) { return DI_OK; }
static u32 IDirectInput8A_FindDevice(u32 *a) { return DIERR_DEVICENOTREG; }
static u32 IDirectInput8A_EnumDevicesBySemantics(u32 *a) { return DI_OK; }   // no action-mapped devices
static u32 IDirectInput8A_ConfigureDevices(u32 *a) { return DIERR_UNSUPPORTED; }

HLE(dinput8, DirectInput8Create, 5) {   // (hinst, dwVersion, riidltf, ppvOut, punkOuter)
    char b[40];
    LOG("dinput: DirectInput8Create(version=%x iid=%s)", a[1], guid_str(a[2], b));
    if (!a[3]) return DIERR_INVALIDPARAM;
    if (!guid_eq(a[2], &IID_IDirectInput8A_)) { GU32(a[3]) = 0; return DIERR_NOINTERFACE; }
    if (!di8_obj) {
        di_sdl_init();
        scan_joysticks();
        di8_obj = GA(com_new_(di8_vt, di8_vt_n, sizeof(com_hdr)));
    } else com_AddRef(&di8_obj);
    GU32(a[3]) = di8_obj;
    return DI_OK;
}

// ---- IDirectInputDevice8A ----------------------------------------------------------------------------
static didev *DEV(u32 *a) { return &devs[((di_obj *)G(a[0]))->host]; }
static u32 IDirectInputDevice8A_QueryInterface(u32 *a) {
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirectInputDevice8A_)) { com_AddRef(a); GU32(a[2]) = a[0]; return DI_OK; }
    char b[40]; LOG("IDirectInputDevice8A::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], b));
    GU32(a[2]) = 0; return DIERR_NOINTERFACE;
}
#define IDirectInputDevice8A_AddRef com_AddRef
static u32 IDirectInputDevice8A_Release(u32 *a) {
    di_obj *o = G(a[0]);
    if (--o->refs) return o->refs;
    devs[o->host].used = 0;   // SDL joystick stays open (shared by all devices on it)
    gfree(o);
    return 0;
}
static u32 IDirectInputDevice8A_GetCapabilities(u32 *a) {
    didev *d = DEV(a);
    if (!a[1]) return DIERR_INVALIDPARAM;
    DIDEVCAPS *c = G(a[1]);
    u32 sz = c->dwSize;
    memset(c, 0, sz >= sizeof *c || !sz ? sizeof *c : sz);
    c->dwSize = sz;
    c->dwFlags = 1;   // DIDC_ATTACHED
    DIDEVICEINSTANCEA inst = {0}; fill_devinst(&inst, d->kind, d->joy);
    c->dwDevType = inst.dwDevType;
    if (d->kind == DEV_KEYBOARD) c->dwButtons = 128;
    else if (d->kind == DEV_MOUSE) { c->dwAxes = 3; c->dwButtons = 5; }
    else { c->dwAxes = joys[d->joy].axes; c->dwButtons = joys[d->joy].buttons; c->dwPOVs = joys[d->joy].hats; c->dwFlags |= 2; /*POLLEDDEVICE*/ }
    return DI_OK;
}
static u32 IDirectInputDevice8A_EnumObjects(u32 *a) {   // (callback, pvRef, dwFlags)
    didev *d = DEV(a);
    u32 flags = a[3] & 0xff;
    if (d->kind != DEV_JOY) { LOG("dinput: EnumObjects on keyboard/mouse not implemented (no callbacks)"); return DI_OK; }
    joyobj o[MAX_AXES + MAX_POVS + MAX_BTNS];
    int n = joy_objects(d->joy, o);
    DIDEVICEOBJECTINSTANCEA *oi = galloc(sizeof *oi);
    for (int i = 0; i < n; i++) {
        if (flags && !(o[i].type & flags)) continue;
        oi->dwSize = sizeof *oi;
        fill_objinst(oi, o[i]);
        if (guest_call(a[1], 2, GA(oi), a[2]) == DIENUM_STOP) break;
    }
    gfree(oi);
    return DI_OK;
}
static u32 IDirectInputDevice8A_GetObjectInfo(u32 *a) {   // (pdidoi, dwObj, dwHow)
    didev *d = DEV(a);
    if (!a[1]) return DIERR_INVALIDPARAM;
    if (d->kind != DEV_JOY) return DIERR_OBJECTNOTFOUND;
    joyobj o[MAX_AXES + MAX_POVS + MAX_BTNS];
    int n = joy_objects(d->joy, o), i = find_obj(d->joy, a[2], a[3], o, n);
    if (i < 0) return DIERR_OBJECTNOTFOUND;
    fill_objinst(G(a[1]), o[i]);
    return DI_OK;
}
// Applies f to the axes addressed by the property header; returns 0 if none matched.
static int for_axes(didev *d, const DIPROPHEADER *h, void (*f)(axis_prop *, const void *, void *), const void *in, void *out) {
    if (d->kind != DEV_JOY) return 0;
    if (h->dwHow == DIPH_DEVICE) { for (int i = 0; i < MAX_AXES; i++) f(&d->axis[i], in, out); return 1; }
    joyobj o[MAX_AXES + MAX_POVS + MAX_BTNS];
    int n = joy_objects(d->joy, o), i = find_obj(d->joy, h->dwObj, h->dwHow, o, n);
    if (i < 0 || o[i].type != DIDFT_ABSAXIS) return 0;
    f(&d->axis[o[i].n], in, out);
    return 1;
}
static void set_range(axis_prop *p, const void *in, void *out) { const i32 *v = in; p->min = v[0]; p->max = v[1]; }
static void set_dz(axis_prop *p, const void *in, void *out) { p->deadzone = *(const u32 *)in; }
static void set_sat(axis_prop *p, const void *in, void *out) { p->saturation = *(const u32 *)in; }
static void get_range(axis_prop *p, const void *in, void *out) { i32 *v = out; v[0] = p->min; v[1] = p->max; }
static void get_dz(axis_prop *p, const void *in, void *out) { *(u32 *)out = p->deadzone; }
static void get_sat(axis_prop *p, const void *in, void *out) { *(u32 *)out = p->saturation; }

static u32 IDirectInputDevice8A_SetProperty(u32 *a) {   // (rguidProp, pdiph); rguidProp may be MAKEDIPROP(n)
    didev *d = DEV(a);
    if (!a[2]) return DIERR_INVALIDPARAM;
    DIPROPHEADER *h = G(a[2]);
    const u32 *data = (const u32 *)(h + 1);
    u32 prop = a[1] < 0x10000 ? a[1] : 0;
    switch (prop) {
    case DIPROP_BUFFERSIZE: d->bufsize = data[0]; return DI_OK;
    case DIPROP_AXISMODE: return DI_OK;   // DIPROPAXISMODE_ABS only
    case DIPROP_RANGE: return for_axes(d, h, set_range, data, NULL) ? DI_OK : DIERR_OBJECTNOTFOUND;
    case DIPROP_DEADZONE: return for_axes(d, h, set_dz, data, NULL) ? DI_OK : DIERR_OBJECTNOTFOUND;
    case DIPROP_SATURATION: return for_axes(d, h, set_sat, data, NULL) ? DI_OK : DIERR_OBJECTNOTFOUND;
    }
    char b[40]; LOG("dinput: SetProperty(%s obj=%x how=%u) ignored", guid_str(a[1], b), h->dwObj, h->dwHow);
    return DI_OK;
}
static u32 IDirectInputDevice8A_GetProperty(u32 *a) {
    didev *d = DEV(a);
    if (!a[2]) return DIERR_INVALIDPARAM;
    DIPROPHEADER *h = G(a[2]);
    u32 *data = (u32 *)(h + 1);
    u32 prop = a[1] < 0x10000 ? a[1] : 0;
    switch (prop) {
    case DIPROP_BUFFERSIZE: data[0] = d->bufsize; return DI_OK;
    case DIPROP_AXISMODE: data[0] = 0; return DI_OK;
    case DIPROP_RANGE: return for_axes(d, h, get_range, NULL, data) ? DI_OK : DIERR_OBJECTNOTFOUND;
    case DIPROP_DEADZONE: return for_axes(d, h, get_dz, NULL, data) ? DI_OK : DIERR_OBJECTNOTFOUND;
    case DIPROP_SATURATION: return for_axes(d, h, get_sat, NULL, data) ? DI_OK : DIERR_OBJECTNOTFOUND;
    case DIPROP_VIDPID:
        if (d->kind != DEV_JOY) return DIERR_UNSUPPORTED;
        data[0] = joys[d->joy].vid | (u32)joys[d->joy].pid << 16; return DI_OK;
    case DIPROP_INSTANCENAME: case DIPROP_PRODUCTNAME: {   // DIPROPSTRING: WCHAR[260]
        const char *s = d->kind == DEV_JOY ? joys[d->joy].name : d->kind == DEV_KEYBOARD ? "Keyboard" : "Mouse";
        u16 *w = (u16 *)data; int i = 0;
        for (; s[i] && i < 259; i++) w[i] = (u8)s[i];
        w[i] = 0; return DI_OK;
    }
    }
    char b[40]; LOG("dinput: GetProperty(%s) unsupported", guid_str(a[1], b));
    return DIERR_UNSUPPORTED;
}
static u32 IDirectInputDevice8A_Acquire(u32 *a) {
    didev *d = DEV(a);
    if (d->fmt == FMT_NONE) return DIERR_INVALIDPARAM;
    if (d->acquired) return DI_NOEFFECT;
    d->acquired = 1; d->mouse_init = 0; return DI_OK;
}
static u32 IDirectInputDevice8A_Unacquire(u32 *a) {
    didev *d = DEV(a);
    if (!d->acquired) return DI_NOEFFECT;
    d->acquired = 0; return DI_OK;
}

static i32 scale_axis(const axis_prop *p, i16 raw) {
    float v = raw < 0 ? raw / 32768.0f : raw / 32767.0f, m = v < 0 ? -v : v;
    float dz = p->deadzone / 10000.0f, sat = p->saturation / 10000.0f;
    if (m <= dz) m = 0;
    else if (m >= sat || sat <= dz) m = 1;
    else m = (m - dz) / (sat - dz);
    v = v < 0 ? -m : m;
    double r = p->min + (v + 1.0) * 0.5 * ((double)p->max - p->min);
    return (i32)(r < 0 ? r - 0.5 : r + 0.5);
}
static u32 hat_to_pov(u8 h) {
    switch (h) {
    case SDL_HAT_UP: return 0;        case SDL_HAT_RIGHTUP: return 4500;
    case SDL_HAT_RIGHT: return 9000;  case SDL_HAT_RIGHTDOWN: return 13500;
    case SDL_HAT_DOWN: return 18000;  case SDL_HAT_LEFTDOWN: return 22500;
    case SDL_HAT_LEFT: return 27000;  case SDL_HAT_LEFTUP: return 31500;
    }
    return 0xFFFFFFFF;
}
// ---- scripted keyboard input (MBAA_KEYS) --------------------------------------------------------------
// MBAA_KEYS="300:Z,360:Return,420:Down+X:10" : at Present count 300 hold Z for 6 frames (default), at 360
// Return, at 420 Down and X together for 10 frames. Key names are SDL scancode names (case-insensitive:
// Z, X, Return, Space, Escape, Up, Down, Left, Right, F1, Left Shift, ...; ENTER and ESC are accepted too).
// The keys are ORed into the DirectInput keyboard state (GetDeviceState), the only way the game reads the
// keyboard for gameplay/menus.
static struct { u32 frame, dur; u8 dik[4]; } kscript[1024];
static int n_kscript = -1;
static void kscript_load(void) {
    n_kscript = 0;
    const char *s = getenv("MBAA_KEYS");
    if (!s) return;
    char buf[8192]; snprintf(buf, sizeof buf, "%s", s);
    for (char *tok = strtok(buf, ","); tok && n_kscript < 1024; tok = strtok(NULL, ",")) {
        char *c1 = strchr(tok, ':');
        if (!c1) DIE("MBAA_KEYS: bad entry \"%s\" (want frame:key[+key][:duration])", tok);
        *c1++ = 0;
        char *c2 = strchr(c1, ':');
        u32 dur = 6;
        if (c2) { *c2++ = 0; dur = (u32)atoi(c2); }
        int nk = 0;
        for (char *k = strtok_r(c1, "+", &c2); k; k = strtok_r(NULL, "+", &c2)) {
            const char *name = !strcasecmp(k, "ENTER") ? "Return" : !strcasecmp(k, "ESC") ? "Escape" : k;
            SDL_Scancode sc = SDL_GetScancodeFromName(name);
            if (sc == SDL_SCANCODE_UNKNOWN || !sdl_to_dik[sc]) DIE("MBAA_KEYS: unknown key \"%s\"", k);
            if (nk < 4) kscript[n_kscript].dik[nk++] = sdl_to_dik[sc];
        }
        kscript[n_kscript].frame = (u32)atoi(tok);
        kscript[n_kscript].dur = dur;
        n_kscript++;
    }
    LOG("dinput: MBAA_KEYS: %d scripted key presses", n_kscript);
}
static void kscript_apply(u8 *out) {
    if (n_kscript < 0) kscript_load();
    u32 f = d3d_state.frame;
    for (int i = 0; i < n_kscript; i++)
        if (f >= kscript[i].frame && f < kscript[i].frame + kscript[i].dur)
            for (int k = 0; k < 4; k++) if (kscript[i].dik[k]) out[kscript[i].dik[k]] = 0x80;
}

static u32 IDirectInputDevice8A_GetDeviceState(u32 *a) {   // (cbData, lpvData)
    didev *d = DEV(a);
    u32 n = a[1]; u8 *out = G(a[2]);
    if (!a[2]) return DIERR_INVALIDPARAM;
    if (!d->acquired) return DIERR_NOTACQUIRED;
    memset(out, 0, n);
    switch (d->fmt) {
    case FMT_KEYBOARD: {
        if (n < 256) return DIERR_INVALIDPARAM;
        int nk = 0; const u8 *ks = SDL_GetKeyboardState(&nk);
        for (int i = 0; i < nk && i < SDL_NUM_SCANCODES; i++) if (ks[i] && sdl_to_dik[i]) out[sdl_to_dik[i]] = 0x80;
        kscript_apply(out);
#ifdef __SWITCH__
        // 0x5b391c is the game's mode variable: 3 opening, 2 title, 25 main menu, 20 character select, 1 in a match
        { void nx_pad_keys(unsigned char *dik_state, int in_match); nx_pad_keys(out, GU32(0x5b391c) == 1 && GU32(0x5c5134) != 0); }   // 0x5c5134: 1 while a match runs, 0 in its pause menu
#endif
        return DI_OK;
    }
    case FMT_MOUSE: case FMT_MOUSE2: {
        if (n < (d->fmt == FMT_MOUSE ? 16u : 20u)) return DIERR_INVALIDPARAM;
        int x, y; u32 b = SDL_GetMouseState(&x, &y);
        if (!d->mouse_init) { d->mouse_x = x; d->mouse_y = y; d->mouse_init = 1; }
        i32 *l = (i32 *)out;
        l[0] = x - d->mouse_x; l[1] = y - d->mouse_y; l[2] = 0;
        d->mouse_x = x; d->mouse_y = y;
        int nb = d->fmt == FMT_MOUSE ? 4 : 8;
        static const u32 sdlb[5] = {SDL_BUTTON_LMASK, SDL_BUTTON_RMASK, SDL_BUTTON_MMASK, SDL_BUTTON_X1MASK, SDL_BUTTON_X2MASK};
        for (int i = 0; i < 5 && i < nb; i++) if (b & sdlb[i]) out[12 + i] = 0x80;
        return DI_OK;
    }
    case FMT_JOY: case FMT_JOY2: {
        u32 need = d->fmt == FMT_JOY ? 80 : 272;
        if (n < need) return DIERR_INVALIDPARAM;
        int j = d->joy, nb = d->fmt == FMT_JOY ? 32 : 128;
        SDL_JoystickUpdate();
        i32 *l = (i32 *)out;
        for (int i = 0; i < MAX_AXES; i++)   // absent axes report the centre of their range
            l[i] = i < joys[j].axes && d->sdl ? scale_axis(&d->axis[i], SDL_JoystickGetAxis(d->sdl, i)) : scale_axis(&d->axis[i], 0);
        for (int i = 0; i < MAX_POVS; i++)
            ((u32 *)(out + 0x20))[i] = i < joys[j].hats && d->sdl ? hat_to_pov(SDL_JoystickGetHat(d->sdl, i)) : 0xFFFFFFFF;
        for (int i = 0; i < joys[j].buttons && i < nb; i++)
            if (d->sdl && SDL_JoystickGetButton(d->sdl, i)) out[0x30 + i] = 0x80;
        return DI_OK;
    }
    }
    return DIERR_NOTINITIALIZED;
}
static u32 IDirectInputDevice8A_GetDeviceData(u32 *a) {   // (cbObjectData, rgdod, pdwInOut, dwFlags)
    didev *d = DEV(a);
    if (!a[3]) return DIERR_INVALIDPARAM;
    if (!d->acquired) return DIERR_NOTACQUIRED;
    GU32(a[3]) = 0;
    return DI_OK;
}
static u32 IDirectInputDevice8A_SetDataFormat(u32 *a) {
    didev *d = DEV(a);
    if (!a[1]) return DIERR_INVALIDPARAM;
    if (d->acquired) return 0x8007001Eu;   // DIERR_ACQUIRED
    DIDATAFORMAT *f = G(a[1]);
    int fmt = FMT_NONE;
    switch (f->dwDataSize) {
    case 256: fmt = FMT_KEYBOARD; break;
    case 16: fmt = FMT_MOUSE; break;
    case 20: fmt = FMT_MOUSE2; break;
    case 80: fmt = FMT_JOY; break;
    case 272: fmt = FMT_JOY2; break;
    }
    LOG("dinput: SetDataFormat(size=%u objs=%u flags=%x) -> %s", f->dwDataSize, f->dwNumObjs, f->dwFlags,
        (const char *[]){"UNKNOWN", "keyboard", "mouse", "mouse2", "joystick", "joystick2"}[fmt]);
    if (fmt == FMT_NONE) DIE("dinput: unsupported custom data format (dwDataSize=%u)", f->dwDataSize);
    d->fmt = fmt;
    return DI_OK;
}
static u32 IDirectInputDevice8A_SetEventNotification(u32 *a) { return DI_OK; }
static u32 IDirectInputDevice8A_SetCooperativeLevel(u32 *a) { return DI_OK; }
static u32 IDirectInputDevice8A_GetDeviceInfo(u32 *a) {
    didev *d = DEV(a);
    if (!a[1]) return DIERR_INVALIDPARAM;
    fill_devinst(G(a[1]), d->kind, d->joy);
    return DI_OK;
}
static u32 IDirectInputDevice8A_RunControlPanel(u32 *a) { return DI_OK; }
static u32 IDirectInputDevice8A_Initialize(u32 *a) { return DI_OK; }
static u32 IDirectInputDevice8A_CreateEffect(u32 *a) { if (a[3]) GU32(a[3]) = 0; return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_EnumEffects(u32 *a) { return DI_OK; }
static u32 IDirectInputDevice8A_GetEffectInfo(u32 *a) { return DIERR_DEVICENOTREG; }
static u32 IDirectInputDevice8A_GetForceFeedbackState(u32 *a) { return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_SendForceFeedbackCommand(u32 *a) { return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_EnumCreatedEffectObjects(u32 *a) { return DI_OK; }
static u32 IDirectInputDevice8A_Escape(u32 *a) { return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_Poll(u32 *a) {
    didev *d = DEV(a);
    if (!d->acquired) return DIERR_NOTACQUIRED;
    if (d->kind != DEV_JOY) return DI_NOEFFECT;   // keyboard/mouse are not polled devices
    SDL_JoystickUpdate();
    return DI_OK;
}
static u32 IDirectInputDevice8A_SendDeviceData(u32 *a) { return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_EnumEffectsInFile(u32 *a) { return DI_OK; }
static u32 IDirectInputDevice8A_WriteEffectToFile(u32 *a) { return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_BuildActionMap(u32 *a) { return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_SetActionMap(u32 *a) { return DIERR_UNSUPPORTED; }
static u32 IDirectInputDevice8A_GetImageInfo(u32 *a) { return DIERR_UNSUPPORTED; }

// ---- vtables (checked by tools/com_vtables.py) ------------------------------------------------------
const hle_entry di8_vt[] = {   // vtable: IDirectInput8A
    IMPL(IDirectInput8A, QueryInterface, 3), IMPL(IDirectInput8A, AddRef, 1), IMPL(IDirectInput8A, Release, 1),
    IMPL(IDirectInput8A, CreateDevice, 4), IMPL(IDirectInput8A, EnumDevices, 5),
    IMPL(IDirectInput8A, GetDeviceStatus, 2), IMPL(IDirectInput8A, RunControlPanel, 3),
    IMPL(IDirectInput8A, Initialize, 3), IMPL(IDirectInput8A, FindDevice, 4),
    IMPL(IDirectInput8A, EnumDevicesBySemantics, 6), IMPL(IDirectInput8A, ConfigureDevices, 5),
};
const int di8_vt_n = sizeof(di8_vt) / sizeof(di8_vt[0]);

const hle_entry di8dev_vt[] = {   // vtable: IDirectInputDevice8A
    IMPL(IDirectInputDevice8A, QueryInterface, 3), IMPL(IDirectInputDevice8A, AddRef, 1),
    IMPL(IDirectInputDevice8A, Release, 1), IMPL(IDirectInputDevice8A, GetCapabilities, 2),
    IMPL(IDirectInputDevice8A, EnumObjects, 4), IMPL(IDirectInputDevice8A, GetProperty, 3),
    IMPL(IDirectInputDevice8A, SetProperty, 3), IMPL(IDirectInputDevice8A, Acquire, 1),
    IMPL(IDirectInputDevice8A, Unacquire, 1), IMPL(IDirectInputDevice8A, GetDeviceState, 3),
    IMPL(IDirectInputDevice8A, GetDeviceData, 5), IMPL(IDirectInputDevice8A, SetDataFormat, 2),
    IMPL(IDirectInputDevice8A, SetEventNotification, 2), IMPL(IDirectInputDevice8A, SetCooperativeLevel, 3),
    IMPL(IDirectInputDevice8A, GetObjectInfo, 4), IMPL(IDirectInputDevice8A, GetDeviceInfo, 2),
    IMPL(IDirectInputDevice8A, RunControlPanel, 3), IMPL(IDirectInputDevice8A, Initialize, 4),
    IMPL(IDirectInputDevice8A, CreateEffect, 5), IMPL(IDirectInputDevice8A, EnumEffects, 4),
    IMPL(IDirectInputDevice8A, GetEffectInfo, 3), IMPL(IDirectInputDevice8A, GetForceFeedbackState, 2),
    IMPL(IDirectInputDevice8A, SendForceFeedbackCommand, 2),
    IMPL(IDirectInputDevice8A, EnumCreatedEffectObjects, 4), IMPL(IDirectInputDevice8A, Escape, 2),
    IMPL(IDirectInputDevice8A, Poll, 1), IMPL(IDirectInputDevice8A, SendDeviceData, 5),
    IMPL(IDirectInputDevice8A, EnumEffectsInFile, 5), IMPL(IDirectInputDevice8A, WriteEffectToFile, 5),
    IMPL(IDirectInputDevice8A, BuildActionMap, 4), IMPL(IDirectInputDevice8A, SetActionMap, 4),
    IMPL(IDirectInputDevice8A, GetImageInfo, 2),
};
const int di8dev_vt_n = sizeof(di8dev_vt) / sizeof(di8dev_vt[0]);
