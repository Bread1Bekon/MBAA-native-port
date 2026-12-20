// D3D9 -> GL 3.3 core: render targets, state translation, draws, Present, screenshots, frame log.
// Coordinate / orientation conventions: see gfx.h.
#include "gfx.h"
#include "platform.h"
#include <math.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <stdarg.h>

struct gfx_stats gfx_stats;
gfx_ps *gfx_cur_ps;
u32 gfx_stage_tex[16];

static GLuint vbo, ibo, samplers[16], white_tex;   // white_tex: what a stage without texture samples (D3D: opaque white)
static u32 cur_rt[4], cur_ds;       // guest surface objects (references held); cur_rt[0] is never 0
static int rt_is_x8;
static u32 rt_serial = 1;           // bumped whenever cur_rt / cur_ds change: contexts re-attach lazily

// ---- GL contexts / threads ---------------------------------------------------------------------------
// The game creates the device on its main thread but renders from its "MainLoopThread" (0x438cc0), and
// both may call D3D (D3DCREATE_MULTITHREADED). Every thread that calls D3D gets its own GL context, all
// sharing objects with the device's context (created up front on the device thread, because SDL can only
// share with the context current on the creating thread). FBOs and VAOs are not shared, so each context
// has its own. All D3D entry points run under one recursive mutex (what D3D9 itself does for
// MULTITHREADED devices) via GFX_ENTER. A thread that is not the presenting thread leaves a fence after
// each call, which the next context waits for, so its uploads are visible there.
// One GL context for the whole process, handed from thread to thread. (EGL, which is what the Switch has, does not
// let a second context use the window surface while another thread has it bound, so per-thread shared contexts are
// not portable.) All D3D calls are serialised by gfx_mtx; the thread inside a call owns the context. The thread that
// presents keeps the context between calls and gives it up when another thread is waiting or before it blocks
// (gfx_idle); every other thread releases it at the end of each call.
typedef struct gctx {
    SDL_GLContext sdl;
    int ready;
    GLuint fbo_draw, fbo_read, vao;
    u32 att_serial;
    int ndb;                        // glDrawBuffers count currently set on fbo_draw
} gctx;
static gctx ctx0;
static gctx *C;
static __thread int lock_depth, tl_own;   // tl_own: this thread has the context current
static pthread_mutex_t gfx_mtx;
static pthread_cond_t gfx_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t mtx_once = PTHREAD_ONCE_INIT;
static int have_owner, have_presenter, nwait;
static unsigned n_handoff;
static pthread_t owner, presenter;
static int swap_interval;
static void mtx_init(void) {
    pthread_mutex_init(&gfx_mtx, NULL);
}
static void fbo_attach(void);
static void gs_reset(void);
static void ctx_ready(void) {
    if (C->ready) return;
    glGenFramebuffers(1, &C->fbo_draw);
    glGenFramebuffers(1, &C->fbo_read);
    glGenVertexArrays(1, &C->vao);
    glBindVertexArray(C->vao);
    for (int i = 0; i < 16; i++) glBindSampler(i, samplers[i]);
    glBindFramebuffer(GL_FRAMEBUFFER, C->fbo_draw);
    glFrontFace(GL_CCW);   // D3D front = CW on screen = CCW in our GL window space (see gfx.h)
    C->ready = 1;
}
static int i_present(void);
static void ctx_release(void) {   // gfx_mtx held, context current on this thread
    if (SDL_GL_MakeCurrent(g_window, NULL)) LOG("gfx: releasing the GL context: %s", SDL_GetError());
    have_owner = 0; tl_own = 0;
    pthread_cond_broadcast(&gfx_cv);
}
// A guest thread is ending: it must not take the context with it (the presenting thread keeps it between calls, and
// at shutdown the main thread releases the D3D objects after the render thread has ended).
void gfx_thread_exit(void) {
    if (!C) return;
    pthread_mutex_lock(&gfx_mtx);
    if (tl_own) ctx_release();
    if (i_present()) have_presenter = 0;
    pthread_mutex_unlock(&gfx_mtx);
}
// Called on the device thread with the new context current. The caller must follow with GFX_ENTER so that the
// context is released again when CreateDevice returns.
void gfx_contexts_create(void *main_ctx, int interval) {
    pthread_once(&mtx_once, mtx_init);
    pthread_mutex_lock(&gfx_mtx);
    swap_interval = interval;
    ctx0 = (gctx){.sdl = main_ctx};
    C = &ctx0;
    have_owner = 1; owner = pthread_self(); tl_own = 1;
    pthread_mutex_unlock(&gfx_mtx);
}
static unsigned long tid_of(void) { return (unsigned long)teb(); }
// gfx_mtx held. Takes the context for this thread, waiting for the current owner to give it up.
static struct { const char *what; unsigned n; } ho_tab[64];
static void ho_count(const char *what) {
    for (int i = 0; i < 64; i++) {
        if (ho_tab[i].what == what) { ho_tab[i].n++; return; }
        if (!ho_tab[i].what) { ho_tab[i].what = what; ho_tab[i].n = 1; return; }
    }
}
static void ho_report(void) {
    char line[400] = ""; size_t o = 0;
    for (int i = 0; i < 64 && ho_tab[i].what; i++) {
        if (ho_tab[i].n && o + 48 < sizeof line) o += snprintf(line + o, sizeof line - o, " %s=%u", ho_tab[i].what, ho_tab[i].n);
        ho_tab[i].n = 0;
    }
    LOG("gfx: GL context hand-offs in the last 300 frames: %u%s", n_handoff, line); n_handoff = 0;
}
static void ctx_acquire(const char *what) {
    ho_count(what);
    nwait++;
    while (have_owner) pthread_cond_wait(&gfx_cv, &gfx_mtx);
    nwait--;
    if (SDL_GL_MakeCurrent(g_window, C->sdl)) DIE("gfx: SDL_GL_MakeCurrent (%s): %s", what, SDL_GetError());
    have_owner = 1; owner = pthread_self(); tl_own = 1; n_handoff++;
    pthread_cond_broadcast(&gfx_cv);
    static int nlog;
    if (nlog < 12) { nlog++; LOG("gfx: GL context taken by thread (TEB %lx) for %s", tid_of(), what); }
    ctx_ready();
    if (cur_rt[0] && C->att_serial != rt_serial) { glBindFramebuffer(GL_FRAMEBUFFER, C->fbo_draw); fbo_attach(); }
}
static int i_present(void) { return have_presenter && pthread_equal(presenter, pthread_self()); }
// lazy: a thread other than the presenting one only takes the lock; code that then needs GL calls gfx_gl() first.
// Loading threads mostly touch CPU-side texture data, and every context hand-off is expensive on the console.
static int enter(const char *what, int lazy) {
    pthread_once(&mtx_once, mtx_init);
    if (lock_depth++ == 0) { GFX_SUB_T0(); pthread_mutex_lock(&gfx_mtx); GFX_SUB_END(4); }   // the lock is recursive through lock_depth, so waits release it fully
    if (!C) return 0;
    if (lock_depth == 1 && tl_own && nwait) {               // give way to waiting threads between calls
        ctx_release();
        while (nwait) pthread_cond_wait(&gfx_cv, &gfx_mtx);
    }
    if (!tl_own && (!lazy || !have_presenter || i_present())) ctx_acquire(what);
    else if (tl_own && lock_depth == 1) {
        ctx_ready();
        if (cur_rt[0] && C->att_serial != rt_serial) { glBindFramebuffer(GL_FRAMEBUFFER, C->fbo_draw); fbo_attach(); }
    }
    return 0;
}
int gfx_enter(const char *what) { return enter(what, 0); }
int gfx_enter_lazy(const char *what) { return enter(what, 1); }
int gfx_have_gl(void) { return tl_own; }
void gfx_gl_(const char *who) {
    if (!C || tl_own) return;
    if (!lock_depth) DIE("gfx_gl outside a gfx scope (%s)", who);
    ctx_acquire(who);
}
void gfx_leave(int *unused) {
    (void)unused;
    if (--lock_depth) return;
    if (C && tl_own && (nwait || !i_present())) ctx_release();
    pthread_mutex_unlock(&gfx_mtx);
}
// Called before a thread blocks (Sleep, WaitFor...): the presenting thread must not sit on the context meanwhile.
void gfx_idle(u32 ms) {
    if (!tl_own || lock_depth) return;   // cheap for every thread that does not hold the context
    pthread_mutex_lock(&gfx_mtx);
    if (tl_own && (nwait || ms > 50)) ctx_release();
    pthread_mutex_unlock(&gfx_mtx);
}
void gfx_set_swap_interval(int interval) { swap_interval = interval; SDL_GL_SetSwapInterval(interval); }

