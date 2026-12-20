// Direct3D 9 -> OpenGL 3.3 core renderer: shared internals of hle_d3d9.c, hle_d3dx9*.c and gfx_*.c.
//
// CONVENTIONS (read this before touching anything that draws)
//  * The D3D back buffer is an FBO (RGBA8 colour texture + depth/stencil renderbuffer), never the window.
//    Present() blits it to the window with a vertical flip; nothing else ever flips.
//  * Every texture / render target / the back buffer is stored with texture row 0 = D3D top row. From
//    GL's point of view we render upside down. Hence:
//      - uploaded pixel data is used as is, glReadPixels data is D3D row order;
//      - a D3D rect/viewport (x, y, w, h) on the bound render target is glViewport/glScissor(x, y, w, h);
//      - vertex positions are converted in the vertex shader (gfx_vs_common, see gfx_draw.c):
//          clip space from an effect VS:  gl = (c.x + c.w/vpW, -c.y + c.w/vpH, 2c.z - c.w, c.w)
//          D3DFVF_XYZRHW screen pixels:   ndc = ((x,y) + 0.5 - vp.xy) / vp.wh * 2 - 1, z' = 2z - 1, all * 1/rhw
//        (the +0.5 / +c.w/vp terms move D3D9's integer pixel centres onto GL's half-integer ones);
//      - winding: D3D screen y points down, GL window y points up, and both describe the same memory, so a
//        triangle that is clockwise for D3D is counter-clockwise for GL. D3D's front faces are CW, GL's
//        (glFrontFace(GL_CCW), the default) CCW: they coincide, so D3DCULL_CCW = glCullFace(GL_BACK) and
//        D3DCULL_CW = glCullFace(GL_FRONT).
//  * Lockable (non render target) resources keep a guest-memory copy of every level which is the source of
//    truth; it is uploaded after it changes (UnlockRect, D3DX fills/loads). Render targets live on the GPU.
#pragma once
#include "d3d9_state.h"
#include "gl_inc.h"

#define GFX_MAX_TEX     4096
#define GFX_MAX_SURF    4096
#define GFX_MAX_LEVELS  14

// guest object layout of every texture / surface / effect / font: { vtbl, refs, host id }
typedef struct { u32 vtbl, refs, id; } gobj;

typedef struct gfx_tex {
    int used;
    u32 obj;                       // guest IDirect3DTexture9 (0 for internal textures)
    u32 w, h, levels, fmt, usage, pool;
    GLuint gl;
    u32 surf[GFX_MAX_LEVELS];      // guest IDirect3DSurface9 of each level (created on demand, freed with the texture)
    u32 mem[GFX_MAX_LEVELS];       // guest copy of each level (non render targets; created on demand)
    u32 dirty;                     // bit per level: guest copy newer than GL
    u32 locked;                    // bit per level
    u32 serial;                    // creation number (for logs)
} gfx_tex;

enum { SURF_TEXLEVEL = 1, SURF_DEPTH, SURF_PLAIN };
typedef struct gfx_surf {
    int used, kind;
    u32 obj;                       // guest IDirect3DSurface9
    int tex, level;                // SURF_TEXLEVEL
    u32 w, h, fmt, usage, pool;
    GLuint rb;                     // SURF_DEPTH: renderbuffer
    u32 mem;                       // SURF_PLAIN: guest pixels
} gfx_surf;

extern gfx_tex gfx_texs[GFX_MAX_TEX];
extern gfx_surf gfx_surfs[GFX_MAX_SURF];

// ---- formats -----------------------------------------------------------------------------------------
typedef struct { u32 bpp; GLint ifmt; GLenum fmt, type; GLint swz[4]; int compressed; } gfx_fmt;
const gfx_fmt *gfx_format(u32 d3dfmt);          // NULL if unsupported
void gfx_dxt_decode(u32 fmt, const u8 *src, u32 pitch, u32 w, u32 h, u8 *dst, u32 dpitch);
void gfx_dxt_encode(u32 fmt, const u8 *src, u32 spitch, u32 w, u32 h, u8 *dst, u32 pitch);   // w, h multiples of 4
u32 gfx_level_pitch(u32 fmt, u32 w);            // bytes per row (per block row for DXT)
u32 gfx_level_size(u32 fmt, u32 w, u32 h);
static inline u32 gfx_mipdim(u32 d, u32 l) { d >>= l; return d ? d : 1; }
// pixel <-> RGBA float (for D3DX CPU paths)
void gfx_unpack(u32 fmt, const u8 *src, float out[4]);
void gfx_pack(u32 fmt, u8 *dst, const float in[4]);

