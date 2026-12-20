// Cached IDirect3DDevice9 pipeline state (host side). hle_d3d9.c only stores what the game sets and
// answers the Get* calls from here; the future GL renderer reads it at draw time.
// Values are exactly what the game passed (D3D enums, D3DCOLOR, floats stored as raw bits in the
// u32 state arrays the way D3D does for FOGSTART, POINTSIZE, ...).
#pragma once
#include "d3d9_types.h"

#define D3D_MAX_RS          256   // D3DRENDERSTATETYPE values are < 256 (max D3DRS_BLENDOPALPHA = 209)
#define D3D_MAX_STAGES      8
#define D3D_MAX_TSS         33    // D3DTSS_COLOROP(1) .. D3DTSS_CONSTANT(32)
#define D3D_MAX_SAMPLERS    21    // 0..15 pixel samplers, 16 = D3DDMAPSAMPLER, 17..20 = D3DVERTEXTEXTURESAMPLER0..3
#define D3D_MAX_SAMP        14    // D3DSAMP_ADDRESSU(1) .. D3DSAMP_DMAPOFFSET(13)
#define D3D_MAX_WORLD       256   // D3DTS_WORLDMATRIX(0..255)
#define D3D_MAX_LIGHTS      16    // indices >= this are accepted and ignored (logged)
#define D3D_MAX_CLIPPLANES  6
#define D3D_MAX_STREAMS     16
#define D3D_VS_CONST_F      256
#define D3D_PS_CONST_F      224
#define D3D_CONST_IB        16

struct d3d_state {
    // creation / presentation
    D3DPRESENT_PARAMETERS pp;          // after defaults were filled in (BackBufferWidth etc.)
    D3DDEVICE_CREATION_PARAMETERS creation;
    int created;                       // device exists (GL context made current on the creating thread)
    u32 frame;                         // Present() count
    int in_scene;                      // between BeginScene/EndScene

    u32 rs[D3D_MAX_RS];                                // SetRenderState
    u32 tss[D3D_MAX_STAGES][D3D_MAX_TSS];              // SetTextureStageState
    u32 samp[D3D_MAX_SAMPLERS][D3D_MAX_SAMP];          // SetSamplerState (see d3d_sampler_index)

    D3DMATRIX view, proj, texture[D3D_MAX_STAGES];     // D3DTS_VIEW, D3DTS_PROJECTION, D3DTS_TEXTURE0..7
    D3DMATRIX world[D3D_MAX_WORLD];                    // D3DTS_WORLDMATRIX(n)

    D3DVIEWPORT9 viewport;
    RECT9 scissor;
    D3DMATERIAL9 material;
    D3DLIGHT9 light[D3D_MAX_LIGHTS];
    u8 light_enable[D3D_MAX_LIGHTS];
    float clip_plane[D3D_MAX_CLIPPLANES][4];
    D3DCLIPSTATUS9 clip_status;
    u32 fvf;                           // SetFVF (0 when a vertex declaration was set instead)
    u32 vdecl;                         // guest IDirect3DVertexDeclaration9* (set by SetVertexDeclaration: TODO)
    u32 stream_freq[D3D_MAX_STREAMS];  // SetStreamSourceFreq
    int software_vp;                   // SetSoftwareVertexProcessing
    float npatch_mode;
    D3DGAMMARAMP gamma;

    float vs_const_f[D3D_VS_CONST_F][4];
    i32 vs_const_i[D3D_CONST_IB][4];
    u32 vs_const_b[D3D_CONST_IB];
    float ps_const_f[D3D_PS_CONST_F][4];
    i32 ps_const_i[D3D_CONST_IB][4];
    u32 ps_const_b[D3D_CONST_IB];
};
extern struct d3d_state d3d_state;

// D3D sampler number -> index into samp[] (-1 if invalid)
static inline int d3d_sampler_index(u32 s) {
    if (s < 16) return (int)s;
    if (s >= 256 && s <= 260) return (int)(s - 256 + 16);
    return -1;
}

// Guest vtables of the resource interfaces (all methods METHOD_TODO until the renderer exists).
extern const hle_entry d3d9_texture_vt[], d3d9_surface_vt[], d3d9_vb_vt[], d3d9_ib_vt[], d3d9_vdecl_vt[],
    d3d9_vs_vt[], d3d9_ps_vt[], d3d9_swapchain_vt[], d3d9_stateblock_vt[], d3d9_query_vt[];
extern const int d3d9_texture_vt_n, d3d9_surface_vt_n, d3d9_vb_vt_n, d3d9_ib_vt_n, d3d9_vdecl_vt_n,
    d3d9_vs_vt_n, d3d9_ps_vt_n, d3d9_swapchain_vt_n, d3d9_stateblock_vt_n, d3d9_query_vt_n;
// The guest IDirect3DDevice9 object (0 before CreateDevice).
extern u32 d3d9_device;