// ---- shared GLSL -------------------------------------------------------------------------------------
// Every vertex shader starts with this. u_vp = D3D viewport (X, Y, Width, Height) in render-target pixels.
//  d3d_clip_to_gl: position written by a D3D vertex shader (D3D clip space: y up, z in [0, w], pixel centres
//    on integer coordinates) -> GL clip space for our upside-down render targets (see gfx.h):
//      x' = x + w/vpW   (half-pixel shift)
//      y' = -y + w/vpH  (row 0 = top is GL window y = 0, plus the half-pixel shift)
//      z' = 2z - w
//  d3d_rhw_to_gl: D3DFVF_XYZRHW vertex (screen pixels x, y; depth z in [0,1]; rhw) -> GL clip space. The
//    result is multiplied through by w = 1/rhw so that interpolation is perspective-correct as in D3D.
const char gfx_glsl_common_vs[] =
    "#version 330 core\n"
    "uniform vec4 u_vp;\n"
    "vec4 d3d_clip_to_gl(vec4 c) { return vec4(c.x + c.w / u_vp.z, -c.y + c.w / u_vp.w, 2.0 * c.z - c.w, c.w); }\n"
    "vec4 d3d_rhw_to_gl(vec4 p) {\n"
    "    vec2 ndc = (p.xy + 0.5 - u_vp.xy) / u_vp.zw * 2.0 - 1.0;\n"
    "    float w = p.w > 0.0 ? 1.0 / p.w : 1.0;\n"
    "    return vec4(ndc * w, (2.0 * p.z - 1.0) * w, w);\n"
    "}\n";
// Every fragment shader starts with this: D3D alpha test (core GL has none). u_alphafunc is a D3DCMPFUNC
// (8 = ALWAYS when the test is disabled), u_alpharef = D3DRS_ALPHAREF / 255.
const char gfx_glsl_common_fs[] =
    "#version 330 core\n"
    "uniform int u_alphafunc;\n"
    "uniform float u_alpharef;\n"
    "out vec4 o_color;\n"
    "void d3d_alpha_test(float a) {\n"
    "    a = floor(clamp(a, 0.0, 1.0) * 255.0 + 0.5) / 255.0;\n"
    "    bool pass;\n"
    "    switch (u_alphafunc) {\n"
    "    case 1: pass = false; break;\n"
    "    case 2: pass = a < u_alpharef; break;\n"
    "    case 3: pass = a == u_alpharef; break;\n"
    "    case 4: pass = a <= u_alpharef; break;\n"
    "    case 5: pass = a > u_alpharef; break;\n"
    "    case 6: pass = a != u_alpharef; break;\n"
    "    case 7: pass = a >= u_alpharef; break;\n"
    "    default: pass = true; break;\n"
    "    }\n"
    "    if (!pass) discard;\n"
    "}\n";

static GLuint compile1(const char *name, GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096]; glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "---- %s %s source ----\n%s\n----\n", name, type == GL_VERTEX_SHADER ? "VS" : "FS", src);
        DIE("gfx: GLSL compile of %s failed:\n%s", name, log);
    }
    return s;
}
GLuint gfx_compile(const char *name, const char *vs, const char *fs) {
    GLuint p = glCreateProgram(), v = compile1(name, GL_VERTEX_SHADER, vs), f = compile1(name, GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v); glAttachShader(p, f);
    static const char *attrs[] = {"a_pos", "a_diffuse", "a_specular", "a_tex0", "a_tex1", "a_tex2", "a_tex3",
                                  "a_tex4", "a_tex5", "a_tex6", "a_tex7", "a_normal"};
    for (int i = 0; i < 12; i++) glBindAttribLocation(p, i, attrs[i]);
    glBindFragDataLocation(p, 0, "o_color");
    glBindFragDataLocation(p, 1, "o_color1");
    glBindFragDataLocation(p, 2, "o_color2");
    glBindFragDataLocation(p, 3, "o_color3");
    glLinkProgram(p);
    GLint ok; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[4096]; glGetProgramInfoLog(p, sizeof log, NULL, log); DIE("gfx: GLSL link of %s failed:\n%s", name, log); }
    glDeleteShader(v); glDeleteShader(f);
    return p;
}

void gfx_check_thread(const char *what) { (void)what; }

// ---- init --------------------------------------------------------------------------------------------
void gfx_init(u32 w, u32 h) {
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ibo);
    glGenSamplers(16, samplers);
    glGenTextures(1, &white_tex);
    glBindTexture(GL_TEXTURE_2D, white_tex);
    static const u8 white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    ctx_ready();
    gfx_backbuffer_tex = gfx_tex_new(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, 0);
    gfx_backbuffer_surf = gfx_tex_surface(gfx_backbuffer_tex, 0);
    if (d3d_state.pp.EnableAutoDepthStencil) {
        int ds = gfx_surf_new_depth(w, h, d3d_state.pp.AutoDepthStencilFormat);
        gfx_autodepth_surf = gfx_surfs[ds].obj;
    }
    cur_rt[0] = gfx_backbuffer_surf;
    cur_ds = gfx_autodepth_surf;
    if (cur_ds) gfx_obj_addref(cur_ds);
    glBindFramebuffer(GL_FRAMEBUFFER, C->fbo_draw);
    fbo_attach();
    glClearColor(0, 0, 0, 1); glClearDepth(1); glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    LOG("gfx: back buffer FBO %ux%u, depth %s", w, h, cur_ds ? "yes" : "no");
}

// ---- render targets ----------------------------------------------------------------------------------
static int n_draw_buffers;          // highest bound colour target + 1
static void fbo_attach(void) {   // (draw FBO of the current context is bound)
    n_draw_buffers = 0;
    for (int i = 0; i < 4; i++) {
        gfx_surf *rt = gfx_surf_of(cur_rt[i]);
        if (i == 0 && !rt) DIE("gfx: no render target 0");
        if (rt && (rt->kind != SURF_TEXLEVEL || !(gfx_texs[rt->tex].usage & D3DUSAGE_RENDERTARGET))) DIE("gfx: render target is not an RT texture level");
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, rt ? gfx_tex_gl(rt->tex) : 0, rt ? rt->level : 0);
        if (rt) n_draw_buffers = i + 1;
    }
    gfx_surf *ds = gfx_surf_of(cur_ds);
    glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, ds ? ds->rb : 0);
    GLenum bufs[4] = {GL_COLOR_ATTACHMENT0, GL_NONE, GL_NONE, GL_NONE};
    glDrawBuffers(1, bufs);   // more are enabled per draw for programs with several outputs
    C->ndb = 1;
    GLenum st = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) DIE("gfx: FBO incomplete (%x)", st);
    rt_is_x8 = gfx_surf_of(cur_rt[0])->fmt == D3DFMT_X8R8G8B8;
    C->att_serial = rt_serial;
}
void gfx_set_render_target_n(u32 idx, u32 s) {
    if (idx >= 4 || (idx == 0 && !s)) DIE("gfx: SetRenderTarget(%u, %08x)", idx, s);
    if (s == cur_rt[idx]) return;
    if (s) { gfx_surf_of(s); gfx_obj_addref(s); }
    if (cur_rt[idx]) gfx_obj_release(cur_rt[idx]);
    cur_rt[idx] = s;
    rt_serial++;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, C->fbo_draw);
    fbo_attach();
    gfx_stats.rt_switches++;
}
void gfx_set_render_target(u32 s) { gfx_set_render_target_n(0, s); }
void gfx_set_depth_surface(u32 s) {
    if (s == cur_ds) return;
    if (s) { gfx_surf *d = gfx_surf_of(s); if (d->kind != SURF_DEPTH) DIE("gfx: SetDepthStencilSurface with a non-depth surface"); }
    if (s) gfx_obj_addref(s);
    if (cur_ds) gfx_obj_release(cur_ds);
    cur_ds = s;
    rt_serial++;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, C->fbo_draw);
    fbo_attach();
}
u32 gfx_cur_rt(void) { return cur_rt[0]; }
u32 gfx_cur_rt_n(u32 i) { return i < 4 ? cur_rt[i] : 0; }
u32 gfx_cur_ds(void) { return cur_ds; }

