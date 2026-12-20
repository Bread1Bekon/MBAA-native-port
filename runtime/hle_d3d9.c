// D3D9: Direct3DCreate9, IDirect3D9 and IDirect3DDevice9. Pipeline state is cached in `d3d_state`
// (d3d9_state.h) and translated to GL at draw time by gfx_draw.c; resources live in gfx_res.c.
// Conventions (back buffer = FBO, row 0 = top, Present flips): see gfx.h.
#include "gfx.h"
#include "com_util.h"
#include "platform.h"
#include <math.h>

struct d3d_state d3d_state;
u32 d3d9_device;
static SDL_GLContext gl_ctx;

// ---- adapter --------------------------------------------------------------------------------------
static int sdl_video_ready(void) {
    if (!SDL_WasInit(SDL_INIT_VIDEO) && SDL_InitSubSystem(SDL_INIT_VIDEO)) { LOG("d3d9: SDL video init failed: %s", SDL_GetError()); return 0; }
    return 1;
}
static void desktop_mode(D3DDISPLAYMODE *m) {
    SDL_DisplayMode dm;
    m->Width = 1920; m->Height = 1080; m->RefreshRate = 60; m->Format = D3DFMT_X8R8G8B8;
    if (sdl_video_ready() && !SDL_GetDesktopDisplayMode(0, &dm)) {
        m->Width = dm.w; m->Height = dm.h; if (dm.refresh_rate) m->RefreshRate = dm.refresh_rate;
    }
}

static D3DDISPLAYMODE modes[16]; static int nmodes;
static void build_modes(void) {
    if (nmodes) return;
    static const u16 std[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 960}, {1280, 1024},
                                 {1366, 768}, {1600, 900}, {1920, 1080}};
    D3DDISPLAYMODE d; desktop_mode(&d);
    for (unsigned i = 0; i < sizeof std / sizeof std[0]; i++)
        if (std[i][0] <= d.Width && std[i][1] <= d.Height && (std[i][0] != d.Width || std[i][1] != d.Height))
            modes[nmodes++] = (D3DDISPLAYMODE){std[i][0], std[i][1], 60, 0};
    modes[nmodes++] = (D3DDISPLAYMODE){d.Width, d.Height, d.RefreshRate, 0};
    for (int i = 1; i < nmodes; i++)   // D3D lists modes sorted by width, then height
        for (int j = i; j > 0 && (modes[j].Width < modes[j - 1].Width ||
                                  (modes[j].Width == modes[j - 1].Width && modes[j].Height < modes[j - 1].Height)); j--) {
            D3DDISPLAYMODE t = modes[j]; modes[j] = modes[j - 1]; modes[j - 1] = t;
        }
}
static int is_display_format(u32 f) { return f == D3DFMT_X8R8G8B8 || f == D3DFMT_R5G6B5 || f == D3DFMT_X1R5G5B5; }
static int is_backbuffer_format(u32 f) {
    return f == D3DFMT_X8R8G8B8 || f == D3DFMT_A8R8G8B8 || f == D3DFMT_R5G6B5 || f == D3DFMT_X1R5G5B5 || f == D3DFMT_A1R5G5B5;
}
static int is_depth_format(u32 f) {
    return f == D3DFMT_D16 || f == D3DFMT_D24S8 || f == D3DFMT_D24X8 || f == D3DFMT_D32 || f == D3DFMT_D24X4S4 ||
           f == D3DFMT_D15S1 || f == D3DFMT_D16_LOCKABLE;
}
static int is_rt_format(u32 f) {
    return f == D3DFMT_A8R8G8B8 || f == D3DFMT_X8R8G8B8 || f == D3DFMT_R5G6B5 || f == D3DFMT_X1R5G5B5 ||
           f == D3DFMT_A1R5G5B5 || f == D3DFMT_A2R10G10B10 || f == D3DFMT_A16B16G16R16F || f == D3DFMT_A32B32G32R32F ||
           f == D3DFMT_R32F || f == D3DFMT_R16F || f == D3DFMT_G16R16F || f == D3DFMT_A8B8G8R8 || f == D3DFMT_X8B8G8R8;
}
static int is_texture_format(u32 f) {
    return is_rt_format(f) || f == D3DFMT_A4R4G4B4 || f == D3DFMT_X4R4G4B4 || f == D3DFMT_A8 || f == D3DFMT_L8 ||
           f == D3DFMT_A8L8 || f == D3DFMT_L16 || f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 ||
           f == D3DFMT_DXT4 || f == D3DFMT_DXT5 || f == D3DFMT_V8U8 || f == D3DFMT_Q8W8V8U8 || f == D3DFMT_G16R16 ||
           f == D3DFMT_A16B16G16R16 || f == D3DFMT_P8 || f == D3DFMT_A8P8;
}

// Plausible modern HAL caps (values are OR-ed flag sets from d3d9caps.h, see the comments).
static void fill_caps(D3DCAPS9 *c) {
    memset(c, 0, sizeof *c);
    c->DeviceType = D3DDEVTYPE_HAL; c->AdapterOrdinal = 0;
    c->Caps = 0x00020000;                  // READ_SCANLINE
    c->Caps2 = 0x60020000;                 // FULLSCREENGAMMA | CANAUTOGENMIPMAP | DYNAMICTEXTURES
    c->Caps3 = 0x000003a0;                 // ALPHA_FULLSCREEN_FLIP_OR_DISCARD | LINEAR_TO_SRGB | COPY_TO_VIDMEM/SYSTEMMEM
    c->PresentationIntervals = 0x8000000f; // IMMEDIATE | ONE..FOUR
    c->CursorCaps = 0x00000001;            // COLOR
    c->DevCaps = 0x001bbef0;               // EXECUTE*/TLVERTEX*/TEXTUREVIDEOMEMORY/DRAWPRIMITIVES2(EX)/HWTRANSFORMANDLIGHT/HWRASTERIZATION/PUREDEVICE...
    c->PrimitiveMiscCaps = 0x001fcdf2;     // MASKZ CULL* COLORWRITEENABLE TSSARGTEMP BLENDOP SEPARATEALPHABLEND MRT* ...
    c->RasterCaps = 0x0f732191;            // DITHER ZTEST FOG* MIPMAPLODBIAS ANISOTROPY SCISSORTEST (SLOPESCALE)DEPTHBIAS ...
    c->ZCmpCaps = c->AlphaCmpCaps = 0xff;  // all 8 compare functions
    c->SrcBlendCaps = c->DestBlendCaps = 0x3fff;   // ZERO .. BOTHINVSRCALPHA | BLENDFACTOR
    c->ShadeCaps = 0x00084208;             // COLORGOURAUDRGB SPECULARGOURAUDRGB ALPHAGOURAUDBLEND FOGGOURAUD
    c->TextureCaps = 0x0001ec05;           // PERSPECTIVE ALPHA PROJECTED CUBEMAP VOLUMEMAP MIPMAP MIPVOLUMEMAP MIPCUBEMAP (no POW2: non-pow2 ok)
    c->TextureFilterCaps = 0x07030700;     // MIN/MAG POINT LINEAR ANISOTROPIC, MIP POINT LINEAR
    c->CubeTextureFilterCaps = c->VolumeTextureFilterCaps = 0x03030300;
    c->TextureAddressCaps = c->VolumeTextureAddressCaps = 0x3f;   // WRAP MIRROR CLAMP BORDER INDEPENDENTUV MIRRORONCE
    c->LineCaps = 0x3f;
    c->MaxTextureWidth = c->MaxTextureHeight = 8192;
    c->MaxVolumeExtent = 2048; c->MaxTextureRepeat = 8192; c->MaxTextureAspectRatio = 8192; c->MaxAnisotropy = 16;
    c->MaxVertexW = 1e10f;
    c->GuardBandLeft = c->GuardBandTop = -1e8f; c->GuardBandRight = c->GuardBandBottom = 1e8f;
    c->StencilCaps = 0x1ff;                // all ops | TWOSIDED
    c->FVFCaps = 0x00100008;               // PSIZE | 8 texcoord sets
    c->TextureOpCaps = 0x03ffffff;         // all texture ops
    c->MaxTextureBlendStages = 8; c->MaxSimultaneousTextures = 8;
    c->VertexProcessingCaps = 0x17b;       // TEXGEN MATERIALSOURCE7 DIRECTIONAL/POSITIONALLIGHTS LOCALVIEWER TWEENING TEXGEN_SPHEREMAP
    c->MaxActiveLights = 8; c->MaxUserClipPlanes = 6; c->MaxVertexBlendMatrices = 4; c->MaxVertexBlendMatrixIndex = 8;
    c->MaxPointSize = 8192.0f;
    c->MaxPrimitiveCount = 0x7fffffff; c->MaxVertexIndex = 0xffffff; c->MaxStreams = 16; c->MaxStreamStride = 255;
    c->VertexShaderVersion = D3DVS_VERSION(3, 0); c->MaxVertexShaderConst = 256;
    c->PixelShaderVersion = D3DPS_VERSION(3, 0); c->PixelShader1xMaxValue = 3.4028235e38f;
    c->DevCaps2 = 0x51;                    // STREAMOFFSET | CAN_STRETCHRECT_FROM_TEXTURES | VERTEXELEMENTSCANSHARESTREAMOFFSET
    c->MaxNpatchTessellationLevel = 0.0f;
    c->MasterAdapterOrdinal = 0; c->AdapterOrdinalInGroup = 0; c->NumberOfAdaptersInGroup = 1;
    c->DeclTypes = 0x3ff;                  // all UBYTE4..FLOAT16_4
    c->NumSimultaneousRTs = 4;
    c->StretchRectFilterCaps = 0x03000300; // MIN/MAG POINT LINEAR
    c->VS20Caps = (D3DVSHADERCAPS2_0){1, 24, 32, 4};          // PREDICATION
    c->PS20Caps = (D3DPSHADERCAPS2_0){0x1f, 24, 32, 4, 512};  // ARBITRARYSWIZZLE GRADIENTINSTRUCTIONS PREDICATION NODEPENDENTREADLIMIT NOTEXINSTRUCTIONLIMIT
    c->VertexTextureFilterCaps = 0x03000300;
    c->MaxVShaderInstructionsExecuted = c->MaxPShaderInstructionsExecuted = 0xffff;
    c->MaxVertexShader30InstructionSlots = c->MaxPixelShader30InstructionSlots = 4096;
}