// ---- resources (gfx_res.c) ---------------------------------------------------------------------------
int  gfx_tex_new(u32 w, u32 h, u32 levels, u32 usage, u32 fmt, u32 pool, int make_guest_obj);   // -> id or -1
u32  gfx_tex_surface(int tex, u32 level);       // guest surface object for (tex, level) (no AddRef)
u8  *gfx_tex_mem(int tex, u32 level);           // guest copy of a level (allocated on demand)
void gfx_tex_upload(int tex, u32 level);        // guest copy -> GL
void gfx_tex_flush(int tex);                    // upload dirty levels
int  gfx_surf_new_depth(u32 w, u32 h, u32 fmt);
int  gfx_surf_new_plain(u32 w, u32 h, u32 fmt, u32 pool);
gfx_surf *gfx_surf_of(u32 guest_surface);       // NULL if not one of ours
gfx_tex *gfx_tex_of(u32 guest_texture);
int  gfx_tex_id(u32 guest_texture);             // -1 for NULL / foreign
u32  gfx_obj_addref(u32 obj);                   // AddRef / Release on textures or surfaces through their vtables' rules
u32  gfx_obj_release(u32 obj);
// CPU pixels of a lockable surface (texture level or plain surface); NULL for render targets / depth
u8  *gfx_surf_mem(gfx_surf *s, u32 *pitch);
void gfx_surf_touched(gfx_surf *s);             // after the CPU pixels changed: mark dirty
// read a render-target surface into rgba8 BGRA rows (D3D row order). Returns 0 if s is not a colour RT.
int  gfx_surf_read_rt(gfx_surf *s, u8 *dst, u32 pitch);
extern int gfx_backbuffer_tex;                  // internal texture id of the back buffer
extern u32 gfx_backbuffer_surf;                 // guest surface object
extern u32 gfx_autodepth_surf;                  // guest surface object (0 if none)

// ---- drawing (gfx_draw.c) ----------------------------------------------------------------------------
void gfx_init(u32 w, u32 h);
void gfx_set_render_target(u32 guest_surface);  // updates FBO attachments (does not touch viewport)
void gfx_set_render_target_n(u32 index, u32 guest_surface);   // MRT (index 1..3 may be 0)
u32 gfx_cur_rt_n(u32 index);
void gfx_set_depth_surface(u32 guest_surface);
void gfx_clear(u32 count, const D3DRECT *rects, u32 flags, u32 color, float z, u32 stencil);
void gfx_draw_indexed_up(u32 prim, u32 minidx, u32 nverts, u32 nprims, const void *idx, int idx32,
                         const void *verts, u32 stride);
void gfx_present(void);
void gfx_tex_deleted(int tex);                  // unbind everywhere
void gfx_stretch(gfx_surf *src, const RECT9 *sr, gfx_surf *dst, const RECT9 *dr, int linear);  // GPU blit RT->RT
GLuint gfx_fbo_for_read(gfx_surf *s);           // temporary read FBO bound to GL_READ_FRAMEBUFFER for an RT surface
u32 gfx_cur_rt(void);                           // guest surface objects currently bound
u32 gfx_cur_ds(void);
// textures bound per stage (guest texture objects; references held like D3D)
extern u32 gfx_stage_tex[16];