GLuint gfx_fbo_for_read(gfx_surf *s) {
    gfx_gl();
    if (s->kind == SURF_TEXLEVEL) gfx_tex_flush(s->tex);   // uploads may have been deferred
    glBindFramebuffer(GL_READ_FRAMEBUFFER, C->fbo_read);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gfx_tex_gl(s->tex), s->level);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    return C->fbo_read;
}

void gfx_stretch(gfx_surf *src, const RECT9 *sr, gfx_surf *dst, const RECT9 *dr, int linear) {
    gfx_gl();
    // both render target texture levels; rects in D3D coordinates = GL coordinates under our convention
    if (dst->kind != SURF_TEXLEVEL || !(gfx_texs[dst->tex].usage & D3DUSAGE_RENDERTARGET) ||
        src->kind != SURF_TEXLEVEL || !(gfx_texs[src->tex].usage & D3DUSAGE_RENDERTARGET)) DIE("gfx: GPU stretch between non render targets");
    RECT9 s = sr ? *sr : (RECT9){0, 0, (i32)src->w, (i32)src->h}, d = dr ? *dr : (RECT9){0, 0, (i32)dst->w, (i32)dst->h};
    GLuint tmp; glGenFramebuffers(1, &tmp);
    gfx_fbo_for_read(src);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, tmp);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gfx_tex_gl(dst->tex), dst->level);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glBlitFramebuffer(s.left, s.top, s.right, s.bottom, d.left, d.top, d.right, d.bottom, GL_COLOR_BUFFER_BIT, linear ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, C->fbo_draw);
    glDeleteFramebuffers(1, &tmp);
    extern void gfx_state_invalidate(void);
    gfx_state_invalidate();
}

void gfx_tex_deleted(int tex) {
    for (int i = 0; i < 16; i++)
        if (gfx_stage_tex[i] && ((gobj *)G(gfx_stage_tex[i]))->id == (u32)tex) gfx_stage_tex[i] = 0;
}

// ---- GL state cache ----------------------------------------------------------------------------------
static struct {
    int valid;
    int blend, sep; GLenum bsrc, bdst, bop, asrc, adst, aop; u32 bfactor;
    int depth_test; GLboolean depth_write; GLenum zfunc;
    int cull; GLenum cullface;
    int scissor; i32 sc[4];
    GLboolean cmask[4];
    i32 vp[4]; float zr[2];
    u32 samp[16][D3D_MAX_SAMP];
    int samp_valid[16];
} gs;
// What each texture unit has bound, and the vertex layout last set up, so that a draw only touches what changed.
static GLuint unit_tex[16]; static u8 unit_ok[16];
static u32 vl_fvf, vl_stride; static int vl_ok;
void gfx_units_invalidate(void) { memset(unit_ok, 0, sizeof unit_ok); }   // a texture was bound/deleted behind the cache
void gfx_state_invalidate(void) { gs.valid = 0; memset(gs.samp_valid, 0, sizeof gs.samp_valid); gfx_units_invalidate(); vl_ok = 0; }
static void gs_reset(void) { gfx_state_invalidate(); if (C) C->ndb = 1; }