// ---- IDirect3D9 -------------------------------------------------------------------------------------
static const WGUID IID_IDirect3D9_ = {0x81bdcbca, 0x64d4, 0x426d, {0xae, 0x8d, 0xad, 0x01, 0x47, 0xf4, 0x27, 0x5c}};
static const WGUID IID_IDirect3DDevice9_ = {0xd0223b96, 0xbf7a, 0x43fd, {0x92, 0xbd, 0xa4, 0x3b, 0x0d, 0x82, 0xb9, 0xeb}};
extern const hle_entry d3d9_vt[], d3d9_device_vt[];
extern const int d3d9_vt_n, d3d9_device_vt_n;
static u32 d3d9_obj;

static u32 IDirect3D9_QueryInterface(u32 *a) {
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirect3D9_)) { com_AddRef(a); GU32(a[2]) = a[0]; return S_OK_; }
    char b[40]; LOG("IDirect3D9::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], b));
    GU32(a[2]) = 0; return E_NOINTERFACE_;
}
#define IDirect3D9_AddRef com_AddRef
#define IDirect3D9_Release com_Release_keep
static u32 IDirect3D9_GetAdapterCount(u32 *a) { return 1; }
static u32 IDirect3D9_GetAdapterIdentifier(u32 *a) {
    if (a[1] != 0 || !a[3]) return D3DERR_INVALIDCALL;
    D3DADAPTER_IDENTIFIER9 *id = G(a[3]);
    memset(id, 0, sizeof *id);
    strcpy(id->Driver, "nvd3dum.dll");
    strcpy(id->Description, "mbaacc-nx OpenGL 3.3 (D3D9 HLE)");
    strcpy(id->DeviceName, "\\\\.\\DISPLAY1");
    id->DriverVersionHighPart = (9 << 16) | 18; id->DriverVersionLowPart = (13 << 16) | 4000;
    id->VendorId = 0x10de;   // the game special-cases 0x1002 (ATI) after this call; report NVIDIA
    id->DeviceId = 0x1c82; id->SubSysId = 0; id->Revision = 0xa1;
    id->DeviceIdentifier = (WGUID){0xd7b71e3e, 0x5fc2, 0x11cf, {0x56, 0x6c, 0x10, 0x3e, 0xa1, 0xc2, 0xd8, 0x35}};
    id->WHQLLevel = 1;
    return D3D_OK;
}
static u32 IDirect3D9_GetAdapterModeCount(u32 *a) {
    if (a[1] != 0 || !is_display_format(a[2])) return 0;
    build_modes(); return nmodes;
}
static u32 IDirect3D9_EnumAdapterModes(u32 *a) {
    build_modes();
    if (a[1] != 0 || !is_display_format(a[2]) || a[3] >= (u32)nmodes || !a[4]) return D3DERR_INVALIDCALL;
    D3DDISPLAYMODE *m = G(a[4]); *m = modes[a[3]]; m->Format = a[2];
    return D3D_OK;
}
static u32 IDirect3D9_GetAdapterDisplayMode(u32 *a) {
    if (a[1] != 0 || !a[2]) return D3DERR_INVALIDCALL;
    desktop_mode(G(a[2])); return D3D_OK;
}
static u32 IDirect3D9_CheckDeviceType(u32 *a) {   // (Adapter, DevType, DisplayFormat, BackBufferFormat, Windowed)
    u32 ok = a[1] == 0 && is_display_format(a[3]) && (is_backbuffer_format(a[4]) || (a[5] && a[4] == D3DFMT_UNKNOWN));
    return ok ? D3D_OK : D3DERR_NOTAVAILABLE;
}
static u32 IDirect3D9_CheckDeviceFormat(u32 *a) {  // (Adapter, DevType, AdapterFormat, Usage, RType, CheckFormat)
    u32 usage = a[4], rtype = a[5], f = a[6], ok;
    if (usage & D3DUSAGE_DEPTHSTENCIL) ok = is_depth_format(f);
    else if (usage & D3DUSAGE_RENDERTARGET) ok = is_rt_format(f);
    else if (rtype == D3DRTYPE_SURFACE) ok = is_texture_format(f) || is_depth_format(f);
    else if (rtype == D3DRTYPE_VERTEXBUFFER) ok = f == D3DFMT_VERTEXDATA;
    else if (rtype == D3DRTYPE_INDEXBUFFER) ok = f == D3DFMT_INDEX16 || f == D3DFMT_INDEX32;
    else ok = is_texture_format(f) || (rtype == D3DRTYPE_TEXTURE && is_depth_format(f));
    if ((usage & D3DUSAGE_QUERY_VERTEXTEXTURE) && !(f == D3DFMT_R32F || f == D3DFMT_A32B32G32R32F)) ok = 0;
    ok = ok && a[1] == 0 && is_display_format(a[3]);
    static int n; if (n++ < 64) LOG("d3d9: CheckDeviceFormat(adapterfmt=%u usage=%x rtype=%u fmt=%u) -> %s", a[3], usage, rtype, f, ok ? "ok" : "NOTAVAILABLE");
    return ok ? D3D_OK : D3DERR_NOTAVAILABLE;
}
static u32 IDirect3D9_CheckDeviceMultiSampleType(u32 *a) {  // (Adapter, DevType, SurfaceFormat, Windowed, MSType, pQuality)
    if (a[6]) GU32(a[6]) = a[5] == D3DMULTISAMPLE_NONE ? 1 : 0;
    return a[5] == D3DMULTISAMPLE_NONE ? D3D_OK : D3DERR_NOTAVAILABLE;   // MSAA would need renderer support
}
static u32 IDirect3D9_CheckDepthStencilMatch(u32 *a) {  // (Adapter, DevType, AdapterFormat, RTFormat, DSFormat)
    return is_depth_format(a[5]) && is_rt_format(a[4]) ? D3D_OK : D3DERR_NOTAVAILABLE;
}
static u32 IDirect3D9_CheckDeviceFormatConversion(u32 *a) {  // (Adapter, DevType, Source, Target)
    return is_backbuffer_format(a[3]) && is_backbuffer_format(a[4]) ? D3D_OK : D3DERR_NOTAVAILABLE;
}
static u32 IDirect3D9_GetDeviceCaps(u32 *a) {
    if (a[1] != 0 || !a[3]) return D3DERR_INVALIDCALL;
    fill_caps(G(a[3])); ((D3DCAPS9 *)G(a[3]))->DeviceType = a[2];
    return D3D_OK;
}
static u32 IDirect3D9_GetAdapterMonitor(u32 *a) { return a[1] == 0 ? 0x00010001 : 0; }

static void state_defaults(void);
static void fill_pp_defaults(D3DPRESENT_PARAMETERS *pp) {
    D3DDISPLAYMODE d; desktop_mode(&d);
    if (pp->Windowed) {
        int w = 640, h = 480;
        if (g_window) SDL_GetWindowSize(g_window, &w, &h);
        if (!pp->BackBufferWidth) pp->BackBufferWidth = w;
        if (!pp->BackBufferHeight) pp->BackBufferHeight = h;
        if (pp->BackBufferFormat == D3DFMT_UNKNOWN) pp->BackBufferFormat = d.Format;
    }
    if (!pp->BackBufferCount) pp->BackBufferCount = 1;
}
static void log_pp(const char *what, const D3DPRESENT_PARAMETERS *p) {
    LOG("d3d9: %s: backbuffer %ux%u fmt=%u count=%u ms=%u/%u swap=%u hwnd=%x windowed=%u autodepth=%u dsfmt=%u flags=%x refresh=%u interval=%x",
        what, p->BackBufferWidth, p->BackBufferHeight, p->BackBufferFormat, p->BackBufferCount, p->MultiSampleType,
        p->MultiSampleQuality, p->SwapEffect, p->hDeviceWindow, p->Windowed, p->EnableAutoDepthStencil,
        p->AutoDepthStencilFormat, p->Flags, p->FullScreen_RefreshRateInHz, p->PresentationInterval);
}
static void apply_pp(void) {
    const D3DPRESENT_PARAMETERS *p = &d3d_state.pp;
    int interval = 1;
    switch (p->PresentationInterval) {
    case D3DPRESENT_INTERVAL_IMMEDIATE: interval = 0; break;
    case D3DPRESENT_INTERVAL_TWO: interval = 2; break;
    case D3DPRESENT_INTERVAL_THREE: interval = 3; break;
    case D3DPRESENT_INTERVAL_FOUR: interval = 4; break;
    }
    gfx_set_swap_interval(interval);
    if (g_window) {
        u32 fs = SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
        if (!p->Windowed && !fs) SDL_SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN_DESKTOP);
        else if (p->Windowed && fs) SDL_SetWindowFullscreen(g_window, 0);
    }
}