// A pixel shader supplied by an active effect pass (hle_d3dx9_fx.c). Vertex processing stays fixed
// function (the game's effects have no vertex shaders): the program is FF-VS(FVF) + this PS.
// The GLSL is the body that follows gfx_glsl_common_fs; inputs are v_diffuse (COLOR0), v_specular
// (COLOR1), v_tex0..v_tex1 (TEXCOORDn); it must end with d3d_alpha_test(c.a); o_color = c;
typedef struct gfx_linked {
    GLuint prog;
    GLint u_vp, u_alpharef, u_alphafunc, u_tfactor;
    GLint loc[32];                                  // per-PS uniform locations, filled by the upload callback (-2 = not looked up)
} gfx_linked;
typedef struct gfx_ps {
    const char *name;
    const char *glsl;
    void (*upload)(gfx_linked *l, void *ctx);       // sets the PS uniforms before a draw
    void *ctx;
    int nout;                                       // colour outputs (o_color, o_color1.. for MRT); 0/1 = one
} gfx_ps;
void gfx_program_warm(const gfx_ps *ps);            // compile the pass's program now (needs a gfx scope)
extern gfx_ps *gfx_cur_ps;                          // NULL = fixed-function pixel pipeline (set by effect passes)
GLuint gfx_compile(const char *name, const char *vs, const char *fs);   // dies on errors
extern const char gfx_glsl_common_vs[];         // position conversion helpers (prepend to every VS)
extern const char gfx_glsl_common_fs[];         // alpha test helper (prepend to every FS)

// ---- locking / GL contexts (gfx_draw.c) ---------------------------------------------------------------
// Every D3D / D3DX entry point that touches gfx state or GL starts with GFX_ENTER("name"): takes the global
// recursive device lock and makes sure the calling thread has its (shared) GL context current.
int  gfx_enter(const char *what);
void gfx_leave(int *scope);
void gfx_idle(u32 ms);   // a thread is about to block for `ms`: give up the GL context if it holds it
#define GFX_ENTER(what) int gfx_scope_ __attribute__((cleanup(gfx_leave), unused)) = gfx_enter(what)
int  gfx_enter_lazy(const char *what);   // lock only on threads other than the presenting one; see gfx_gl
#define GFX_ENTER_LAZY(what) int gfx_scope_ __attribute__((cleanup(gfx_leave), unused)) = gfx_enter_lazy(what)
void gfx_gl_(const char *who);          // inside a lazy scope: make sure this thread has the GL context
#define gfx_gl() gfx_gl_(__func__)
int  gfx_have_gl(void);
void gfx_tex_changed(int id, u32 level);  // level rewritten in guest memory: upload now or at next use
GLuint gfx_tex_gl(int id);               // GL name of a texture, creating the GL object if that was deferred
// Finer timers for the slow-frame report (render thread only, when the call profiler is on):
// 0 texture creation in GL, 1 texture upload, 2 vertex/index upload, 3 the draw call itself, 4 waiting for the gfx lock
extern int hle_prof; extern __thread int hle_prof_render;
extern unsigned long long gfx_sub_ns[5]; extern unsigned gfx_sub_n[5];
unsigned long long gfx_sub_now(void);
#define GFX_SUB_T0() unsigned long long sub_t0_ = (hle_prof && hle_prof_render) ? gfx_sub_now() : 0
#define GFX_SUB_END(k) do { if (sub_t0_) { unsigned long long n_ = gfx_sub_now(); gfx_sub_ns[k] += n_ - sub_t0_; gfx_sub_n[k]++; sub_t0_ = n_; } } while (0)
void gfx_thread_exit(void);               // a guest thread ends: give up the GL context if it holds it
void gfx_units_invalidate(void);          // call after binding or deleting a texture outside the draw path
void gfx_res_drain(void);                // delete GL objects whose release was deferred (needs the context)
void gfx_contexts_create(void *sdl_main_ctx, int swap_interval);   // on the device thread, after its context is current
void gfx_set_swap_interval(int interval);

// ---- frame log / debug -------------------------------------------------------------------------------
extern struct gfx_stats {
    u32 draws, prims, tex_created, rt_switches, clears, fx_begin, locks;
    char fx[256];                                   // techniques used this frame (compact)
} gfx_stats;
void gfx_stats_fx(const char *tech);
void gfx_check_thread(const char *what);
const char *gfx_dump_dir(void);
int  gfx_write_png(const char *path, const u8 *rgba, u32 w, u32 h, u32 pitch);   // rgba8 rows, top first
void gfx_dump_bgra_png(const char *name, const u8 *bgra, u32 w, u32 h, u32 pitch);