static GLenum blend_factor(u32 b, int *ok) {
    switch (b) {
    case D3DBLEND_ZERO: return GL_ZERO;
    case D3DBLEND_ONE: return GL_ONE;
    case D3DBLEND_SRCCOLOR: return GL_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR: return GL_ONE_MINUS_SRC_COLOR;
    case D3DBLEND_SRCALPHA: return GL_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA: return GL_ONE_MINUS_SRC_ALPHA;
    case D3DBLEND_DESTALPHA: return GL_DST_ALPHA;
    case D3DBLEND_INVDESTALPHA: return GL_ONE_MINUS_DST_ALPHA;
    case D3DBLEND_DESTCOLOR: return GL_DST_COLOR;
    case D3DBLEND_INVDESTCOLOR: return GL_ONE_MINUS_DST_COLOR;
    case D3DBLEND_SRCALPHASAT: return GL_SRC_ALPHA_SATURATE;
    case D3DBLEND_BLENDFACTOR: return GL_CONSTANT_COLOR;
    case D3DBLEND_INVBLENDFACTOR: return GL_ONE_MINUS_CONSTANT_COLOR;
    }
    *ok = 0; return GL_ONE;
}
static GLenum blend_op(u32 o, int *ok) {
    switch (o) {
    case D3DBLENDOP_ADD: return GL_FUNC_ADD;
    case D3DBLENDOP_SUBTRACT: return GL_FUNC_SUBTRACT;
    case D3DBLENDOP_REVSUBTRACT: return GL_FUNC_REVERSE_SUBTRACT;
    case D3DBLENDOP_MIN: return GL_MIN;
    case D3DBLENDOP_MAX: return GL_MAX;
    }
    *ok = 0; return GL_FUNC_ADD;
}
static GLenum cmp_func(u32 c) {
    static const GLenum t[] = {GL_ALWAYS, GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    if (c < 1 || c > 8) DIE("gfx: bad D3DCMPFUNC %u", c);
    return t[c];
}
static void once_log(const char *key, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void once_log(const char *key, const char *fmt, ...) {
    static const char *seen[64]; static int n;
    for (int i = 0; i < n; i++) if (!strcmp(seen[i], key)) return;
    if (n < 64) seen[n++] = key;
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[hle] gfx: "); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    va_end(ap);
}

static void apply_render_state(void) {
    const u32 *rs = d3d_state.rs;
    // blending
    int blend = rs[D3DRS_ALPHABLENDENABLE] != 0, ok = 1;
    u32 sb = rs[D3DRS_SRCBLEND], db = rs[D3DRS_DESTBLEND];
    if (sb == D3DBLEND_BOTHSRCALPHA) { sb = D3DBLEND_SRCALPHA; db = D3DBLEND_INVSRCALPHA; }
    else if (sb == D3DBLEND_BOTHINVSRCALPHA) { sb = D3DBLEND_INVSRCALPHA; db = D3DBLEND_SRCALPHA; }
    GLenum bsrc = blend_factor(sb, &ok), bdst = blend_factor(db, &ok), bop = blend_op(rs[D3DRS_BLENDOP], &ok);
    int sep = rs[D3DRS_SEPARATEALPHABLENDENABLE] != 0;
    GLenum asrc = bsrc, adst = bdst, aop = bop;
    if (sep) { asrc = blend_factor(rs[D3DRS_SRCBLENDALPHA], &ok); adst = blend_factor(rs[D3DRS_DESTBLENDALPHA], &ok); aop = blend_op(rs[D3DRS_BLENDOPALPHA], &ok); }
    if (blend && !ok) DIE("gfx: blend state not implemented: src=%u dst=%u op=%u sep=%d (%u %u %u)", rs[D3DRS_SRCBLEND], rs[D3DRS_DESTBLEND],
                          rs[D3DRS_BLENDOP], sep, rs[D3DRS_SRCBLENDALPHA], rs[D3DRS_DESTBLENDALPHA], rs[D3DRS_BLENDOPALPHA]);
    if (!gs.valid || blend != gs.blend) { if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND); gs.blend = blend; }
    if (blend && (!gs.valid || bsrc != gs.bsrc || bdst != gs.bdst || asrc != gs.asrc || adst != gs.adst)) {
        glBlendFuncSeparate(bsrc, bdst, asrc, adst); gs.bsrc = bsrc; gs.bdst = bdst; gs.asrc = asrc; gs.adst = adst;
    }
    if (blend && (!gs.valid || bop != gs.bop || aop != gs.aop)) { glBlendEquationSeparate(bop, aop); gs.bop = bop; gs.aop = aop; }
    if (blend && (!gs.valid || rs[D3DRS_BLENDFACTOR] != gs.bfactor)) {
        u32 c = rs[D3DRS_BLENDFACTOR];
        glBlendColor(((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, (c >> 24) / 255.0f);
        gs.bfactor = c;
    }
    // depth
    // (ZENABLE off disables depth writes too, in D3D as in GL)
    if (rs[D3DRS_ZENABLE] == D3DZB_USEW) DIE("gfx: D3DZB_USEW not implemented");
    int dt = rs[D3DRS_ZENABLE] != 0 && cur_ds;
    GLboolean dw = dt && rs[D3DRS_ZWRITEENABLE] != 0;
    GLenum zf = cmp_func(rs[D3DRS_ZFUNC]);
    if (!gs.valid || dt != gs.depth_test) { if (dt) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); gs.depth_test = dt; }
    if (!gs.valid || dw != gs.depth_write) { glDepthMask(dw); gs.depth_write = dw; }
    if (dt && (!gs.valid || zf != gs.zfunc)) { glDepthFunc(zf); gs.zfunc = zf; }
    if (rs[D3DRS_STENCILENABLE]) DIE("gfx: stencil test not implemented");
    // cull
    int cull = rs[D3DRS_CULLMODE] != D3DCULL_NONE;
    GLenum cf = rs[D3DRS_CULLMODE] == D3DCULL_CW ? GL_FRONT : GL_BACK;
    if (!gs.valid || cull != gs.cull) { if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE); gs.cull = cull; }
    if (cull && (!gs.valid || cf != gs.cullface)) { glCullFace(cf); gs.cullface = cf; }
    // scissor
    int sc = rs[D3DRS_SCISSORTESTENABLE] != 0;
    if (!gs.valid || sc != gs.scissor) { if (sc) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST); gs.scissor = sc; }
    if (sc) {
        const RECT9 *r = &d3d_state.scissor;
        i32 v[4] = {r->left, r->top, r->right - r->left, r->bottom - r->top};
        if (v[2] < 0) v[2] = 0;
        if (v[3] < 0) v[3] = 0;
        if (!gs.valid || memcmp(v, gs.sc, sizeof v)) { glScissor(v[0], v[1], v[2], v[3]); memcpy(gs.sc, v, sizeof v); }
    }
    // colour mask (X8 targets never get alpha written, so destination alpha reads as 1 like in D3D)
    u32 cw = rs[D3DRS_COLORWRITEENABLE];
    GLboolean m[4] = {(cw & 1) != 0, (cw & 2) != 0, (cw & 4) != 0, (cw & 8) && !rt_is_x8};
    if (!gs.valid || memcmp(m, gs.cmask, sizeof m)) { glColorMask(m[0], m[1], m[2], m[3]); memcpy(gs.cmask, m, sizeof m); }
    // viewport
    const D3DVIEWPORT9 *vp = &d3d_state.viewport;
    i32 v[4] = {(i32)vp->X, (i32)vp->Y, (i32)vp->Width, (i32)vp->Height};
    if (!gs.valid || memcmp(v, gs.vp, sizeof v)) { glViewport(v[0], v[1], v[2], v[3]); memcpy(gs.vp, v, sizeof v); }
    if (!gs.valid || vp->MinZ != gs.zr[0] || vp->MaxZ != gs.zr[1]) { glDepthRange(vp->MinZ, vp->MaxZ); gs.zr[0] = vp->MinZ; gs.zr[1] = vp->MaxZ; }
    if (rs[D3DRS_FILLMODE] != D3DFILL_SOLID) DIE("gfx: fill mode %u not implemented", rs[D3DRS_FILLMODE]);
    if (rs[D3DRS_FOGENABLE]) once_log("fog", "D3DRS_FOGENABLE set (ignored: no fog in the shaders)");
    gs.valid = 1;
}