// Real D3D9 switches the x87 FPU of the calling thread to single precision / round-to-nearest /
// all exceptions masked unless D3DCREATE_FPU_PRESERVE is given; the game relies on that precision.
static void d3d_fpu_setup(u32 behavior) {
    if (behavior & D3DCREATE_FPU_PRESERVE) return;
    plat_set_x87_cw(0x027f);   // real FPU natively, emulated control word in recompiled builds
}

static u32 IDirect3D9_CreateDevice(u32 *a) {  // (Adapter, DevType, hFocusWindow, BehaviorFlags, pPP, ppDevice)
    u32 behavior = a[4];
    LOG("d3d9: CreateDevice(adapter=%u type=%u focus=%x behavior=%x%s%s%s%s%s)", a[1], a[2], a[3], behavior,
        behavior & D3DCREATE_FPU_PRESERVE ? " FPU_PRESERVE" : "", behavior & D3DCREATE_MULTITHREADED ? " MULTITHREADED" : "",
        behavior & D3DCREATE_PUREDEVICE ? " PURE" : "", behavior & D3DCREATE_SOFTWARE_VERTEXPROCESSING ? " SWVP" : "",
        behavior & D3DCREATE_HARDWARE_VERTEXPROCESSING ? " HWVP" : behavior & D3DCREATE_MIXED_VERTEXPROCESSING ? " MIXEDVP" : "");
    if (a[1] != 0 || !a[5] || !a[6]) return D3DERR_INVALIDCALL;
    GU32(a[6]) = 0;
    if (d3d9_device) { LOG("d3d9: second CreateDevice not supported"); return D3DERR_NOTAVAILABLE; }
    D3DPRESENT_PARAMETERS *pp = G(a[5]);
    log_pp("CreateDevice", pp);
    if (!g_window) { LOG("d3d9: CreateDevice without a window"); return D3DERR_NOTAVAILABLE; }
    fill_pp_defaults(pp);   // D3D writes the defaults back into the caller's struct
    if (!gl_ctx) {
        gl_ctx = SDL_GL_CreateContext(g_window);
        if (!gl_ctx) { LOG("d3d9: SDL_GL_CreateContext failed: %s", SDL_GetError()); return D3DERR_NOTAVAILABLE; }
#ifdef __SWITCH__
        if (!gladLoadGL()) DIE("d3d9: gladLoadGL failed");   // must come before the first gl* call: they are pointers
#endif
        LOG("d3d9: GL %s / %s", glGetString(GL_VERSION), glGetString(GL_RENDERER));
        LOG("d3d9: GLSL %s", glGetString(GL_SHADING_LANGUAGE_VERSION));
    }
    SDL_GL_MakeCurrent(g_window, gl_ctx);
    gfx_contexts_create(gl_ctx, 0);
    GFX_ENTER("CreateDevice");   // hands the context back when this function returns
    memset(&d3d_state, 0, sizeof d3d_state);
    d3d_state.pp = *pp;
    d3d_state.creation = (D3DDEVICE_CREATION_PARAMETERS){a[1], a[2], a[3], behavior};
    d3d_state.software_vp = (behavior & D3DCREATE_SOFTWARE_VERTEXPROCESSING) != 0;
    d3d_state.created = 1;
    state_defaults();
    apply_pp();
    gfx_init(pp->BackBufferWidth, pp->BackBufferHeight);
    com_hdr *dev = com_new_(d3d9_device_vt, d3d9_device_vt_n, sizeof(com_hdr));
    d3d9_device = GA(dev);
    com_AddRef(&d3d9_obj);   // the device holds a reference to its IDirect3D9
    GU32(a[6]) = d3d9_device;
    log_pp("device created", pp);
    d3d_fpu_setup(behavior);
    return D3D_OK;
}

HLE(d3d9, Direct3DCreate9, 1) {
    LOG("d3d9: Direct3DCreate9(SDK %u)", a[0]);
    if (a[0] != D3D_SDK_VERSION) LOG("d3d9: unexpected SDK version %u", a[0]);
    if (!d3d9_obj) d3d9_obj = GA(com_new_(d3d9_vt, d3d9_vt_n, sizeof(com_hdr)));
    else com_AddRef(&d3d9_obj);
    return d3d9_obj;
}