static GLint addr_mode(u32 a) {
    switch (a) {
    case D3DTADDRESS_WRAP: return GL_REPEAT;
    case D3DTADDRESS_MIRROR: return GL_MIRRORED_REPEAT;
    case D3DTADDRESS_CLAMP: return GL_CLAMP_TO_EDGE;
    case D3DTADDRESS_BORDER: return GL_CLAMP_TO_BORDER;
    }
    DIE("gfx: texture address mode %u not implemented", a);
}
static void apply_sampler(int i) {
    const u32 *s = d3d_state.samp[i];
    if (gs.samp_valid[i] && !memcmp(s, gs.samp[i], sizeof gs.samp[i])) return;
    GLuint so = samplers[i];
    u32 mag = s[D3DSAMP_MAGFILTER], min = s[D3DSAMP_MINFILTER], mip = s[D3DSAMP_MIPFILTER];
    if (mag == D3DTEXF_ANISOTROPIC) mag = D3DTEXF_LINEAR;
    if (min == D3DTEXF_ANISOTROPIC) min = D3DTEXF_LINEAR;
    if (mag > D3DTEXF_LINEAR || min > D3DTEXF_LINEAR || mip > D3DTEXF_LINEAR) DIE("gfx: sampler %d filter %u/%u/%u not implemented", i, mag, min, mip);
    glSamplerParameteri(so, GL_TEXTURE_MAG_FILTER, mag == D3DTEXF_LINEAR ? GL_LINEAR : GL_NEAREST);
    GLint gmin;
    if (min == D3DTEXF_LINEAR) gmin = mip == D3DTEXF_NONE ? GL_LINEAR : mip == D3DTEXF_POINT ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR;
    else gmin = mip == D3DTEXF_NONE ? GL_NEAREST : mip == D3DTEXF_POINT ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_LINEAR;
    glSamplerParameteri(so, GL_TEXTURE_MIN_FILTER, gmin);
    glSamplerParameteri(so, GL_TEXTURE_WRAP_S, addr_mode(s[D3DSAMP_ADDRESSU]));
    glSamplerParameteri(so, GL_TEXTURE_WRAP_T, addr_mode(s[D3DSAMP_ADDRESSV]));
    if (s[D3DSAMP_ADDRESSU] == D3DTADDRESS_BORDER || s[D3DSAMP_ADDRESSV] == D3DTADDRESS_BORDER) {
        u32 c = s[D3DSAMP_BORDERCOLOR];
        float bc[4] = {((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, (c >> 24) / 255.0f};
        glSamplerParameterfv(so, GL_TEXTURE_BORDER_COLOR, bc);
    }
    glSamplerParameterf(so, GL_TEXTURE_MIN_LOD, (float)s[D3DSAMP_MAXMIPLEVEL]);
    glSamplerParameterf(so, GL_TEXTURE_LOD_BIAS, u2f(s[D3DSAMP_MIPMAPLODBIAS]));
    memcpy(gs.samp[i], s, sizeof gs.samp[i]);
    gs.samp_valid[i] = 1;
}

// ---- programs: fixed-function vertex stage (D3DFVF_XYZRHW only) + FF or effect pixel stage -----------
// FF pixel pipeline: stages 0/1 colour/alpha ops (only the ops implemented below; others DIE).
typedef struct { u32 key[8]; const char *glsl; gfx_linked l; } prog_entry;   // glsl: the effect pass's source (shared by every instance of an effect), NULL = fixed function
static prog_entry prog_cache[128]; static int n_prog;

static const char *ff_arg(u32 arg, char *buf, int stage) {
    const char *src;
    switch (arg & D3DTA_SELECTMASK) {
    case D3DTA_DIFFUSE: src = "v_diffuse"; break;
    case D3DTA_CURRENT: src = stage ? "cur" : "v_diffuse"; break;
    case D3DTA_TEXTURE: src = stage ? "t1" : "t0"; break;
    case D3DTA_TFACTOR: src = "u_tfactor"; break;
    case D3DTA_SPECULAR: src = "v_specular"; break;
    default: DIE("gfx: fixed-function texture argument %x not implemented", arg);
    }
    if (arg & D3DTA_ALPHAREPLICATE) sprintf(buf, "vec4(%s.a)", src); else strcpy(buf, src);
    if (arg & D3DTA_COMPLEMENT) { char t[64]; sprintf(t, "(1.0 - %s)", buf); strcpy(buf, t); }
    return buf;
}
static void ff_op(char *out, u32 op, const char *a1, const char *a2, const char *sw, int stage) {
    char tmp[256];
    switch (op) {
    case D3DTOP_SELECTARG1: sprintf(tmp, "%s", a1); break;
    case D3DTOP_SELECTARG2: sprintf(tmp, "%s", a2); break;
    case D3DTOP_MODULATE: sprintf(tmp, "%s * %s", a1, a2); break;
    case D3DTOP_MODULATE2X: sprintf(tmp, "%s * %s * 2.0", a1, a2); break;
    case D3DTOP_MODULATE4X: sprintf(tmp, "%s * %s * 4.0", a1, a2); break;
    case D3DTOP_ADD: sprintf(tmp, "%s + %s", a1, a2); break;
    case D3DTOP_ADDSIGNED: sprintf(tmp, "%s + %s - 0.5", a1, a2); break;
    case D3DTOP_SUBTRACT: sprintf(tmp, "%s - %s", a1, a2); break;
    case D3DTOP_BLENDDIFFUSEALPHA: sprintf(tmp, "mix(%s, %s, v_diffuse.a)", a2, a1); break;
    case D3DTOP_BLENDTEXTUREALPHA: sprintf(tmp, "mix(%s, %s, %s.a)", a2, a1, stage ? "t1" : "t0"); break;
    case D3DTOP_BLENDFACTORALPHA: sprintf(tmp, "mix(%s, %s, u_tfactor.a)", a2, a1); break;
    case D3DTOP_BLENDCURRENTALPHA: sprintf(tmp, "mix(%s, %s, %s.a)", a2, a1, stage ? "cur" : "v_diffuse"); break;
    default: DIE("gfx: fixed-function texture op %u not implemented (stage %d)", op, stage);
    }
    sprintf(out + strlen(out), "    cur.%s = clamp((%s).%s, 0.0, 1.0);\n", sw, tmp, sw);
}
static const char *fvf_vs(u32 fvf, char *vs, size_t n) {
    if ((fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW) DIE("gfx: fixed-function vertex processing of FVF %x (transformed vertices) not implemented", fvf);
    u32 ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    // missing COLOR0 reads as opaque white, missing COLOR1 as 0 (D3D defaults)
    snprintf(vs, n,
             "%s"
             "in vec4 a_pos; in vec4 a_diffuse; in vec4 a_specular; in vec4 a_tex0; in vec4 a_tex1;\n"
             "out vec4 v_diffuse; out vec4 v_specular; out vec4 v_tex0; out vec4 v_tex1;\n"
             "void main() {\n"
             "    gl_Position = d3d_rhw_to_gl(a_pos);\n"
             "    v_diffuse = %s; v_specular = %s; v_tex0 = %s; v_tex1 = %s;\n"
             "}\n",
             gfx_glsl_common_vs, fvf & D3DFVF_DIFFUSE ? "a_diffuse" : "vec4(1.0)", fvf & D3DFVF_SPECULAR ? "a_specular" : "vec4(0.0)",
             ntex > 0 ? "a_tex0" : "vec4(0.0, 0.0, 0.0, 1.0)", ntex > 1 ? "a_tex1" : "vec4(0.0, 0.0, 0.0, 1.0)");
    return vs;
}
static gfx_linked *get_program(u32 fvf, const gfx_ps *ps) {
    const u32 (*t)[D3D_MAX_TSS] = d3d_state.tss;
    u32 key[8] = {fvf, 0, 0, 0, 0, 0, 0, 0};
    int nst = 0;
    if (!ps) {
        while (nst < 2 && t[nst][D3DTSS_COLOROP] != D3DTOP_DISABLE) nst++;
        if (nst == 2 && t[2][D3DTSS_COLOROP] != D3DTOP_DISABLE) DIE("gfx: fixed function with 3+ texture stages not implemented");
        key[1] = (u32)nst; key[2] = d3d_state.rs[D3DRS_SPECULARENABLE] != 0;
        for (int s = 0; s < nst; s++) {
            key[3 + s * 2] = t[s][D3DTSS_COLOROP] | t[s][D3DTSS_COLORARG1] << 8 | t[s][D3DTSS_COLORARG2] << 16 | t[s][D3DTSS_TEXCOORDINDEX] << 24;
            key[4 + s * 2] = t[s][D3DTSS_ALPHAOP] | t[s][D3DTSS_ALPHAARG1] << 8 | t[s][D3DTSS_ALPHAARG2] << 16;
            if (t[s][D3DTSS_TEXTURETRANSFORMFLAGS] != D3DTTFF_DISABLE) DIE("gfx: texture transform flags not implemented");
            if (t[s][D3DTSS_RESULTARG] != D3DTA_CURRENT) DIE("gfx: D3DTSS_RESULTARG not implemented");
        }
    }
    const char *glsl = ps ? ps->glsl : NULL;
    for (int i = 0; i < n_prog; i++) if (prog_cache[i].glsl == glsl && !memcmp(prog_cache[i].key, key, sizeof key)) return &prog_cache[i].l;
    if (n_prog == 128) DIE("gfx: too many programs");
    static char vs[4096], fs[16384];
    fvf_vs(fvf, vs, sizeof vs);
    u32 ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    char *name = malloc(96);
    snprintf(fs, sizeof fs, "%s" "in vec4 v_diffuse; in vec4 v_specular; in vec4 v_tex0; in vec4 v_tex1;\n", gfx_glsl_common_fs);
    if (ps) {
        strcat(fs, ps->glsl);
        snprintf(name, 96, "%s/fvf%x", ps->name, fvf);
    } else {
        strcat(fs, "uniform sampler2D u_s0, u_s1; uniform vec4 u_tfactor;\nvoid main() {\n    vec4 cur = v_diffuse;\n");
        for (int s = 0; s < nst; s++) {
            u32 tci = t[s][D3DTSS_TEXCOORDINDEX];
            if (tci > 1 || tci >= ntex) DIE("gfx: fixed-function stage %d uses texcoord %u (FVF %x)", s, tci, fvf);
            sprintf(fs + strlen(fs), "    vec4 t%d = texture(u_s%d, v_tex%u.xy);\n", s, s, tci);
            char a1[64], a2[64];
            ff_op(fs, t[s][D3DTSS_COLOROP], ff_arg(t[s][D3DTSS_COLORARG1], a1, s), ff_arg(t[s][D3DTSS_COLORARG2], a2, s), "rgb", s);
            if (t[s][D3DTSS_ALPHAOP] != D3DTOP_DISABLE)
                ff_op(fs, t[s][D3DTSS_ALPHAOP], ff_arg(t[s][D3DTSS_ALPHAARG1], a1, s), ff_arg(t[s][D3DTSS_ALPHAARG2], a2, s), "a", s);
        }
        if (key[2]) strcat(fs, "    cur.rgb = clamp(cur.rgb + v_specular.rgb, 0.0, 1.0);\n");
        strcat(fs, "    d3d_alpha_test(cur.a);\n    o_color = cur;\n}\n");
        snprintf(name, 96, "ff[fvf%x st%d %x/%x %x/%x]", fvf, nst, key[3], key[4], key[5], key[6]);
    }
    prog_entry *e = &prog_cache[n_prog++];
    memcpy(e->key, key, sizeof key);
    e->glsl = glsl;
    LOG("gfx: new program %s", name);
    gfx_linked *l = &e->l;
    l->prog = gfx_compile(name, vs, fs);
    glUseProgram(l->prog);
    GLint s0 = glGetUniformLocation(l->prog, "u_s0"), s1 = glGetUniformLocation(l->prog, "u_s1");
    if (s0 >= 0) glUniform1i(s0, 0);
    if (s1 >= 0) glUniform1i(s1, 1);
    l->u_vp = glGetUniformLocation(l->prog, "u_vp");
    l->u_alpharef = glGetUniformLocation(l->prog, "u_alpharef");
    l->u_alphafunc = glGetUniformLocation(l->prog, "u_alphafunc");
    l->u_tfactor = glGetUniformLocation(l->prog, "u_tfactor");
    for (int i = 0; i < 32; i++) l->loc[i] = -2;
    return l;
}

// ---- draws -------------------------------------------------------------------------------------------
static void bind_vertex_layout(u32 fvf, u32 stride, uintptr_t base) {
    u32 off = 0;
    for (int i = 0; i < 12; i++) glDisableVertexAttribArray(i);
    switch (fvf & D3DFVF_POSITION_MASK) {
    case D3DFVF_XYZRHW: glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, (void *)(base + off)); off += 16; break;
    case D3DFVF_XYZ: glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void *)(base + off)); off += 12; break;
    default: DIE("gfx: FVF position type %x not implemented", fvf & D3DFVF_POSITION_MASK);
    }
    glEnableVertexAttribArray(0);
    if (fvf & D3DFVF_NORMAL) { glVertexAttribPointer(11, 3, GL_FLOAT, GL_FALSE, stride, (void *)(base + off)); glEnableVertexAttribArray(11); off += 12; }
    if (fvf & D3DFVF_PSIZE) DIE("gfx: FVF PSIZE not implemented");
    if (fvf & D3DFVF_DIFFUSE) { glVertexAttribPointer(1, GL_BGRA, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void *)(base + off)); glEnableVertexAttribArray(1); off += 4; }
    else glVertexAttrib4f(1, 1, 1, 1, 1);
    if (fvf & D3DFVF_SPECULAR) { glVertexAttribPointer(2, GL_BGRA, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void *)(base + off)); glEnableVertexAttribArray(2); off += 4; }
    else glVertexAttrib4f(2, 0, 0, 0, 0);
    u32 ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (u32 i = 0; i < ntex; i++) {
        u32 fmt = (fvf >> (16 + i * 2)) & 3;   // D3DFVF_TEXTUREFORMAT2 = 0, 3 = 1, 4 = 2, 1 = 3
        int n = fmt == 0 ? 2 : fmt == 1 ? 3 : fmt == 2 ? 4 : 1;
        glVertexAttribPointer(3 + i, n, GL_FLOAT, GL_FALSE, stride, (void *)(base + off));
        glEnableVertexAttribArray(3 + i);
        off += n * 4;
    }
    if (off > stride) DIE("gfx: FVF %x needs %u bytes, stride is %u", fvf, off, stride);
}

// Compile an effect pass's program before it is first drawn with (the game's effect draws all use one vertex format):
// compiling at first use cost 40-70 ms on the console, in the middle of a match.
void gfx_program_warm(const gfx_ps *ps) {
    if (!C || !ps || !ps->glsl) return;
    gfx_gl();
    get_program(0x1c4, ps);
    gs.valid = 0;
}

void gfx_draw_indexed_up(u32 prim, u32 minidx, u32 nverts, u32 nprims, const void *idx, int idx32, const void *verts, u32 stride) {
    gfx_check_thread("DrawIndexedPrimitiveUP");
    GLenum mode; u32 nidx;
    switch (prim) {
    case D3DPT_TRIANGLELIST: mode = GL_TRIANGLES; nidx = nprims * 3; break;
    case D3DPT_LINELIST: mode = GL_LINES; nidx = nprims * 2; break;
    case D3DPT_TRIANGLESTRIP: mode = GL_TRIANGLE_STRIP; nidx = nprims + 2; break;
    case D3DPT_TRIANGLEFAN: mode = GL_TRIANGLE_FAN; nidx = nprims + 2; break;
    case D3DPT_LINESTRIP: mode = GL_LINE_STRIP; nidx = nprims + 1; break;
    case D3DPT_POINTLIST: mode = GL_POINTS; nidx = nprims; break;
    default: DIE("gfx: primitive type %u", prim);
    }
    if (!nprims) return;
    u32 fvf = d3d_state.fvf;
    if (!fvf) DIE("gfx: draw without FVF (vertex declarations not implemented)");
    gfx_linked *p = get_program(fvf, gfx_cur_ps);
    apply_render_state();
    int ndb = gfx_cur_ps && gfx_cur_ps->nout > 1 ? gfx_cur_ps->nout : 1;
    if (ndb > n_draw_buffers) ndb = n_draw_buffers;
    if (ndb != C->ndb) {
        static const GLenum bufs[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
        glDrawBuffers(ndb, bufs);
        C->ndb = ndb;
    }
    if (n_draw_buffers > ndb) once_log("mrt-unwritten", "render targets 1..%d bound but the program writes %d output(s)", n_draw_buffers - 1, ndb);
    // textures: only the stages in use, and only binds that change
    int nsamp = 2, active = 0;   // GL_TEXTURE0 is the active unit between draws
    for (int i = 2; i < 16; i++) if (gfx_stage_tex[i]) nsamp = i + 1;
    for (int i = 0; i < nsamp; i++) {
        u32 tg = gfx_stage_tex[i];
        GLuint want;
        if (!tg) want = i < 2 ? white_tex : 0;
        else {
            int id = ((gobj *)G(tg))->id;
            if (gfx_texs[id].dirty || !gfx_texs[id].gl) {   // deferred creation / upload: binds on the active unit
                if (active != i) { glActiveTexture(GL_TEXTURE0 + i); active = i; }
                gfx_tex_flush(id);
                (void)gfx_tex_gl(id);
            }
            if (gfx_surf_of(cur_rt[0])->tex == id) once_log("feedback", "texture #%u sampled while it is the render target", gfx_texs[id].serial);
            want = gfx_texs[id].gl;
        }
        if (!unit_ok[i] || unit_tex[i] != want) {
            if (active != i) { glActiveTexture(GL_TEXTURE0 + i); active = i; }
            glBindTexture(GL_TEXTURE_2D, want);
            unit_tex[i] = want; unit_ok[i] = 1;
        }
        if (tg) apply_sampler(i);
    }
    if (active) glActiveTexture(GL_TEXTURE0);
    glUseProgram(p->prog);
    const D3DVIEWPORT9 *vp = &d3d_state.viewport;
    glUniform4f(p->u_vp, (float)vp->X, (float)vp->Y, (float)vp->Width, (float)vp->Height);
    glUniform1i(p->u_alphafunc, d3d_state.rs[D3DRS_ALPHATESTENABLE] ? (int)d3d_state.rs[D3DRS_ALPHAFUNC] : D3DCMP_ALWAYS);
    glUniform1f(p->u_alpharef, (d3d_state.rs[D3DRS_ALPHAREF] & 255) / 255.0f);
    if (gfx_cur_ps) gfx_cur_ps->upload(p, gfx_cur_ps->ctx);
    if (p->u_tfactor >= 0) {
        u32 c = d3d_state.rs[D3DRS_TEXTUREFACTOR];
        glUniform4f(p->u_tfactor, ((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, (c >> 24) / 255.0f);
    }
    // vertices [0, minidx + nverts) so that indices need no rebasing
    u32 vbytes = (minidx + nverts) * stride;
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    GFX_SUB_T0();
    if (!minidx) glBufferData(GL_ARRAY_BUFFER, vbytes, verts, GL_STREAM_DRAW);
    else {
        glBufferData(GL_ARRAY_BUFFER, vbytes, NULL, GL_STREAM_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER, minidx * stride, nverts * stride, (const u8 *)verts + minidx * stride);
    }
    if (!vl_ok || vl_fvf != fvf || vl_stride != stride) { bind_vertex_layout(fvf, stride, 0); vl_fvf = fvf; vl_stride = stride; vl_ok = 1; }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, nidx * (idx32 ? 4 : 2), idx, GL_STREAM_DRAW);
    GFX_SUB_END(2);
    glDrawElements(mode, nidx, idx32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, 0);
    GFX_SUB_END(3);
    gfx_stats.draws++;
    gfx_stats.prims += nprims;
    static int dl = -2;
    if (dl == -2) dl = getenv("MBAA_DRAWLOG") ? atoi(getenv("MBAA_DRAWLOG")) : -1;
    if (dl >= 0 && d3d_state.frame + 1 == (u32)dl) {   // MBAA_DRAWLOG=<frame>: one line per draw of that frame
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (u32 i = minidx; i < minidx + nverts; i++) {
            const float *v = (const float *)((const u8 *)verts + i * stride);
            x0 = fminf(x0, v[0]); x1 = fmaxf(x1, v[0]); y0 = fminf(y0, v[1]); y1 = fmaxf(y1, v[1]);
        }
        u32 tg = gfx_stage_tex[0]; gfx_tex *t = tg ? &gfx_texs[((gobj *)G(tg))->id] : NULL;
        const u32 *rs = d3d_state.rs;
        LOG("draw: prim=%u n=%u fvf=%x stride=%u bbox=(%.1f,%.1f)-(%.1f,%.1f) tex=#%u(%ux%u f%u) rt=%ux%u ps=%s blend=%u %u/%u op%u atest=%u %u/%u z=%u/%u cull=%u col0=%08x",
            prim, nprims, fvf, stride, x0, y0, x1, y1, t ? t->serial : 0, t ? t->w : 0, t ? t->h : 0, t ? t->fmt : 0,
            gfx_surf_of(cur_rt[0])->w, gfx_surf_of(cur_rt[0])->h, gfx_cur_ps ? gfx_cur_ps->name : "ff", rs[D3DRS_ALPHABLENDENABLE],
            rs[D3DRS_SRCBLEND], rs[D3DRS_DESTBLEND], rs[D3DRS_BLENDOP], rs[D3DRS_ALPHATESTENABLE], rs[D3DRS_ALPHAFUNC], rs[D3DRS_ALPHAREF],
            rs[D3DRS_ZENABLE], rs[D3DRS_ZWRITEENABLE], rs[D3DRS_CULLMODE], (fvf & D3DFVF_DIFFUSE) ? *(const u32 *)((const u8 *)verts + minidx * stride + 16) : 0);
    }
}

// ---- Clear -------------------------------------------------------------------------------------------
// Clears the viewport area (optionally limited to rects) of the current render target. D3D9 clears ignore
// the scissor rect and the colour write mask.
void gfx_clear(u32 count, const D3DRECT *r, u32 flags, u32 color, float z, u32 stencil) {
    gfx_check_thread("Clear");
    GLbitfield mask = 0;
    if (flags & D3DCLEAR_TARGET) mask |= GL_COLOR_BUFFER_BIT;
    if ((flags & D3DCLEAR_ZBUFFER) && cur_ds) mask |= GL_DEPTH_BUFFER_BIT;
    if ((flags & D3DCLEAR_STENCIL) && cur_ds) mask |= GL_STENCIL_BUFFER_BIT;
    if (!mask) return;
    glClearColor(((color >> 16) & 0xff) / 255.0f, ((color >> 8) & 0xff) / 255.0f, (color & 0xff) / 255.0f, rt_is_x8 ? 1.0f : (color >> 24) / 255.0f);
    glClearDepth(z);
    glClearStencil((GLint)stencil);
    glColorMask(1, 1, 1, 1); glDepthMask(1); glStencilMask(0xffffffff);
    const D3DVIEWPORT9 *vp = &d3d_state.viewport;
    i32 vx1 = vp->X, vy1 = vp->Y, vx2 = vp->X + vp->Width, vy2 = vp->Y + vp->Height;
    glEnable(GL_SCISSOR_TEST);
    for (u32 i = 0; i < (r ? count : 1); i++) {
        i32 x1 = vx1, y1 = vy1, x2 = vx2, y2 = vy2;
        if (r) {
            if (r[i].x1 > x1) x1 = r[i].x1;
            if (r[i].y1 > y1) y1 = r[i].y1;
            if (r[i].x2 < x2) x2 = r[i].x2;
            if (r[i].y2 < y2) y2 = r[i].y2;
        }
        if (x2 <= x1 || y2 <= y1) continue;
        glScissor(x1, y1, x2 - x1, y2 - y1);   // D3D rect = GL rect under our convention
        glClear(mask);
    }
    gfx_state_invalidate();
    gfx_stats.clears++;
}

// ---- PNG writer (stored deflate blocks) --------------------------------------------------------------
static u32 crc_tab[256];
static u32 crc32_upd(u32 c, const u8 *p, size_t n) {
    if (!crc_tab[1]) for (u32 i = 0; i < 256; i++) { u32 x = i; for (int k = 0; k < 8; k++) x = x & 1 ? 0xedb88320u ^ (x >> 1) : x >> 1; crc_tab[i] = x; }
    c = ~c;
    while (n--) c = crc_tab[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}
static void be32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *type, const u8 *data, u32 n) {
    u8 h[8]; be32(h, n); memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f); if (n) fwrite(data, 1, n, f);
    u32 c = crc32_upd(0, (const u8 *)type, 4); c = crc32_upd(c, data, n);
    u8 t[4]; be32(t, c); fwrite(t, 1, 4, f);
}
int gfx_write_png(const char *path, const u8 *rgba, u32 w, u32 h, u32 pitch) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    u8 ihdr[13]; be32(ihdr, w); be32(ihdr + 4, h); ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    size_t raw_n = (size_t)(w * 4 + 1) * h;
    u8 *raw = malloc(raw_n);
    for (u32 y = 0; y < h; y++) { raw[y * (w * 4 + 1)] = 0; memcpy(raw + y * (w * 4 + 1) + 1, rgba + (size_t)y * pitch, w * 4); }
    size_t nblk = (raw_n + 65534) / 65535, z_n = 2 + raw_n + nblk * 5 + 4;
    u8 *z = malloc(z_n), *o = z;
    *o++ = 0x78; *o++ = 0x01;
    u32 s1 = 1, s2 = 0;
    for (size_t i = 0; i < raw_n; i++) { s1 = (s1 + raw[i]) % 65521; s2 = (s2 + s1) % 65521; }
    for (size_t off = 0; off < raw_n || off == 0; ) {
        size_t n = raw_n - off > 65535 ? 65535 : raw_n - off;
        *o++ = off + n >= raw_n ? 1 : 0;
        *o++ = n & 255; *o++ = n >> 8; *o++ = ~n & 255; *o++ = (~n >> 8) & 255;
        memcpy(o, raw + off, n); o += n; off += n;
        if (!n) break;
    }
    be32(o, s2 << 16 | s1); o += 4;
    chunk(f, "IDAT", z, (u32)(o - z));
    chunk(f, "IEND", NULL, 0);
    free(raw); free(z);
    fclose(f);
    return 1;
}
const char *gfx_dump_dir(void) {
    // screenshots, MBAA_DUMP_TEX images and unknown effect sources go to $MBAA_DUMP_DIR (default $TMPDIR or /tmp)
    const char *d = getenv("MBAA_DUMP_DIR");
    if (!d) d = getenv("TMPDIR");
    return d ? d : "/tmp";
}
void gfx_dump_bgra_png(const char *name, const u8 *bgra, u32 w, u32 h, u32 pitch) {
    u8 *rgba = malloc((size_t)w * h * 4);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            const u8 *s = bgra + (size_t)y * pitch + x * 4; u8 *d = rgba + ((size_t)y * w + x) * 4;
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
        }
    char path[512]; snprintf(path, sizeof path, "%s/%s", gfx_dump_dir(), name);
    if (!gfx_write_png(path, rgba, w, h, w * 4)) LOG("gfx: cannot write %s", path);
    free(rgba);
}