// ---- IDirect3DDevice9: state defaults --------------------------------------------------------------
static const D3DMATRIX ident = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
static void state_defaults(void) {
    struct d3d_state *s = &d3d_state;
    u32 *rs = s->rs;
    memset(rs, 0, sizeof s->rs);
    rs[D3DRS_ZENABLE] = s->pp.EnableAutoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
    rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    rs[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    rs[D3DRS_ZWRITEENABLE] = 1;
    rs[D3DRS_LASTPIXEL] = 1;
    rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_FOGSTART] = f2u(0.0f);
    rs[D3DRS_FOGEND] = f2u(1.0f);
    rs[D3DRS_FOGDENSITY] = f2u(1.0f);
    rs[D3DRS_STENCILFAIL] = rs[D3DRS_STENCILZFAIL] = rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    rs[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_STENCILMASK] = rs[D3DRS_STENCILWRITEMASK] = 0xffffffff;
    rs[D3DRS_TEXTUREFACTOR] = 0xffffffff;
    rs[D3DRS_CLIPPING] = 1;
    rs[D3DRS_LIGHTING] = 1;
    rs[D3DRS_COLORVERTEX] = 1;
    rs[D3DRS_LOCALVIEWER] = 1;
    rs[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
    rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    rs[D3DRS_AMBIENTMATERIALSOURCE] = rs[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    rs[D3DRS_POINTSIZE] = f2u(1.0f);
    rs[D3DRS_POINTSIZE_MIN] = f2u(1.0f);
    rs[D3DRS_POINTSCALE_A] = f2u(1.0f);
    rs[D3DRS_POINTSCALE_B] = rs[D3DRS_POINTSCALE_C] = f2u(0.0f);
    rs[D3DRS_MULTISAMPLEANTIALIAS] = 1;
    rs[D3DRS_MULTISAMPLEMASK] = 0xffffffff;
    rs[D3DRS_PATCHEDGESTYLE] = D3DPATCHEDGE_DISCRETE;
    rs[D3DRS_DEBUGMONITORTOKEN] = 0xbaadcafe;   // value reported by the d3d9 runtime
    rs[D3DRS_POINTSIZE_MAX] = f2u(8192.0f);     // = caps.MaxPointSize
    rs[D3DRS_COLORWRITEENABLE] = rs[D3DRS_COLORWRITEENABLE1] = rs[D3DRS_COLORWRITEENABLE2] = rs[D3DRS_COLORWRITEENABLE3] = 0xf;
    rs[D3DRS_TWEENFACTOR] = f2u(0.0f);
    rs[D3DRS_BLENDOP] = rs[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
    rs[D3DRS_POSITIONDEGREE] = D3DDEGREE_CUBIC;
    rs[D3DRS_NORMALDEGREE] = D3DDEGREE_LINEAR;
    rs[D3DRS_MINTESSELLATIONLEVEL] = rs[D3DRS_MAXTESSELLATIONLEVEL] = f2u(1.0f);
    rs[D3DRS_ADAPTIVETESS_Z] = f2u(1.0f);
    rs[D3DRS_CCW_STENCILFAIL] = rs[D3DRS_CCW_STENCILZFAIL] = rs[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_BLENDFACTOR] = 0xffffffff;
    rs[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;

    memset(s->tss, 0, sizeof s->tss);
    for (int i = 0; i < D3D_MAX_STAGES; i++) {
        u32 *t = s->tss[i];
        t[D3DTSS_COLOROP] = i ? D3DTOP_DISABLE : D3DTOP_MODULATE;
        t[D3DTSS_ALPHAOP] = i ? D3DTOP_DISABLE : D3DTOP_SELECTARG1;
        t[D3DTSS_COLORARG1] = t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        t[D3DTSS_COLORARG2] = t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        t[D3DTSS_COLORARG0] = t[D3DTSS_ALPHAARG0] = t[D3DTSS_RESULTARG] = D3DTA_CURRENT;
        t[D3DTSS_TEXCOORDINDEX] = i;
        t[D3DTSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_DISABLE;
    }
    memset(s->samp, 0, sizeof s->samp);
    for (int i = 0; i < D3D_MAX_SAMPLERS; i++) {
        u32 *p = s->samp[i];
        p[D3DSAMP_ADDRESSU] = p[D3DSAMP_ADDRESSV] = p[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        p[D3DSAMP_MAGFILTER] = p[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
        p[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
        p[D3DSAMP_MAXANISOTROPY] = 1;
    }
    s->view = s->proj = ident;
    for (int i = 0; i < D3D_MAX_STAGES; i++) s->texture[i] = ident;
    for (int i = 0; i < D3D_MAX_WORLD; i++) s->world[i] = ident;
    s->viewport = (D3DVIEWPORT9){0, 0, s->pp.BackBufferWidth, s->pp.BackBufferHeight, 0.0f, 1.0f};
    s->scissor = (RECT9){0, 0, (i32)s->pp.BackBufferWidth, (i32)s->pp.BackBufferHeight};
    memset(&s->material, 0, sizeof s->material);
    memset(s->light, 0, sizeof s->light); memset(s->light_enable, 0, sizeof s->light_enable);
    memset(s->clip_plane, 0, sizeof s->clip_plane);
    s->fvf = 0; s->vdecl = 0;
    for (int i = 0; i < D3D_MAX_STREAMS; i++) s->stream_freq[i] = 1;
    s->npatch_mode = 0.0f;
    for (int i = 0; i < 256; i++) s->gamma.red[i] = s->gamma.green[i] = s->gamma.blue[i] = (u16)(i * 257);
    memset(s->vs_const_f, 0, sizeof s->vs_const_f); memset(s->vs_const_i, 0, sizeof s->vs_const_i); memset(s->vs_const_b, 0, sizeof s->vs_const_b);
    memset(s->ps_const_f, 0, sizeof s->ps_const_f); memset(s->ps_const_i, 0, sizeof s->ps_const_i); memset(s->ps_const_b, 0, sizeof s->ps_const_b);
}

// ---- IDirect3DDevice9: methods ---------------------------------------------------------------------
static u32 IDirect3DDevice9_QueryInterface(u32 *a) { GFX_ENTER("QueryInterface");
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirect3DDevice9_)) { com_AddRef(a); GU32(a[2]) = a[0]; return S_OK_; }
    char b[40]; LOG("IDirect3DDevice9::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], b));
    GU32(a[2]) = 0; return E_NOINTERFACE_;
}
#define IDirect3DDevice9_AddRef com_AddRef
static u32 IDirect3DDevice9_Release(u32 *a) { GFX_ENTER("Release");
    com_hdr *o = G(a[0]);
    if (--o->refs) return o->refs;
    LOG("d3d9: device released");
    // The GL context stays until the process ends: the game releases surfaces and textures after the device.
    d3d_state.created = 0; d3d9_device = 0;
    com_Release_keep(&d3d9_obj);
    gfree(o);
    return 0;
}
static u32 IDirect3DDevice9_TestCooperativeLevel(u32 *a) { (void)a; return D3D_OK; }   // no GL needed: do not take the context
static u32 IDirect3DDevice9_GetAvailableTextureMem(u32 *a) { GFX_ENTER("GetAvailableTextureMem"); return 2047u << 20; }
static u32 IDirect3DDevice9_EvictManagedResources(u32 *a) { GFX_ENTER("EvictManagedResources"); return D3D_OK; }
static u32 IDirect3DDevice9_GetDirect3D(u32 *a) { GFX_ENTER("GetDirect3D");
    if (!a[1]) return D3DERR_INVALIDCALL;
    com_AddRef(&d3d9_obj); GU32(a[1]) = d3d9_obj; return D3D_OK;
}
static u32 IDirect3DDevice9_GetDeviceCaps(u32 *a) { GFX_ENTER("GetDeviceCaps");
    if (!a[1]) return D3DERR_INVALIDCALL;
    fill_caps(G(a[1])); return D3D_OK;
}
static u32 IDirect3DDevice9_GetDisplayMode(u32 *a) { GFX_ENTER("GetDisplayMode");  // (iSwapChain, pMode)
    if (a[1] != 0 || !a[2]) return D3DERR_INVALIDCALL;
    D3DDISPLAYMODE *m = G(a[2]);
    desktop_mode(m);
    if (!d3d_state.pp.Windowed) {
        m->Width = d3d_state.pp.BackBufferWidth; m->Height = d3d_state.pp.BackBufferHeight;
        m->Format = d3d_state.pp.BackBufferFormat;
        if (d3d_state.pp.FullScreen_RefreshRateInHz) m->RefreshRate = d3d_state.pp.FullScreen_RefreshRateInHz;
    }
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetCreationParameters(u32 *a) { GFX_ENTER("GetCreationParameters");
    if (!a[1]) return D3DERR_INVALIDCALL;
    *(D3DDEVICE_CREATION_PARAMETERS *)G(a[1]) = d3d_state.creation; return D3D_OK;
}
static u32 IDirect3DDevice9_ShowCursor(u32 *a) { GFX_ENTER("ShowCursor"); static u32 shown; u32 prev = shown; shown = a[1]; return prev; }
static u32 IDirect3DDevice9_Reset(u32 *a) { GFX_ENTER("Reset");
    if (!a[1]) return D3DERR_INVALIDCALL;
    D3DPRESENT_PARAMETERS *pp = G(a[1]);
    log_pp("Reset", pp);
    fill_pp_defaults(pp);
    d3d_state.pp = *pp;
    d3d_state.in_scene = 0;
    gfx_surf *bb = gfx_surf_of(gfx_backbuffer_surf);
    if (pp->BackBufferWidth != bb->w || pp->BackBufferHeight != bb->h)
        DIE("d3d9: Reset to a different back buffer size (%ux%u -> %ux%u) not implemented", bb->w, bb->h, pp->BackBufferWidth, pp->BackBufferHeight);
    state_defaults();   // Reset returns every device state to its default
    apply_pp();
    gfx_set_render_target(gfx_backbuffer_surf);
    gfx_set_depth_surface(gfx_autodepth_surf);
    for (int i = 0; i < 16; i++) if (gfx_stage_tex[i]) { gfx_obj_release(gfx_stage_tex[i]); gfx_stage_tex[i] = 0; }
    return D3D_OK;
}
static u32 IDirect3DDevice9_Present(u32 *a) { GFX_ENTER("Present");  // (pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion)
    if (a[1] || a[2] || a[3]) { static int once; if (!once++) LOG("d3d9: Present with src/dst rect or window override (ignored)"); }
    gfx_present();
    d3d_state.frame++;
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetRasterStatus(u32 *a) { GFX_ENTER("GetRasterStatus");  // (iSwapChain, pRasterStatus)
    if (a[1] != 0 || !a[2]) return D3DERR_INVALIDCALL;
    static u32 line; line = (line + 37) % (d3d_state.pp.BackBufferHeight ? d3d_state.pp.BackBufferHeight : 480);
    *(D3DRASTER_STATUS *)G(a[2]) = (D3DRASTER_STATUS){0, line};
    return D3D_OK;
}
static u32 IDirect3DDevice9_SetDialogBoxMode(u32 *a) { GFX_ENTER("SetDialogBoxMode"); return D3D_OK; }
static u32 IDirect3DDevice9_SetGammaRamp(u32 *a) { GFX_ENTER("SetGammaRamp");  // (iSwapChain, Flags, pRamp)
    if (a[3]) d3d_state.gamma = *(D3DGAMMARAMP *)G(a[3]);
    return D3D_OK;   // (void method in the header; return value ignored)
}
static u32 IDirect3DDevice9_GetGammaRamp(u32 *a) { GFX_ENTER("GetGammaRamp");
    if (a[2]) *(D3DGAMMARAMP *)G(a[2]) = d3d_state.gamma;
    return D3D_OK;
}
static u32 IDirect3DDevice9_BeginScene(u32 *a) { GFX_ENTER("BeginScene");
    if (d3d_state.in_scene) return D3DERR_INVALIDCALL;
    d3d_state.in_scene = 1; return D3D_OK;
}
static u32 IDirect3DDevice9_EndScene(u32 *a) { GFX_ENTER("EndScene");
    if (!d3d_state.in_scene) return D3DERR_INVALIDCALL;
    d3d_state.in_scene = 0; return D3D_OK;
}

static u32 IDirect3DDevice9_Clear(u32 *a) { GFX_ENTER("Clear");  // (Count, pRects, Flags, Color, Z, Stencil)
    gfx_clear(a[1], a[1] && a[2] ? G(a[2]) : NULL, a[3], a[4], u2f(a[5]), a[6]);
    return D3D_OK;
}

static D3DMATRIX *xform(u32 t) {
    if (t == D3DTS_VIEW) return &d3d_state.view;
    if (t == D3DTS_PROJECTION) return &d3d_state.proj;
    if (t >= D3DTS_TEXTURE0 && t <= D3DTS_TEXTURE7) return &d3d_state.texture[t - D3DTS_TEXTURE0];
    if (t >= 256 && t < 256 + D3D_MAX_WORLD) return &d3d_state.world[t - 256];
    LOG("d3d9: transform state %u ignored", t);
    return NULL;
}
static void mat_mul(D3DMATRIX *out, const D3DMATRIX *x, const D3DMATRIX *y) {
    D3DMATRIX t;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            t.m[i][j] = x->m[i][0] * y->m[0][j] + x->m[i][1] * y->m[1][j] + x->m[i][2] * y->m[2][j] + x->m[i][3] * y->m[3][j];
    *out = t;
}
static u32 IDirect3DDevice9_SetTransform(u32 *a) { GFX_ENTER("SetTransform");
    D3DMATRIX *m = xform(a[1]);
    if (!a[2]) return D3DERR_INVALIDCALL;
    if (m) *m = *(D3DMATRIX *)G(a[2]);
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetTransform(u32 *a) { GFX_ENTER("GetTransform");
    D3DMATRIX *m = xform(a[1]);
    if (!a[2]) return D3DERR_INVALIDCALL;
    *(D3DMATRIX *)G(a[2]) = m ? *m : ident;
    return D3D_OK;
}
static u32 IDirect3DDevice9_MultiplyTransform(u32 *a) { GFX_ENTER("MultiplyTransform");   // state = pMatrix * state
    D3DMATRIX *m = xform(a[1]);
    if (!a[2]) return D3DERR_INVALIDCALL;
    if (m) mat_mul(m, G(a[2]), m);
    return D3D_OK;
}
static u32 IDirect3DDevice9_SetViewport(u32 *a) { GFX_ENTER("SetViewport");
    if (!a[1]) return D3DERR_INVALIDCALL;
    d3d_state.viewport = *(D3DVIEWPORT9 *)G(a[1]); return D3D_OK;
}
static u32 IDirect3DDevice9_GetViewport(u32 *a) { GFX_ENTER("GetViewport");
    if (!a[1]) return D3DERR_INVALIDCALL;
    *(D3DVIEWPORT9 *)G(a[1]) = d3d_state.viewport; return D3D_OK;
}
static u32 IDirect3DDevice9_SetMaterial(u32 *a) { GFX_ENTER("SetMaterial");
    if (!a[1]) return D3DERR_INVALIDCALL;
    d3d_state.material = *(D3DMATERIAL9 *)G(a[1]); return D3D_OK;
}
static u32 IDirect3DDevice9_GetMaterial(u32 *a) { GFX_ENTER("GetMaterial");
    if (!a[1]) return D3DERR_INVALIDCALL;
    *(D3DMATERIAL9 *)G(a[1]) = d3d_state.material; return D3D_OK;
}
static u32 IDirect3DDevice9_SetLight(u32 *a) { GFX_ENTER("SetLight");
    if (!a[2]) return D3DERR_INVALIDCALL;
    if (a[1] < D3D_MAX_LIGHTS) d3d_state.light[a[1]] = *(D3DLIGHT9 *)G(a[2]);
    else LOG("d3d9: SetLight(%u) ignored", a[1]);
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetLight(u32 *a) { GFX_ENTER("GetLight");
    if (!a[2] || a[1] >= D3D_MAX_LIGHTS) return D3DERR_INVALIDCALL;
    *(D3DLIGHT9 *)G(a[2]) = d3d_state.light[a[1]]; return D3D_OK;
}
static u32 IDirect3DDevice9_LightEnable(u32 *a) { GFX_ENTER("LightEnable");
    if (a[1] < D3D_MAX_LIGHTS) d3d_state.light_enable[a[1]] = a[2] != 0;
    else LOG("d3d9: LightEnable(%u) ignored", a[1]);
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetLightEnable(u32 *a) { GFX_ENTER("GetLightEnable");
    if (!a[2] || a[1] >= D3D_MAX_LIGHTS) return D3DERR_INVALIDCALL;
    GU32(a[2]) = d3d_state.light_enable[a[1]] ? 128 : 0;   // d3d9 reports TRUE as 128
    return D3D_OK;
}
static u32 IDirect3DDevice9_SetClipPlane(u32 *a) { GFX_ENTER("SetClipPlane");
    if (a[1] >= D3D_MAX_CLIPPLANES || !a[2]) return D3DERR_INVALIDCALL;
    memcpy(d3d_state.clip_plane[a[1]], G(a[2]), 16); return D3D_OK;
}
static u32 IDirect3DDevice9_GetClipPlane(u32 *a) { GFX_ENTER("GetClipPlane");
    if (a[1] >= D3D_MAX_CLIPPLANES || !a[2]) return D3DERR_INVALIDCALL;
    memcpy(G(a[2]), d3d_state.clip_plane[a[1]], 16); return D3D_OK;
}
static u32 IDirect3DDevice9_SetRenderState(u32 *a) { GFX_ENTER("SetRenderState");
    if (a[1] >= D3D_MAX_RS) return D3DERR_INVALIDCALL;
    d3d_state.rs[a[1]] = a[2]; return D3D_OK;
}
static u32 IDirect3DDevice9_GetRenderState(u32 *a) { GFX_ENTER("GetRenderState");
    if (a[1] >= D3D_MAX_RS || !a[2]) return D3DERR_INVALIDCALL;
    GU32(a[2]) = d3d_state.rs[a[1]]; return D3D_OK;
}
static u32 IDirect3DDevice9_SetClipStatus(u32 *a) { GFX_ENTER("SetClipStatus");
    if (!a[1]) return D3DERR_INVALIDCALL;
    d3d_state.clip_status = *(D3DCLIPSTATUS9 *)G(a[1]); return D3D_OK;
}
static u32 IDirect3DDevice9_GetClipStatus(u32 *a) { GFX_ENTER("GetClipStatus");
    if (!a[1]) return D3DERR_INVALIDCALL;
    *(D3DCLIPSTATUS9 *)G(a[1]) = d3d_state.clip_status; return D3D_OK;
}
static u32 IDirect3DDevice9_GetTextureStageState(u32 *a) { GFX_ENTER("GetTextureStageState");
    if (a[1] >= D3D_MAX_STAGES || a[2] >= D3D_MAX_TSS || !a[3]) return D3DERR_INVALIDCALL;
    GU32(a[3]) = d3d_state.tss[a[1]][a[2]]; return D3D_OK;
}
static u32 IDirect3DDevice9_SetTextureStageState(u32 *a) { GFX_ENTER("SetTextureStageState");
    if (a[1] >= D3D_MAX_STAGES || a[2] >= D3D_MAX_TSS) return D3DERR_INVALIDCALL;
    d3d_state.tss[a[1]][a[2]] = a[3]; return D3D_OK;
}
static u32 IDirect3DDevice9_GetSamplerState(u32 *a) { GFX_ENTER("GetSamplerState");
    int s = d3d_sampler_index(a[1]);
    if (s < 0 || a[2] >= D3D_MAX_SAMP || !a[3]) return D3DERR_INVALIDCALL;
    GU32(a[3]) = d3d_state.samp[s][a[2]]; return D3D_OK;
}
static u32 IDirect3DDevice9_SetSamplerState(u32 *a) { GFX_ENTER("SetSamplerState");
    int s = d3d_sampler_index(a[1]);
    if (s < 0 || a[2] >= D3D_MAX_SAMP) return D3DERR_INVALIDCALL;
    d3d_state.samp[s][a[2]] = a[3]; return D3D_OK;
}
static u32 IDirect3DDevice9_ValidateDevice(u32 *a) { GFX_ENTER("ValidateDevice"); if (a[1]) GU32(a[1]) = 1; return D3D_OK; }
static u32 IDirect3DDevice9_SetScissorRect(u32 *a) { GFX_ENTER("SetScissorRect");
    if (!a[1]) return D3DERR_INVALIDCALL;
    d3d_state.scissor = *(RECT9 *)G(a[1]); return D3D_OK;
}
static u32 IDirect3DDevice9_GetScissorRect(u32 *a) { GFX_ENTER("GetScissorRect");
    if (!a[1]) return D3DERR_INVALIDCALL;
    *(RECT9 *)G(a[1]) = d3d_state.scissor; return D3D_OK;
}
static u32 IDirect3DDevice9_SetSoftwareVertexProcessing(u32 *a) { GFX_ENTER("SetSoftwareVertexProcessing"); d3d_state.software_vp = a[1] != 0; return D3D_OK; }
static u32 IDirect3DDevice9_GetSoftwareVertexProcessing(u32 *a) { GFX_ENTER("GetSoftwareVertexProcessing"); return d3d_state.software_vp; }
static u32 IDirect3DDevice9_SetNPatchMode(u32 *a) { GFX_ENTER("SetNPatchMode"); d3d_state.npatch_mode = u2f(a[1]); return D3D_OK; }
// GetNPatchMode returns a float (st(0) on x86), which an HLE function cannot produce: left TODO.
static u32 IDirect3DDevice9_SetFVF(u32 *a) { GFX_ENTER("SetFVF"); d3d_state.fvf = a[1]; d3d_state.vdecl = 0; return D3D_OK; }
static u32 IDirect3DDevice9_GetFVF(u32 *a) { GFX_ENTER("GetFVF");
    if (!a[1]) return D3DERR_INVALIDCALL;
    GU32(a[1]) = d3d_state.fvf; return D3D_OK;
}
static u32 IDirect3DDevice9_SetStreamSourceFreq(u32 *a) { GFX_ENTER("SetStreamSourceFreq");
    if (a[1] >= D3D_MAX_STREAMS) return D3DERR_INVALIDCALL;
    d3d_state.stream_freq[a[1]] = a[2]; return D3D_OK;
}
static u32 IDirect3DDevice9_GetStreamSourceFreq(u32 *a) { GFX_ENTER("GetStreamSourceFreq");
    if (a[1] >= D3D_MAX_STREAMS || !a[2]) return D3DERR_INVALIDCALL;
    GU32(a[2]) = d3d_state.stream_freq[a[1]]; return D3D_OK;
}

// shader constants: (StartRegister, pData, Count); F = 4 floats, I = 4 ints, B = 1 BOOL per register
#define CONST_RW(name, arr, limit, regsize)                                                    \
    static u32 IDirect3DDevice9_Set##name(u32 *a) {                                            \
        GFX_ENTER("Set" #name);                                                                \
        if (a[1] + a[3] > (limit) || a[1] + a[3] < a[1] || (a[3] && !a[2])) return D3DERR_INVALIDCALL; \
        memcpy((u8 *)d3d_state.arr + a[1] * (regsize), G(a[2]), a[3] * (regsize));              \
        return D3D_OK;                                                                         \
    }                                                                                          \
    static u32 IDirect3DDevice9_Get##name(u32 *a) {                                            \
        GFX_ENTER("Get" #name);                                                                \
        if (a[1] + a[3] > (limit) || a[1] + a[3] < a[1] || (a[3] && !a[2])) return D3DERR_INVALIDCALL; \
        memcpy(G(a[2]), (u8 *)d3d_state.arr + a[1] * (regsize), a[3] * (regsize));              \
        return D3D_OK;                                                                         \
    }
CONST_RW(VertexShaderConstantF, vs_const_f, D3D_VS_CONST_F, 16)
CONST_RW(VertexShaderConstantI, vs_const_i, D3D_CONST_IB, 16)
CONST_RW(VertexShaderConstantB, vs_const_b, D3D_CONST_IB, 4)
CONST_RW(PixelShaderConstantF, ps_const_f, D3D_PS_CONST_F, 16)
CONST_RW(PixelShaderConstantI, ps_const_i, D3D_CONST_IB, 16)
CONST_RW(PixelShaderConstantB, ps_const_b, D3D_CONST_IB, 4)
static u32 IDirect3DDevice9_GetNumberOfSwapChains(u32 *a) { GFX_ENTER("GetNumberOfSwapChains"); return 1; }


// ---- resources / render targets / drawing -----------------------------------------------------------
static u32 IDirect3DDevice9_GetBackBuffer(u32 *a) { GFX_ENTER("GetBackBuffer");  // (iSwapChain, iBackBuffer, Type, ppBackBuffer)
    if (a[1] != 0 || a[2] != 0 || !a[4]) return D3DERR_INVALIDCALL;
    gfx_obj_addref(gfx_backbuffer_surf);
    GU32(a[4]) = gfx_backbuffer_surf;
    return D3D_OK;
}
static u32 IDirect3DDevice9_CreateTexture(u32 *a) { GFX_ENTER("CreateTexture");  // (W, H, Levels, Usage, Format, Pool, ppTexture, pSharedHandle)
    if (!a[7]) return D3DERR_INVALIDCALL;
    gfx_check_thread("CreateTexture");
    int id = gfx_tex_new(a[1], a[2], a[3], a[4], a[5], a[6], 1);
    if (id < 0) return D3DERR_INVALIDCALL;
    GU32(a[7]) = gfx_texs[id].obj;
    return D3D_OK;
}
static u32 IDirect3DDevice9_CreateDepthStencilSurface(u32 *a) { GFX_ENTER("CreateDepthStencilSurface");  // (W, H, Format, MultiSample, MSQuality, Discard, ppSurface, pSharedHandle)
    if (!a[7]) return D3DERR_INVALIDCALL;
    if (a[4] != D3DMULTISAMPLE_NONE) DIE("d3d9: multisampled depth surface");
    int sid = gfx_surf_new_depth(a[1], a[2], a[3]);
    GU32(a[7]) = gfx_surfs[sid].obj;
    LOG("d3d9: CreateDepthStencilSurface(%ux%u fmt=%u) -> %08x", a[1], a[2], a[3], GU32(a[7]));
    return D3D_OK;
}
static u32 IDirect3DDevice9_CreateOffscreenPlainSurface(u32 *a) { GFX_ENTER("CreateOffscreenPlainSurface");  // (W, H, Format, Pool, ppSurface, pSharedHandle)
    if (!a[5]) return D3DERR_INVALIDCALL;
    int sid = gfx_surf_new_plain(a[1], a[2], a[3], a[4]);
    GU32(a[5]) = gfx_surfs[sid].obj;
    LOG("d3d9: CreateOffscreenPlainSurface(%ux%u fmt=%u pool=%u) -> %08x", a[1], a[2], a[3], a[4], GU32(a[5]));
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetRenderTargetData(u32 *a) { GFX_ENTER("GetRenderTargetData");  // (pRenderTarget, pDestSurface)
    gfx_surf *src = gfx_surf_of(a[1]), *dst = gfx_surf_of(a[2]);
    if (!src || !dst || src->w != dst->w || src->h != dst->h) return D3DERR_INVALIDCALL;
    if ((dst->fmt != D3DFMT_X8R8G8B8 && dst->fmt != D3DFMT_A8R8G8B8) || (src->fmt != D3DFMT_X8R8G8B8 && src->fmt != D3DFMT_A8R8G8B8))
        DIE("d3d9: GetRenderTargetData format %u -> %u not implemented", src->fmt, dst->fmt);
    u32 pitch; u8 *m = gfx_surf_mem(dst, &pitch);
    if (!m || !gfx_surf_read_rt(src, m, pitch)) return D3DERR_INVALIDCALL;
    if (src->fmt == D3DFMT_X8R8G8B8) for (u32 y = 0; y < dst->h; y++) for (u32 x = 0; x < dst->w; x++) m[y * pitch + x * 4 + 3] = 255;
    gfx_surf_touched(dst);
    return D3D_OK;
}
static u32 IDirect3DDevice9_ColorFill(u32 *a) { GFX_ENTER("ColorFill");  // (pSurface, pRect, color)
    gfx_surf *s = gfx_surf_of(a[1]);
    if (!s) return D3DERR_INVALIDCALL;
    RECT9 r = a[2] ? *(RECT9 *)G(a[2]) : (RECT9){0, 0, (i32)s->w, (i32)s->h};
    u32 pitch; u8 *m = gfx_surf_mem(s, &pitch);
    if (m) {
        float c[4] = {((a[3] >> 16) & 255) / 255.0f, ((a[3] >> 8) & 255) / 255.0f, (a[3] & 255) / 255.0f, (a[3] >> 24) / 255.0f};
        u32 bpp = gfx_format(s->fmt)->bpp;
        for (i32 y = r.top; y < r.bottom; y++) for (i32 x = r.left; x < r.right; x++) gfx_pack(s->fmt, m + y * pitch + x * bpp, c);
        gfx_surf_touched(s);
        return D3D_OK;
    }
    // render target: clear through the draw FBO with the viewport temporarily set to the rect
    u32 old_rt = gfx_cur_rt(); gfx_obj_addref(old_rt);
    D3DVIEWPORT9 vp = d3d_state.viewport;
    gfx_set_render_target(a[1]);
    d3d_state.viewport = (D3DVIEWPORT9){(u32)r.left, (u32)r.top, (u32)(r.right - r.left), (u32)(r.bottom - r.top), 0, 1};
    gfx_clear(0, NULL, D3DCLEAR_TARGET, a[3], 1, 0);
    gfx_set_render_target(old_rt); gfx_obj_release(old_rt);
    d3d_state.viewport = vp;
    return D3D_OK;
}
static u32 IDirect3DDevice9_StretchRect(u32 *a) { GFX_ENTER("StretchRect");  // (pSrc, pSrcRect, pDst, pDstRect, Filter)
    gfx_surf *s = gfx_surf_of(a[1]), *d = gfx_surf_of(a[3]);
    if (!s || !d) return D3DERR_INVALIDCALL;
    gfx_stretch(s, a[2] ? G(a[2]) : NULL, d, a[4] ? G(a[4]) : NULL, a[5] == D3DTEXF_LINEAR);
    return D3D_OK;
}
static void full_viewport(u32 surf) {
    gfx_surf *s = gfx_surf_of(surf);
    d3d_state.viewport = (D3DVIEWPORT9){0, 0, s->w, s->h, 0.0f, 1.0f};
    d3d_state.scissor = (RECT9){0, 0, (i32)s->w, (i32)s->h};
}
static u32 IDirect3DDevice9_SetRenderTarget(u32 *a) { GFX_ENTER("SetRenderTarget");  // (RenderTargetIndex, pRenderTarget)
    gfx_check_thread("SetRenderTarget");
    if (a[1] >= 4 || (a[1] == 0 && !a[2])) return D3DERR_INVALIDCALL;
    gfx_surf *s = gfx_surf_of(a[2]);
    if (s && (s->kind != SURF_TEXLEVEL || !(s->usage & D3DUSAGE_RENDERTARGET))) return D3DERR_INVALIDCALL;
    gfx_set_render_target_n(a[1], a[2]);
    if (a[1] == 0) full_viewport(a[2]);   // D3D9 resets viewport and scissor rect for target 0
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetRenderTarget(u32 *a) { GFX_ENTER("GetRenderTarget");  // (RenderTargetIndex, ppRenderTarget)
    if (!a[2]) return D3DERR_INVALIDCALL;
    if (a[1] >= 4) return D3DERR_INVALIDCALL;
    u32 s = gfx_cur_rt_n(a[1]);
    if (!s) { GU32(a[2]) = 0; return D3DERR_NOTFOUND; }
    gfx_obj_addref(s); GU32(a[2]) = s;
    return D3D_OK;
}
static u32 IDirect3DDevice9_SetDepthStencilSurface(u32 *a) { GFX_ENTER("SetDepthStencilSurface"); gfx_set_depth_surface(a[1]); return D3D_OK; }
static u32 IDirect3DDevice9_GetDepthStencilSurface(u32 *a) { GFX_ENTER("GetDepthStencilSurface");
    if (!a[1]) return D3DERR_INVALIDCALL;
    u32 s = gfx_cur_ds();
    GU32(a[1]) = s;
    if (!s) return D3DERR_NOTFOUND;
    gfx_obj_addref(s);
    return D3D_OK;
}
static u32 IDirect3DDevice9_SetTexture(u32 *a) { GFX_ENTER("SetTexture");  // (Stage, pTexture)
    if (a[1] >= 16) DIE("d3d9: SetTexture(stage %u) not implemented", a[1]);
    if (a[2]) gfx_tex_id(a[2]);   // validates
    if (gfx_stage_tex[a[1]] == a[2]) return D3D_OK;
    if (a[2]) gfx_obj_addref(a[2]);
    if (gfx_stage_tex[a[1]]) gfx_obj_release(gfx_stage_tex[a[1]]);
    gfx_stage_tex[a[1]] = a[2];
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetTexture(u32 *a) { GFX_ENTER("GetTexture");
    if (a[1] >= 16 || !a[2]) return D3DERR_INVALIDCALL;
    GU32(a[2]) = gfx_stage_tex[a[1]];
    if (gfx_stage_tex[a[1]]) gfx_obj_addref(gfx_stage_tex[a[1]]);
    return D3D_OK;
}
// Shader objects: the game never creates any (no CreateVertexShader/CreatePixelShader); effects bind their
// GLSL programs directly (hle_d3dx9_fx.c). SetVertexShader/SetPixelShader(NULL) return to fixed function.
static u32 IDirect3DDevice9_SetVertexShader(u32 *a) { GFX_ENTER("SetVertexShader");
    if (a[1]) DIE("d3d9: SetVertexShader(%08x) with a shader object not implemented", a[1]);
    gfx_cur_ps = NULL;
    return D3D_OK;
}
static u32 IDirect3DDevice9_SetPixelShader(u32 *a) { GFX_ENTER("SetPixelShader");
    if (a[1]) DIE("d3d9: SetPixelShader(%08x) with a shader object not implemented", a[1]);
    gfx_cur_ps = NULL;
    return D3D_OK;
}
static u32 IDirect3DDevice9_GetVertexShader(u32 *a) { GFX_ENTER("GetVertexShader"); if (a[1]) GU32(a[1]) = 0; return D3D_OK; }
static u32 IDirect3DDevice9_GetPixelShader(u32 *a) { GFX_ENTER("GetPixelShader"); if (a[1]) GU32(a[1]) = 0; return D3D_OK; }
static u32 IDirect3DDevice9_DrawIndexedPrimitiveUP(u32 *a) { GFX_ENTER("DrawIndexedPrimitiveUP");
    // (PrimitiveType, MinVertexIndex, NumVertices, PrimitiveCount, pIndexData, IndexDataFormat, pVertexStreamZeroData, Stride)
    if (!a[5] || !a[7]) return D3DERR_INVALIDCALL;
    if (a[6] != D3DFMT_INDEX16 && a[6] != D3DFMT_INDEX32) return D3DERR_INVALIDCALL;
    gfx_draw_indexed_up(a[1], a[2], a[3], a[4], G(a[5]), a[6] == D3DFMT_INDEX32, G(a[7]), a[8]);
    return D3D_OK;
}

// ---- vtables (checked by tools/com_vtables.py) ------------------------------------------------------
const hle_entry d3d9_vt[] = {   // vtable: IDirect3D9
    IMPL(IDirect3D9, QueryInterface, 3), IMPL(IDirect3D9, AddRef, 1), IMPL(IDirect3D9, Release, 1),
    METHOD_TODO(IDirect3D9, RegisterSoftwareDevice, 2), IMPL(IDirect3D9, GetAdapterCount, 1),
    IMPL(IDirect3D9, GetAdapterIdentifier, 4), IMPL(IDirect3D9, GetAdapterModeCount, 3),
    IMPL(IDirect3D9, EnumAdapterModes, 5), IMPL(IDirect3D9, GetAdapterDisplayMode, 3),
    IMPL(IDirect3D9, CheckDeviceType, 6), IMPL(IDirect3D9, CheckDeviceFormat, 7),
    IMPL(IDirect3D9, CheckDeviceMultiSampleType, 7), IMPL(IDirect3D9, CheckDepthStencilMatch, 6),
    IMPL(IDirect3D9, CheckDeviceFormatConversion, 5), IMPL(IDirect3D9, GetDeviceCaps, 4),
    IMPL(IDirect3D9, GetAdapterMonitor, 2), IMPL(IDirect3D9, CreateDevice, 7),
};
const int d3d9_vt_n = sizeof(d3d9_vt) / sizeof(d3d9_vt[0]);

const hle_entry d3d9_device_vt[] = {   // vtable: IDirect3DDevice9
    IMPL(IDirect3DDevice9, QueryInterface, 3), IMPL(IDirect3DDevice9, AddRef, 1),
    IMPL(IDirect3DDevice9, Release, 1), IMPL(IDirect3DDevice9, TestCooperativeLevel, 1),
    IMPL(IDirect3DDevice9, GetAvailableTextureMem, 1), IMPL(IDirect3DDevice9, EvictManagedResources, 1),
    IMPL(IDirect3DDevice9, GetDirect3D, 2), IMPL(IDirect3DDevice9, GetDeviceCaps, 2),
    IMPL(IDirect3DDevice9, GetDisplayMode, 3), IMPL(IDirect3DDevice9, GetCreationParameters, 2),
    METHOD_TODO(IDirect3DDevice9, SetCursorProperties, 4), METHOD_TODO(IDirect3DDevice9, SetCursorPosition, 4),
    IMPL(IDirect3DDevice9, ShowCursor, 2), METHOD_TODO(IDirect3DDevice9, CreateAdditionalSwapChain, 3),
    METHOD_TODO(IDirect3DDevice9, GetSwapChain, 3), IMPL(IDirect3DDevice9, GetNumberOfSwapChains, 1),
    IMPL(IDirect3DDevice9, Reset, 2), IMPL(IDirect3DDevice9, Present, 5),
    IMPL(IDirect3DDevice9, GetBackBuffer, 5), IMPL(IDirect3DDevice9, GetRasterStatus, 3),
    IMPL(IDirect3DDevice9, SetDialogBoxMode, 2), IMPL(IDirect3DDevice9, SetGammaRamp, 4),
    IMPL(IDirect3DDevice9, GetGammaRamp, 3), IMPL(IDirect3DDevice9, CreateTexture, 9),
    METHOD_TODO(IDirect3DDevice9, CreateVolumeTexture, 10), METHOD_TODO(IDirect3DDevice9, CreateCubeTexture, 8),
    METHOD_TODO(IDirect3DDevice9, CreateVertexBuffer, 7), METHOD_TODO(IDirect3DDevice9, CreateIndexBuffer, 7),
    METHOD_TODO(IDirect3DDevice9, CreateRenderTarget, 9),
    IMPL(IDirect3DDevice9, CreateDepthStencilSurface, 9),
    METHOD_TODO(IDirect3DDevice9, UpdateSurface, 5), METHOD_TODO(IDirect3DDevice9, UpdateTexture, 3),
    IMPL(IDirect3DDevice9, GetRenderTargetData, 3), METHOD_TODO(IDirect3DDevice9, GetFrontBufferData, 3),
    IMPL(IDirect3DDevice9, StretchRect, 6), IMPL(IDirect3DDevice9, ColorFill, 4),
    IMPL(IDirect3DDevice9, CreateOffscreenPlainSurface, 7),
    IMPL(IDirect3DDevice9, SetRenderTarget, 3), IMPL(IDirect3DDevice9, GetRenderTarget, 3),
    IMPL(IDirect3DDevice9, SetDepthStencilSurface, 2),
    IMPL(IDirect3DDevice9, GetDepthStencilSurface, 2), IMPL(IDirect3DDevice9, BeginScene, 1),
    IMPL(IDirect3DDevice9, EndScene, 1), IMPL(IDirect3DDevice9, Clear, 7),
    IMPL(IDirect3DDevice9, SetTransform, 3), IMPL(IDirect3DDevice9, GetTransform, 3),
    IMPL(IDirect3DDevice9, MultiplyTransform, 3), IMPL(IDirect3DDevice9, SetViewport, 2),
    IMPL(IDirect3DDevice9, GetViewport, 2), IMPL(IDirect3DDevice9, SetMaterial, 2),
    IMPL(IDirect3DDevice9, GetMaterial, 2), IMPL(IDirect3DDevice9, SetLight, 3),
    IMPL(IDirect3DDevice9, GetLight, 3), IMPL(IDirect3DDevice9, LightEnable, 3),
    IMPL(IDirect3DDevice9, GetLightEnable, 3), IMPL(IDirect3DDevice9, SetClipPlane, 3),
    IMPL(IDirect3DDevice9, GetClipPlane, 3), IMPL(IDirect3DDevice9, SetRenderState, 3),
    IMPL(IDirect3DDevice9, GetRenderState, 3), METHOD_TODO(IDirect3DDevice9, CreateStateBlock, 3),
    METHOD_TODO(IDirect3DDevice9, BeginStateBlock, 1), METHOD_TODO(IDirect3DDevice9, EndStateBlock, 2),
    IMPL(IDirect3DDevice9, SetClipStatus, 2), IMPL(IDirect3DDevice9, GetClipStatus, 2),
    IMPL(IDirect3DDevice9, GetTexture, 3), IMPL(IDirect3DDevice9, SetTexture, 3),
    IMPL(IDirect3DDevice9, GetTextureStageState, 4), IMPL(IDirect3DDevice9, SetTextureStageState, 4),
    IMPL(IDirect3DDevice9, GetSamplerState, 4), IMPL(IDirect3DDevice9, SetSamplerState, 4),
    IMPL(IDirect3DDevice9, ValidateDevice, 2), METHOD_TODO(IDirect3DDevice9, SetPaletteEntries, 3),
    METHOD_TODO(IDirect3DDevice9, GetPaletteEntries, 3),
    METHOD_TODO(IDirect3DDevice9, SetCurrentTexturePalette, 2),
    METHOD_TODO(IDirect3DDevice9, GetCurrentTexturePalette, 2), IMPL(IDirect3DDevice9, SetScissorRect, 2),
    IMPL(IDirect3DDevice9, GetScissorRect, 2), IMPL(IDirect3DDevice9, SetSoftwareVertexProcessing, 2),
    IMPL(IDirect3DDevice9, GetSoftwareVertexProcessing, 1), IMPL(IDirect3DDevice9, SetNPatchMode, 2),
    METHOD_TODO(IDirect3DDevice9, GetNPatchMode, 1), METHOD_TODO(IDirect3DDevice9, DrawPrimitive, 4),
    METHOD_TODO(IDirect3DDevice9, DrawIndexedPrimitive, 7), METHOD_TODO(IDirect3DDevice9, DrawPrimitiveUP, 5),
    IMPL(IDirect3DDevice9, DrawIndexedPrimitiveUP, 9), METHOD_TODO(IDirect3DDevice9, ProcessVertices, 7),
    METHOD_TODO(IDirect3DDevice9, CreateVertexDeclaration, 3),
    METHOD_TODO(IDirect3DDevice9, SetVertexDeclaration, 2),
    METHOD_TODO(IDirect3DDevice9, GetVertexDeclaration, 2), IMPL(IDirect3DDevice9, SetFVF, 2),
    IMPL(IDirect3DDevice9, GetFVF, 2), METHOD_TODO(IDirect3DDevice9, CreateVertexShader, 3),
    IMPL(IDirect3DDevice9, SetVertexShader, 2), IMPL(IDirect3DDevice9, GetVertexShader, 2),
    IMPL(IDirect3DDevice9, SetVertexShaderConstantF, 4), IMPL(IDirect3DDevice9, GetVertexShaderConstantF, 4),
    IMPL(IDirect3DDevice9, SetVertexShaderConstantI, 4), IMPL(IDirect3DDevice9, GetVertexShaderConstantI, 4),
    IMPL(IDirect3DDevice9, SetVertexShaderConstantB, 4), IMPL(IDirect3DDevice9, GetVertexShaderConstantB, 4),
    METHOD_TODO(IDirect3DDevice9, SetStreamSource, 5), METHOD_TODO(IDirect3DDevice9, GetStreamSource, 5),
    IMPL(IDirect3DDevice9, SetStreamSourceFreq, 3), IMPL(IDirect3DDevice9, GetStreamSourceFreq, 3),
    METHOD_TODO(IDirect3DDevice9, SetIndices, 2), METHOD_TODO(IDirect3DDevice9, GetIndices, 2),
    METHOD_TODO(IDirect3DDevice9, CreatePixelShader, 3), IMPL(IDirect3DDevice9, SetPixelShader, 2),
    IMPL(IDirect3DDevice9, GetPixelShader, 2), IMPL(IDirect3DDevice9, SetPixelShaderConstantF, 4),
    IMPL(IDirect3DDevice9, GetPixelShaderConstantF, 4), IMPL(IDirect3DDevice9, SetPixelShaderConstantI, 4),
    IMPL(IDirect3DDevice9, GetPixelShaderConstantI, 4), IMPL(IDirect3DDevice9, SetPixelShaderConstantB, 4),
    IMPL(IDirect3DDevice9, GetPixelShaderConstantB, 4), METHOD_TODO(IDirect3DDevice9, DrawRectPatch, 4),
    METHOD_TODO(IDirect3DDevice9, DrawTriPatch, 4), METHOD_TODO(IDirect3DDevice9, DeletePatch, 2),
    METHOD_TODO(IDirect3DDevice9, CreateQuery, 3),
};
const int d3d9_device_vt_n = sizeof(d3d9_device_vt) / sizeof(d3d9_device_vt[0]);

const hle_entry d3d9_vb_vt[] = {   // vtable: IDirect3DVertexBuffer9
    METHOD_TODO(IDirect3DVertexBuffer9, QueryInterface, 3), METHOD_TODO(IDirect3DVertexBuffer9, AddRef, 1),
    METHOD_TODO(IDirect3DVertexBuffer9, Release, 1), METHOD_TODO(IDirect3DVertexBuffer9, GetDevice, 2),
    METHOD_TODO(IDirect3DVertexBuffer9, SetPrivateData, 5),
    METHOD_TODO(IDirect3DVertexBuffer9, GetPrivateData, 4),
    METHOD_TODO(IDirect3DVertexBuffer9, FreePrivateData, 2),
    METHOD_TODO(IDirect3DVertexBuffer9, SetPriority, 2), METHOD_TODO(IDirect3DVertexBuffer9, GetPriority, 1),
    METHOD_TODO(IDirect3DVertexBuffer9, PreLoad, 1), METHOD_TODO(IDirect3DVertexBuffer9, GetType, 1),
    METHOD_TODO(IDirect3DVertexBuffer9, Lock, 5), METHOD_TODO(IDirect3DVertexBuffer9, Unlock, 1),
    METHOD_TODO(IDirect3DVertexBuffer9, GetDesc, 2),
};
const int d3d9_vb_vt_n = sizeof(d3d9_vb_vt) / sizeof(d3d9_vb_vt[0]);

const hle_entry d3d9_ib_vt[] = {   // vtable: IDirect3DIndexBuffer9
    METHOD_TODO(IDirect3DIndexBuffer9, QueryInterface, 3), METHOD_TODO(IDirect3DIndexBuffer9, AddRef, 1),
    METHOD_TODO(IDirect3DIndexBuffer9, Release, 1), METHOD_TODO(IDirect3DIndexBuffer9, GetDevice, 2),
    METHOD_TODO(IDirect3DIndexBuffer9, SetPrivateData, 5),
    METHOD_TODO(IDirect3DIndexBuffer9, GetPrivateData, 4),
    METHOD_TODO(IDirect3DIndexBuffer9, FreePrivateData, 2), METHOD_TODO(IDirect3DIndexBuffer9, SetPriority, 2),
    METHOD_TODO(IDirect3DIndexBuffer9, GetPriority, 1), METHOD_TODO(IDirect3DIndexBuffer9, PreLoad, 1),
    METHOD_TODO(IDirect3DIndexBuffer9, GetType, 1), METHOD_TODO(IDirect3DIndexBuffer9, Lock, 5),
    METHOD_TODO(IDirect3DIndexBuffer9, Unlock, 1), METHOD_TODO(IDirect3DIndexBuffer9, GetDesc, 2),
};
const int d3d9_ib_vt_n = sizeof(d3d9_ib_vt) / sizeof(d3d9_ib_vt[0]);

const hle_entry d3d9_vdecl_vt[] = {   // vtable: IDirect3DVertexDeclaration9
    METHOD_TODO(IDirect3DVertexDeclaration9, QueryInterface, 3),
    METHOD_TODO(IDirect3DVertexDeclaration9, AddRef, 1), METHOD_TODO(IDirect3DVertexDeclaration9, Release, 1),
    METHOD_TODO(IDirect3DVertexDeclaration9, GetDevice, 2),
    METHOD_TODO(IDirect3DVertexDeclaration9, GetDeclaration, 3),
};
const int d3d9_vdecl_vt_n = sizeof(d3d9_vdecl_vt) / sizeof(d3d9_vdecl_vt[0]);

const hle_entry d3d9_vs_vt[] = {   // vtable: IDirect3DVertexShader9
    METHOD_TODO(IDirect3DVertexShader9, QueryInterface, 3), METHOD_TODO(IDirect3DVertexShader9, AddRef, 1),
    METHOD_TODO(IDirect3DVertexShader9, Release, 1), METHOD_TODO(IDirect3DVertexShader9, GetDevice, 2),
    METHOD_TODO(IDirect3DVertexShader9, GetFunction, 3),
};
const int d3d9_vs_vt_n = sizeof(d3d9_vs_vt) / sizeof(d3d9_vs_vt[0]);

const hle_entry d3d9_ps_vt[] = {   // vtable: IDirect3DPixelShader9
    METHOD_TODO(IDirect3DPixelShader9, QueryInterface, 3), METHOD_TODO(IDirect3DPixelShader9, AddRef, 1),
    METHOD_TODO(IDirect3DPixelShader9, Release, 1), METHOD_TODO(IDirect3DPixelShader9, GetDevice, 2),
    METHOD_TODO(IDirect3DPixelShader9, GetFunction, 3),
};
const int d3d9_ps_vt_n = sizeof(d3d9_ps_vt) / sizeof(d3d9_ps_vt[0]);

const hle_entry d3d9_swapchain_vt[] = {   // vtable: IDirect3DSwapChain9
    METHOD_TODO(IDirect3DSwapChain9, QueryInterface, 3), METHOD_TODO(IDirect3DSwapChain9, AddRef, 1),
    METHOD_TODO(IDirect3DSwapChain9, Release, 1), METHOD_TODO(IDirect3DSwapChain9, Present, 6),
    METHOD_TODO(IDirect3DSwapChain9, GetFrontBufferData, 2), METHOD_TODO(IDirect3DSwapChain9, GetBackBuffer, 4),
    METHOD_TODO(IDirect3DSwapChain9, GetRasterStatus, 2), METHOD_TODO(IDirect3DSwapChain9, GetDisplayMode, 2),
    METHOD_TODO(IDirect3DSwapChain9, GetDevice, 2), METHOD_TODO(IDirect3DSwapChain9, GetPresentParameters, 2),
};
const int d3d9_swapchain_vt_n = sizeof(d3d9_swapchain_vt) / sizeof(d3d9_swapchain_vt[0]);

const hle_entry d3d9_stateblock_vt[] = {   // vtable: IDirect3DStateBlock9
    METHOD_TODO(IDirect3DStateBlock9, QueryInterface, 3), METHOD_TODO(IDirect3DStateBlock9, AddRef, 1),
    METHOD_TODO(IDirect3DStateBlock9, Release, 1), METHOD_TODO(IDirect3DStateBlock9, GetDevice, 2),
    METHOD_TODO(IDirect3DStateBlock9, Capture, 1), METHOD_TODO(IDirect3DStateBlock9, Apply, 1),
};
const int d3d9_stateblock_vt_n = sizeof(d3d9_stateblock_vt) / sizeof(d3d9_stateblock_vt[0]);

const hle_entry d3d9_query_vt[] = {   // vtable: IDirect3DQuery9
    METHOD_TODO(IDirect3DQuery9, QueryInterface, 3), METHOD_TODO(IDirect3DQuery9, AddRef, 1),
    METHOD_TODO(IDirect3DQuery9, Release, 1), METHOD_TODO(IDirect3DQuery9, GetDevice, 2),
    METHOD_TODO(IDirect3DQuery9, GetType, 1), METHOD_TODO(IDirect3DQuery9, GetDataSize, 1),
    METHOD_TODO(IDirect3DQuery9, Issue, 2), METHOD_TODO(IDirect3DQuery9, GetData, 4),
};
const int d3d9_query_vt_n = sizeof(d3d9_query_vt) / sizeof(d3d9_query_vt[0]);