// ---- Present -----------------------------------------------------------------------------------------
static int shot_wanted(u32 frame) {
    static int init; static u32 list[256]; static int n; static u32 every;
    if (!init) {
        init = 1;
        const char *s = getenv("MBAA_SHOT_FRAMES");
        while (s && *s && n < 256) { list[n++] = (u32)strtoul(s, (char **)&s, 10); while (*s == ',' || *s == ' ') s++; }
        if (getenv("MBAA_SHOT_EVERY")) every = (u32)atoi(getenv("MBAA_SHOT_EVERY"));
    }
    for (int i = 0; i < n; i++) if (list[i] == frame) return 1;
    return every && frame % every == 0;
}
static void screenshot(u32 frame) {
    gfx_surf *bb = gfx_surf_of(gfx_backbuffer_surf);
    u32 w = bb->w, h = bb->h;
    u8 *px = malloc((size_t)w * h * 4);
    GLint prev; glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev);
    gfx_fbo_for_read(bb);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);   // row 0 = D3D top row (no flip needed)
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prev);
    for (size_t i = 0; i < (size_t)w * h; i++) px[i * 4 + 3] = 255;
    char path[512]; snprintf(path, sizeof path, "%s/shot_%05u.png", gfx_dump_dir(), frame);
    if (gfx_write_png(path, px, w, h, w * 4)) LOG("gfx: screenshot %s", path);
    else LOG("gfx: cannot write %s", path);
    free(px);
}

void gfx_stats_fx(const char *tech) {
    if (strstr(gfx_stats.fx, tech)) return;
    if (strlen(gfx_stats.fx) + strlen(tech) + 2 < sizeof gfx_stats.fx) { if (gfx_stats.fx[0]) strcat(gfx_stats.fx, ","); strcat(gfx_stats.fx, tech); }
}

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

void gfx_present(void) {
    gfx_check_thread("Present");
    u32 frame = d3d_state.frame + 1;   // 1-based count of presents
    static int gfxlog = -1; static u32 exit_frame; static double t_last, t_acc; static u32 t_n;
    if (gfxlog < 0) { gfxlog = getenv("MBAA_GFXLOG") != NULL; if (getenv("MBAA_EXIT_FRAME")) exit_frame = (u32)atoi(getenv("MBAA_EXIT_FRAME")); }
    if (shot_wanted(frame)) screenshot(frame);
    gfx_surf *bb = gfx_surf_of(gfx_backbuffer_surf);
    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(g_window, &dw, &dh);
    gfx_fbo_for_read(bb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBlitFramebuffer(0, 0, bb->w, bb->h, 0, dh, dw, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR);   // vertical flip
    gfx_res_drain();
    SDL_GL_SwapWindow(g_window);
    glBindFramebuffer(GL_FRAMEBUFFER, C->fbo_draw);
#ifdef __SWITCH__
    if (!have_presenter) { void nx_thread_role(int render); nx_thread_role(1); }
#endif
    presenter = pthread_self(); have_presenter = 1;
    { extern __thread int hle_prof_render; hle_prof_render = 1; }
    gfx_state_invalidate();
    double t = now_s();
    static u32 n_over20, n_over33; static double t_max;
    if (t_last) { double dt = t - t_last; t_acc += dt; t_n++; if (dt > 0.020) n_over20++; if (dt > 0.033) n_over33++; if (dt > t_max) t_max = dt;
        void hle_prof_frame(u32 frame, double frame_ms); hle_prof_frame(frame, dt * 1000); }
    t_last = t;
    if (gfxlog)
        LOG("gfx: frame %u: draws=%u prims=%u clears=%u rt=%u tex+=%u locks=%u fx=%s", frame, gfx_stats.draws, gfx_stats.prims,
            gfx_stats.clears, gfx_stats.rt_switches, gfx_stats.tex_created, gfx_stats.locks, gfx_stats.fx[0] ? gfx_stats.fx : "-");
    if (t_n == 300) {
        double tr0 = now_s();
        { void hle_prof_report(u32 frames, double frame_ms); hle_prof_report(t_n, t_acc / t_n * 1000); }
        LOG("gfx: (the report above took %.2f ms)", (now_s() - tr0) * 1000);
        ho_report();
        LOG("gfx: of the last 300 frames %u took over 20 ms, %u over 33 ms; longest %.1f ms", n_over20, n_over33, t_max * 1000);
        n_over20 = n_over33 = 0; t_max = 0;
        { void dsound_report(void); dsound_report(); }
#ifdef RECOMP
        u32 gheap_peak_bytes(void);
        LOG("gfx: average frame interval over 300 frames: %.2f ms (guest heap peak %u MiB)", t_acc / t_n * 1000, gheap_peak_bytes() >> 20);
#else
        LOG("gfx: average frame interval over 300 frames: %.2f ms", t_acc / t_n * 1000);
#endif
        t_acc = 0; t_n = 0;
    }
    memset(&gfx_stats, 0, sizeof gfx_stats);
    {   // MBAA_WATCH="5bf0b8,5c5134": log every change of those guest u32s (checked once per frame)
        static u32 wa[16], wv[16]; static int wn = -1;
        if (wn < 0) {
            wn = 0; const char *w = getenv("MBAA_WATCH");
            if (w) { char b[256]; snprintf(b, sizeof b, "%s", w); for (char *t = strtok(b, ","); t && wn < 16; t = strtok(NULL, ",")) { wa[wn] = (u32)strtoul(t, NULL, 16); wv[wn++] = 0xdeadbeef; } }
        }
        for (int i = 0; i < wn; i++) { u32 v = GU32(wa[i]); if (v != wv[i]) { LOG("watch: frame %u [%x] %x -> %x", frame, wa[i], wv[i], v); wv[i] = v; } }
    }
    {   // MBAA_MEMDUMP="f1,f2,...": write the game image (0x400000..0x800000) at those frames, for finding state variables
        static const char *md; static int md_init;
        if (!md_init) { md_init = 1; md = getenv("MBAA_MEMDUMP"); }
        if (md) {
            char key[16]; snprintf(key, sizeof key, ",%u,", frame);
            char list[1024]; snprintf(list, sizeof list, ",%s,", md);
            if (strstr(list, key)) {
                char path[600]; const char *d = getenv("MBAA_DUMP_DIR");
                snprintf(path, sizeof path, "%s/mem_%05u.bin", d ? d : "/tmp", frame);
                FILE *f = fopen(path, "wb"); if (f) { fwrite(G(0x400000), 1, 0x400000, f); fclose(f); }
            }
        }
    }
    { void prof_frame(unsigned), prof_dump(void); prof_frame(frame); if (exit_frame && frame >= exit_frame) prof_dump(); }
    if (exit_frame && frame >= exit_frame) { LOG("gfx: MBAA_EXIT_FRAME=%u reached, exiting", exit_frame); fflush(stderr); _exit(0); }
}
