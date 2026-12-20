#include <time.h>
// D3D9 resources on OpenGL: IDirect3DTexture9 / IDirect3DSurface9 guest objects, the host tables behind
// them, pixel formats and CPU-side pixel conversion. Conventions: see gfx.h.
#include "gfx.h"
// Resource methods mostly touch CPU-side data: take the GL context only where needed (gfx_gl / gfx_tex_gl).
#undef GFX_ENTER
#define GFX_ENTER GFX_ENTER_LAZY
#include "com_util.h"
#include <math.h>

gfx_tex gfx_texs[GFX_MAX_TEX];
gfx_surf gfx_surfs[GFX_MAX_SURF];
int gfx_backbuffer_tex = -1;
u32 gfx_backbuffer_surf, gfx_autodepth_surf;
static u32 tex_serial;

// ---- formats -----------------------------------------------------------------------------------------
#define SW_RGBA {GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA}
#define SW_RGB1 {GL_RED, GL_GREEN, GL_BLUE, GL_ONE}
static const gfx_fmt F_A8R8G8B8 = {4, GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, SW_RGBA, 0};
static const gfx_fmt F_X8R8G8B8 = {4, GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, SW_RGB1, 0};
static const gfx_fmt F_R5G6B5 = {2, GL_RGB8, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, SW_RGBA, 0};
static const gfx_fmt F_A1R5G5B5 = {2, GL_RGBA8, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, SW_RGBA, 0};
static const gfx_fmt F_X1R5G5B5 = {2, GL_RGBA8, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, SW_RGB1, 0};
static const gfx_fmt F_A4R4G4B4 = {2, GL_RGBA8, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, SW_RGBA, 0};
static const gfx_fmt F_A8 = {1, GL_R8, GL_RED, GL_UNSIGNED_BYTE, {GL_ZERO, GL_ZERO, GL_ZERO, GL_RED}, 0};
static const gfx_fmt F_L8 = {1, GL_R8, GL_RED, GL_UNSIGNED_BYTE, {GL_RED, GL_RED, GL_RED, GL_ONE}, 0};
static const gfx_fmt F_A8L8 = {2, GL_RG8, GL_RG, GL_UNSIGNED_BYTE, {GL_RED, GL_RED, GL_RED, GL_GREEN}, 0};
static const gfx_fmt F_DXT1 = {8, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 0, SW_RGBA, 1};
static const gfx_fmt F_DXT3 = {16, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0, 0, SW_RGBA, 1};
static const gfx_fmt F_DXT5 = {16, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 0, SW_RGBA, 1};

const gfx_fmt *gfx_format(u32 f) {
    switch (f) {
    case D3DFMT_A8R8G8B8: return &F_A8R8G8B8;
    case D3DFMT_X8R8G8B8: return &F_X8R8G8B8;
    case D3DFMT_R5G6B5: return &F_R5G6B5;
    case D3DFMT_A1R5G5B5: return &F_A1R5G5B5;
    case D3DFMT_X1R5G5B5: return &F_X1R5G5B5;
    case D3DFMT_A4R4G4B4: return &F_A4R4G4B4;
    case D3DFMT_A8: return &F_A8;
    case D3DFMT_L8: return &F_L8;
    case D3DFMT_A8L8: return &F_A8L8;
    case D3DFMT_DXT1: return &F_DXT1;
    case D3DFMT_DXT2: case D3DFMT_DXT3: return &F_DXT3;
    case D3DFMT_DXT4: case D3DFMT_DXT5: return &F_DXT5;
    }
    return NULL;
}
// Decode a DXT1..5 surface (pitch = bytes per row of 4x4 blocks) to BGRA8 rows (dst pitch dpitch).
// DXT2/DXT4 are premultiplied; they are decoded as stored (same as D3DX does when the destination is
// also premultiplied-agnostic A8R8G8B8 -- the game only copies them, see hle_d3dx9.c).
static void rgb565(u16 c, u8 *o) {
    o[2] = (u8)(((c >> 11) & 31) * 255 / 31); o[1] = (u8)(((c >> 5) & 63) * 255 / 63); o[0] = (u8)((c & 31) * 255 / 31);
}
void gfx_dxt_decode(u32 fmt, const u8 *src, u32 pitch, u32 w, u32 h, u8 *dst, u32 dpitch) {
    int dxt1 = fmt == D3DFMT_DXT1, explicit_a = fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3;
    u32 bsz = dxt1 ? 8 : 16;
    for (u32 by = 0; by < (h + 3) / 4; by++)
        for (u32 bx = 0; bx < (w + 3) / 4; bx++) {
            const u8 *b = src + by * pitch + bx * bsz;
            u8 alpha[16];
            if (dxt1) memset(alpha, 255, 16);
            else if (explicit_a) for (int i = 0; i < 16; i++) alpha[i] = (u8)(((b[i / 2] >> ((i & 1) * 4)) & 15) * 17);
            else {
                u8 a0 = b[0], a1 = b[1], pal[8] = {a0, a1};
                if (a0 > a1) for (int i = 1; i < 7; i++) pal[i + 1] = (u8)(((7 - i) * a0 + i * a1) / 7);
                else { for (int i = 1; i < 5; i++) pal[i + 1] = (u8)(((5 - i) * a0 + i * a1) / 5); pal[6] = 0; pal[7] = 255; }
                u64 bits = 0; for (int i = 0; i < 6; i++) bits |= (u64)b[2 + i] << (8 * i);
                for (int i = 0; i < 16; i++) alpha[i] = pal[(bits >> (3 * i)) & 7];
            }
            const u8 *cb = dxt1 ? b : b + 8;
            u16 c0 = (u16)(cb[0] | cb[1] << 8), c1 = (u16)(cb[2] | cb[3] << 8);
            u8 col[4][4];
            rgb565(c0, col[0]); rgb565(c1, col[1]);
            col[0][3] = col[1][3] = col[2][3] = col[3][3] = 255;
            if (c0 > c1 || !dxt1) {
                for (int k = 0; k < 3; k++) { col[2][k] = (u8)((2 * col[0][k] + col[1][k]) / 3); col[3][k] = (u8)((col[0][k] + 2 * col[1][k]) / 3); }
            } else {
                for (int k = 0; k < 3; k++) { col[2][k] = (u8)((col[0][k] + col[1][k]) / 2); col[3][k] = 0; }
                col[3][3] = 0;
            }
            u32 idx = (u32)cb[4] | (u32)cb[5] << 8 | (u32)cb[6] << 16 | (u32)cb[7] << 24;
            for (int i = 0; i < 16; i++) {
                u32 x = bx * 4 + (i & 3), y = by * 4 + i / 4;
                if (x >= w || y >= h) continue;
                u8 *o = dst + y * dpitch + x * 4, *c = col[(idx >> (2 * i)) & 3];
                o[0] = c[0]; o[1] = c[1]; o[2] = c[2]; o[3] = dxt1 ? c[3] : alpha[i];
            }
        }
}

// The reverse (endpoints = the two most different pixels, nearest palette entry): only for the rare writes of uncompressed pixels into a
// DXT texture. w and h are multiples of 4; src is BGRA.
static u16 to565(const u8 *c) { return (u16)((c[2] * 31 + 127) / 255 << 11 | (c[1] * 63 + 127) / 255 << 5 | (c[0] * 31 + 127) / 255); }
void gfx_dxt_encode(u32 fmt, const u8 *src, u32 spitch, u32 w, u32 h, u8 *dst, u32 pitch) {
    int dxt1 = fmt == D3DFMT_DXT1, explicit_a = fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3;
    u32 bsz = dxt1 ? 8 : 16;
    for (u32 by = 0; by < h / 4; by++)
        for (u32 bx = 0; bx < w / 4; bx++) {
            const u8 *px[16];
            for (int i = 0; i < 16; i++) px[i] = src + (by * 4 + i / 4) * spitch + (bx * 4 + (i & 3)) * 4;
            u8 *b = dst + by * pitch + bx * bsz, *cb = dxt1 ? b : b + 8;
            if (explicit_a) for (int k = 0; k < 8; k++) b[k] = (u8)((px[2 * k][3] + 8) / 17 | (px[2 * k + 1][3] + 8) / 17 << 4);
            else if (!dxt1) {
                u8 a0 = 0, a1 = 255;
                for (int i = 0; i < 16; i++) { if (px[i][3] > a0) a0 = px[i][3]; if (px[i][3] < a1) a1 = px[i][3]; }
                u8 pal[8] = {a0, a1};
                for (int i = 1; i < 7; i++) pal[i + 1] = (u8)(((7 - i) * a0 + i * a1) / 7);
                u64 bits = 0;
                if (a0 > a1) for (int i = 0; i < 16; i++) {
                    int best = 0, bd = 256;
                    for (int k = 0; k < 8; k++) { int dd = abs((int)pal[k] - px[i][3]); if (dd < bd) { bd = dd; best = k; } }
                    bits |= (u64)best << (3 * i);
                }
                b[0] = a0; b[1] = a1;
                for (int i = 0; i < 6; i++) b[2 + i] = (u8)(bits >> (8 * i));
            }
            // colour endpoints: the two pixels furthest apart (a block that came out of a decoder gets its endpoints back)
            int punch = 0, n = 0; const u8 *cp[16];
            for (int i = 0; i < 16; i++) { if (dxt1 && px[i][3] < 128) punch = 1; else cp[n++] = px[i]; }
            static const u8 black[4];
            const u8 *e0 = n ? cp[0] : black, *e1 = e0; int far = -1;
            for (int i = 0; i < n; i++)
                for (int j = i + 1; j < n; j++) {
                    int d0 = cp[i][0] - cp[j][0], d1 = cp[i][1] - cp[j][1], d2 = cp[i][2] - cp[j][2], dd = d0 * d0 + d1 * d1 + d2 * d2;
                    if (dd > far) { far = dd; e0 = cp[i]; e1 = cp[j]; }
                }
            u16 c0 = to565(e0), c1 = to565(e1);
            if (punch ? c0 > c1 : c0 < c1) { u16 t = c0; c0 = c1; c1 = t; }   // DXT1: c0 <= c1 selects the mode with a transparent entry
            u8 col[4][4]; int ncol = 4;
            rgb565(c0, col[0]); rgb565(c1, col[1]);
            if (c0 > c1 || !dxt1) {
                for (int k = 0; k < 3; k++) { col[2][k] = (u8)((2 * col[0][k] + col[1][k]) / 3); col[3][k] = (u8)((col[0][k] + 2 * col[1][k]) / 3); }
            } else {
                for (int k = 0; k < 3; k++) col[2][k] = (u8)((col[0][k] + col[1][k]) / 2);
                ncol = 3;
            }
            u32 idx = 0;
            for (int i = 0; i < 16; i++) {
                int best = 0, bd = 1 << 30;
                if (dxt1 && px[i][3] < 128) best = 3;
                else for (int k = 0; k < ncol; k++) {
                    int d0 = col[k][0] - px[i][0], d1 = col[k][1] - px[i][1], d2 = col[k][2] - px[i][2], dd = d0 * d0 + d1 * d1 + d2 * d2;
                    if (dd < bd) { bd = dd; best = k; }
                }
                idx |= (u32)best << (2 * i);
            }
            cb[0] = (u8)c0; cb[1] = (u8)(c0 >> 8); cb[2] = (u8)c1; cb[3] = (u8)(c1 >> 8);
            cb[4] = (u8)idx; cb[5] = (u8)(idx >> 8); cb[6] = (u8)(idx >> 16); cb[7] = (u8)(idx >> 24);
        }
}

u32 gfx_level_pitch(u32 fmt, u32 w) {
    const gfx_fmt *f = gfx_format(fmt);
    if (!f) DIE("gfx: pitch of unsupported format %u", fmt);
    return f->compressed ? ((w + 3) / 4) * f->bpp : w * f->bpp;
}
u32 gfx_level_size(u32 fmt, u32 w, u32 h) {
    const gfx_fmt *f = gfx_format(fmt);
    return gfx_level_pitch(fmt, w) * (f->compressed ? (h + 3) / 4 : h);
}

static float c5(u32 v) { return v / 31.0f; }
void gfx_unpack(u32 fmt, const u8 *s, float o[4]) {   // o = r, g, b, a
    u32 v;
    switch (fmt) {
    case D3DFMT_A8R8G8B8: o[0] = s[2] / 255.0f; o[1] = s[1] / 255.0f; o[2] = s[0] / 255.0f; o[3] = s[3] / 255.0f; return;
    case D3DFMT_X8R8G8B8: o[0] = s[2] / 255.0f; o[1] = s[1] / 255.0f; o[2] = s[0] / 255.0f; o[3] = 1; return;
    case D3DFMT_R5G6B5: v = s[0] | s[1] << 8; o[0] = c5(v >> 11); o[1] = ((v >> 5) & 63) / 63.0f; o[2] = c5(v & 31); o[3] = 1; return;
    case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5:
        v = s[0] | s[1] << 8; o[0] = c5((v >> 10) & 31); o[1] = c5((v >> 5) & 31); o[2] = c5(v & 31);
        o[3] = fmt == D3DFMT_X1R5G5B5 ? 1.0f : (float)(v >> 15); return;
    case D3DFMT_A4R4G4B4:
        v = s[0] | s[1] << 8; o[0] = ((v >> 8) & 15) / 15.0f; o[1] = ((v >> 4) & 15) / 15.0f; o[2] = (v & 15) / 15.0f; o[3] = (v >> 12) / 15.0f; return;
    case D3DFMT_A8: o[0] = o[1] = o[2] = 0; o[3] = s[0] / 255.0f; return;
    case D3DFMT_L8: o[0] = o[1] = o[2] = s[0] / 255.0f; o[3] = 1; return;
    case D3DFMT_A8L8: o[0] = o[1] = o[2] = s[0] / 255.0f; o[3] = s[1] / 255.0f; return;
    }
    DIE("gfx: unpack from format %u not implemented", fmt);
}
static u32 q(float v, u32 max) {   // D3DX rounds to nearest
    if (!(v > 0)) return 0;
    if (v >= 1) return max;
    return (u32)(v * max + 0.5f);
}
void gfx_pack(u32 fmt, u8 *d, const float c[4]) {
    u32 v;
    switch (fmt) {
    case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8:
        d[0] = q(c[2], 255); d[1] = q(c[1], 255); d[2] = q(c[0], 255); d[3] = fmt == D3DFMT_X8R8G8B8 ? 255 : q(c[3], 255); return;
    case D3DFMT_R5G6B5: v = q(c[0], 31) << 11 | q(c[1], 63) << 5 | q(c[2], 31); d[0] = v; d[1] = v >> 8; return;
    case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5:
        v = q(c[0], 31) << 10 | q(c[1], 31) << 5 | q(c[2], 31) | (fmt == D3DFMT_X1R5G5B5 || c[3] >= 0.5f ? 0x8000 : 0);
        d[0] = v; d[1] = v >> 8; return;
    case D3DFMT_A4R4G4B4: v = q(c[3], 15) << 12 | q(c[0], 15) << 8 | q(c[1], 15) << 4 | q(c[2], 15); d[0] = v; d[1] = v >> 8; return;
    case D3DFMT_A8: d[0] = q(c[3], 255); return;
    case D3DFMT_L8: d[0] = q(c[0] * 0.2125f + c[1] * 0.7154f + c[2] * 0.0721f, 255); return;
    case D3DFMT_A8L8: d[0] = q(c[0] * 0.2125f + c[1] * 0.7154f + c[2] * 0.0721f, 255); d[1] = q(c[3], 255); return;
    }
    DIE("gfx: pack to format %u not implemented", fmt);
}

// ---- textures ----------------------------------------------------------------------------------------
extern const hle_entry d3d9_texture_vt[], d3d9_surface_vt[];
extern const int d3d9_texture_vt_n, d3d9_surface_vt_n;

static int fmt_logged(u32 fmt) {
    static u32 seen[64]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == fmt) return 1;
    if (n < 64) seen[n++] = fmt;
    return 0;
}

// Creates the GL object of a texture (storage for every level, no contents). Needs the context.
unsigned long long gfx_sub_ns[5]; unsigned gfx_sub_n[5];
unsigned long long gfx_sub_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (unsigned long long)t.tv_sec * 1000000000ull + t.tv_nsec; }
static void tex_realize(gfx_tex *t) {
    const gfx_fmt *f = gfx_format(t->fmt);
    GFX_SUB_T0();
    glGenTextures(1, &t->gl);
    gfx_units_invalidate();
    glBindTexture(GL_TEXTURE_2D, t->gl);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    for (u32 l = 0; l < t->levels; l++) {
        u32 lw = gfx_mipdim(t->w, l), lh = gfx_mipdim(t->h, l);
        // A level whose pixels are already waiting is created and filled in one call: on the console a separate
        // upload into the fresh texture costs about 2 ms, and the game makes several sprite textures per frame.
        const void *data = (t->dirty & (1u << l)) ? gfx_tex_mem((int)(t - gfx_texs), l) : NULL;
        if (data) t->dirty &= ~(1u << l);
        if (f->compressed) {
            u32 sz = gfx_level_size(t->fmt, lw, lh);
            void *z = data ? NULL : calloc(1, sz);
            glCompressedTexImage2D(GL_TEXTURE_2D, l, f->ifmt, lw, lh, 0, sz, data ? data : z);
            free(z);
        } else {
            glTexImage2D(GL_TEXTURE_2D, l, f->ifmt, lw, lh, 0, f->fmt, f->type, data);
        }
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, t->levels - 1);
    glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, f->swz);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    GFX_SUB_END(0);
}
GLuint gfx_tex_gl(int id) {
    gfx_tex *t = &gfx_texs[id];
    gfx_gl();
    if (!t->gl) tex_realize(t);
    return t->gl;
}
static GLuint pending_del[4096]; static int n_pending_del;
void gfx_res_drain(void) {
    if (n_pending_del) { glDeleteTextures(n_pending_del, pending_del); n_pending_del = 0; gfx_units_invalidate(); }
}
int gfx_tex_new(u32 w, u32 h, u32 levels, u32 usage, u32 fmt, u32 pool, int make_obj) {
    const gfx_fmt *f = gfx_format(fmt);
    if (!fmt_logged(fmt)) LOG("gfx: first texture of format %u (%ux%u usage=%x pool=%u)", fmt, w, h, usage, pool);
    if (!f) DIE("gfx: texture format %u not implemented (%ux%u usage=%x pool=%u)", fmt, w, h, usage, pool);
    if ((usage & D3DUSAGE_RENDERTARGET) && fmt != D3DFMT_A8R8G8B8 && fmt != D3DFMT_X8R8G8B8)
        DIE("gfx: render target format %u not implemented", fmt);
    if (usage & ~(D3DUSAGE_RENDERTARGET | D3DUSAGE_DYNAMIC)) DIE("gfx: texture usage %x not implemented", usage);
    if (!w || !h) return -1;
    u32 full = 1;
    while ((w >> full) || (h >> full)) full++;
    if (!levels || levels > full) levels = full;
    if (levels > GFX_MAX_LEVELS) levels = GFX_MAX_LEVELS;
    int id = -1;
    for (int i = 0; i < GFX_MAX_TEX; i++) if (!gfx_texs[i].used) { id = i; break; }
    if (id < 0) DIE("gfx: out of texture slots");
    gfx_tex *t = &gfx_texs[id];
    memset(t, 0, sizeof *t);
    t->used = 1; t->w = w; t->h = h; t->levels = levels; t->fmt = fmt; t->usage = usage; t->pool = pool;
    t->serial = ++tex_serial;
    // Render targets get their GL texture now if this thread has the context; everything else on first use
    // (gfx_tex_gl), when the pixels are there: no context hand-off for loading threads, one GL call per sprite.
    if ((usage & D3DUSAGE_RENDERTARGET) && gfx_have_gl()) tex_realize(t);
    if (make_obj) {
        gobj *o = (gobj *)com_new_(d3d9_texture_vt, d3d9_texture_vt_n, sizeof(gobj));
        o->id = id;
        t->obj = GA(o);
    }
    gfx_stats.tex_created++;
    return id;
}

static void tex_free(int id) {
    gfx_tex *t = &gfx_texs[id];
    gfx_tex_deleted(id);
    for (u32 l = 0; l < GFX_MAX_LEVELS; l++) {
        if (t->surf[l]) {
            gobj *so = G(t->surf[l]);
            gfx_surfs[so->id].used = 0;
            so->vtbl = 0;
            gfree(so);
        }
        if (t->mem[l]) gfree(G(t->mem[l]));
    }
    if (t->gl) {
        if (!gfx_have_gl() && n_pending_del < 4096) pending_del[n_pending_del++] = t->gl;   // deleted at the next Present
        else { gfx_gl(); glDeleteTextures(1, &t->gl); gfx_units_invalidate(); }
    }
    if (t->obj) { ((gobj *)G(t->obj))->vtbl = 0; gfree(G(t->obj)); }
    memset(t, 0, sizeof *t);
}

gfx_tex *gfx_tex_of(u32 g) {
    int id = gfx_tex_id(g);
    return id < 0 ? NULL : &gfx_texs[id];
}
int gfx_tex_id(u32 g) {
    if (!g) return -1;
    gobj *o = G(g);
    if (o->vtbl != hle_make_vtable(d3d9_texture_vt, d3d9_texture_vt_n) || o->id >= GFX_MAX_TEX || !gfx_texs[o->id].used)
        DIE("gfx: %08x is not a texture of ours", g);
    return (int)o->id;
}

u8 *gfx_tex_mem(int id, u32 l) {
    gfx_tex *t = &gfx_texs[id];
    if (t->usage & D3DUSAGE_RENDERTARGET) DIE("gfx: CPU access to render target texture #%u", t->serial);
    if (l >= t->levels) DIE("gfx: level %u of a %u-level texture", l, t->levels);
    if (!t->mem[l]) t->mem[l] = GA(galloc(gfx_level_size(t->fmt, gfx_mipdim(t->w, l), gfx_mipdim(t->h, l))));
    return G(t->mem[l]);
}

void gfx_tex_upload(int id, u32 l) {
    gfx_tex *t = &gfx_texs[id];
    const gfx_fmt *f = gfx_format(t->fmt);
    u32 lw = gfx_mipdim(t->w, l), lh = gfx_mipdim(t->h, l);
    gfx_units_invalidate();
    GLuint glname = gfx_tex_gl(id);
    GFX_SUB_T0();
    glBindTexture(GL_TEXTURE_2D, glname);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    if (f->compressed) glCompressedTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, lw, lh, f->ifmt, gfx_level_size(t->fmt, lw, lh), gfx_tex_mem(id, l));
    else glTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, lw, lh, f->fmt, f->type, gfx_tex_mem(id, l));
    glBindTexture(GL_TEXTURE_2D, 0);
    t->dirty &= ~(1u << l);
    GFX_SUB_END(1);
}
// A level's guest copy was rewritten: uploaded at its next use (gfx_tex_flush at bind / read).
void gfx_tex_changed(int id, u32 l) {
    gfx_texs[id].dirty |= 1u << l;   // always deferred: a sprite is often assembled from several copies before it is drawn
}
void gfx_tex_flush(int id) {
    gfx_tex *t = &gfx_texs[id];
    if (t->dirty && !t->gl) (void)gfx_tex_gl(id);   // creation takes the waiting levels with it
    for (u32 l = 0; t->dirty && l < t->levels; l++) if (t->dirty & (1u << l)) gfx_tex_upload(id, l);
}

static int surf_slot(void) {
    for (int i = 0; i < GFX_MAX_SURF; i++) if (!gfx_surfs[i].used) { memset(&gfx_surfs[i], 0, sizeof gfx_surfs[i]); gfx_surfs[i].used = 1; return i; }
    DIE("gfx: out of surface slots");
}
static u32 surf_obj(int sid) {
    gobj *o = (gobj *)com_new_(d3d9_surface_vt, d3d9_surface_vt_n, sizeof(gobj));
    o->id = sid;
    gfx_surfs[sid].obj = GA(o);
    return GA(o);
}

u32 gfx_tex_surface(int id, u32 l) {
    gfx_tex *t = &gfx_texs[id];
    if (l >= t->levels) return 0;
    if (!t->surf[l]) {
        int sid = surf_slot();
        gfx_surf *s = &gfx_surfs[sid];
        s->kind = SURF_TEXLEVEL; s->tex = id; s->level = l;
        s->w = gfx_mipdim(t->w, l); s->h = gfx_mipdim(t->h, l); s->fmt = t->fmt; s->usage = t->usage; s->pool = t->pool;
        t->surf[l] = surf_obj(sid);
        ((gobj *)G(t->surf[l]))->refs = 0;   // texture-level surfaces forward their refcount to the texture
    }
    return t->surf[l];
}

int gfx_surf_new_depth(u32 w, u32 h, u32 fmt) {
    if (fmt != D3DFMT_D16 && fmt != D3DFMT_D24S8 && fmt != D3DFMT_D24X8) DIE("gfx: depth format %u not implemented", fmt);
    int sid = surf_slot();
    gfx_surf *s = &gfx_surfs[sid];
    s->kind = SURF_DEPTH; s->tex = -1; s->w = w; s->h = h; s->fmt = fmt; s->usage = D3DUSAGE_DEPTHSTENCIL; s->pool = D3DPOOL_DEFAULT;
    gfx_gl();
    glGenRenderbuffers(1, &s->rb);
    glBindRenderbuffer(GL_RENDERBUFFER, s->rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    surf_obj(sid);
    return sid;
}
int gfx_surf_new_plain(u32 w, u32 h, u32 fmt, u32 pool) {
    if (!gfx_format(fmt)) DIE("gfx: plain surface format %u not implemented", fmt);
    int sid = surf_slot();
    gfx_surf *s = &gfx_surfs[sid];
    s->kind = SURF_PLAIN; s->tex = -1; s->w = w; s->h = h; s->fmt = fmt; s->pool = pool;
    s->mem = GA(galloc(gfx_level_size(fmt, w, h)));
    surf_obj(sid);
    return sid;
}

gfx_surf *gfx_surf_of(u32 g) {
    if (!g) return NULL;
    gobj *o = G(g);
    if (o->vtbl != hle_make_vtable(d3d9_surface_vt, d3d9_surface_vt_n) || o->id >= GFX_MAX_SURF || !gfx_surfs[o->id].used)
        DIE("gfx: %08x is not a surface of ours", g);
    return &gfx_surfs[o->id];
}

u8 *gfx_surf_mem(gfx_surf *s, u32 *pitch) {
    if (pitch) *pitch = gfx_level_pitch(s->fmt, s->w);
    if (s->kind == SURF_PLAIN) return G(s->mem);
    if (s->kind == SURF_TEXLEVEL && !(gfx_texs[s->tex].usage & D3DUSAGE_RENDERTARGET)) return gfx_tex_mem(s->tex, s->level);
    return NULL;
}
void gfx_surf_touched(gfx_surf *s) {
    if (s->kind == SURF_TEXLEVEL) gfx_tex_changed(s->tex, s->level);
}

int gfx_surf_read_rt(gfx_surf *s, u8 *dst, u32 pitch) {
    if (s->kind != SURF_TEXLEVEL || !(gfx_texs[s->tex].usage & D3DUSAGE_RENDERTARGET)) return 0;
    gfx_gl();
    GLint prev; glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev);
    gfx_fbo_for_read(s);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, pitch / 4);
    glReadPixels(0, 0, s->w, s->h, GL_BGRA, GL_UNSIGNED_BYTE, dst);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prev);
    return 1;
}

// refcounting: texture levels forward to their texture
static gfx_tex *container(gobj *o, int *is_surf) {
    *is_surf = 0;
    if (o->vtbl == hle_make_vtable(d3d9_surface_vt, d3d9_surface_vt_n)) {
        *is_surf = 1;
        gfx_surf *s = &gfx_surfs[o->id];
        return s->kind == SURF_TEXLEVEL ? &gfx_texs[s->tex] : NULL;
    }
    return &gfx_texs[o->id];
}
u32 gfx_obj_addref(u32 g) {
    if (!g) return 0;
    int is_surf; gfx_tex *t = container(G(g), &is_surf);
    if (t) return t->obj ? ++((gobj *)G(t->obj))->refs : 1;
    return ++((gobj *)G(g))->refs;
}
u32 gfx_obj_release(u32 g) {
    if (!g) return 0;
    gobj *o = G(g);
    int is_surf; gfx_tex *t = container(o, &is_surf);
    if (t) {
        if (!t->obj) return 1;   // internal (back buffer)
        gobj *to = G(t->obj);
        if (!to->refs) DIE("gfx: texture #%u over-released", t->serial);
        if (--to->refs) return to->refs;
        tex_free((int)(t - gfx_texs));
        return 0;
    }
    if (!o->refs) DIE("gfx: surface %08x over-released", g);
    if (--o->refs) return o->refs;
    gfx_surf *s = &gfx_surfs[o->id];
    if (s->rb) { gfx_gl(); glDeleteRenderbuffers(1, &s->rb); }
    if (s->mem) gfree(G(s->mem));
    s->used = 0;
    o->vtbl = 0;
    gfree(o);
    return 0;
}

// ---- IDirect3DTexture9 -------------------------------------------------------------------------------
static const WGUID IID_IDirect3DTexture9_ = {0x85c31227, 0x3de5, 0x4f00, {0x9b, 0x3a, 0xf1, 0x1a, 0xc3, 0x8c, 0x18, 0xb5}};
static const WGUID IID_IDirect3DBaseTexture9_ = {0x580ca87e, 0x1d3c, 0x4d54, {0x99, 0x1d, 0xb7, 0xd3, 0xe3, 0xc2, 0x98, 0xce}};
static const WGUID IID_IDirect3DResource9_ = {0x05eec05d, 0x8f7d, 0x4362, {0xb9, 0x99, 0xd1, 0xba, 0xf3, 0x57, 0xc7, 0x04}};
static const WGUID IID_IDirect3DDevice9_ = {0xd0223b96, 0xbf7a, 0x43fd, {0x92, 0xbd, 0xa4, 0x3b, 0x0d, 0x82, 0xb9, 0xeb}};
static const WGUID IID_IDirect3DSurface9_ = {0x0cfbaf3a, 0x9ff6, 0x429a, {0x99, 0xb3, 0xa2, 0x79, 0x6a, 0xf8, 0xb8, 0x9b}};
#define TEX(a) (&gfx_texs[gfx_tex_id((a)[0])])

static u32 IDirect3DTexture9_QueryInterface(u32 *a) { GFX_ENTER("IDirect3DTexture9_QueryInterface");
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirect3DTexture9_) || guid_eq(a[1], &IID_IDirect3DBaseTexture9_) ||
        guid_eq(a[1], &IID_IDirect3DResource9_)) { gfx_obj_addref(a[0]); GU32(a[2]) = a[0]; return S_OK_; }
    char b[40]; LOG("IDirect3DTexture9::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], b));
    GU32(a[2]) = 0; return E_NOINTERFACE_;
}
static u32 IDirect3DTexture9_AddRef(u32 *a) { GFX_ENTER("IDirect3DTexture9_AddRef"); return gfx_obj_addref(a[0]); }
static u32 IDirect3DTexture9_Release(u32 *a) { GFX_ENTER("IDirect3DTexture9_Release"); return gfx_obj_release(a[0]); }
static u32 IDirect3DTexture9_GetDevice(u32 *a) { GFX_ENTER("IDirect3DTexture9_GetDevice");
    if (!a[1]) return D3DERR_INVALIDCALL;
    com_AddRef(&d3d9_device); GU32(a[1]) = d3d9_device; return D3D_OK;
}
static u32 IDirect3DTexture9_SetPriority(u32 *a) { GFX_ENTER("IDirect3DTexture9_SetPriority"); return 0; }
static u32 IDirect3DTexture9_GetPriority(u32 *a) { GFX_ENTER("IDirect3DTexture9_GetPriority"); return 0; }
static u32 IDirect3DTexture9_PreLoad(u32 *a) { GFX_ENTER("IDirect3DTexture9_PreLoad"); return 0; }
static u32 IDirect3DTexture9_GetType(u32 *a) { GFX_ENTER("IDirect3DTexture9_GetType"); return D3DRTYPE_TEXTURE; }
static u32 IDirect3DTexture9_GetLevelCount(u32 *a) { GFX_ENTER("IDirect3DTexture9_GetLevelCount"); return TEX(a)->levels; }
static u32 IDirect3DTexture9_GetLevelDesc(u32 *a) { GFX_ENTER("IDirect3DTexture9_GetLevelDesc");   // (Level, pDesc)
    gfx_tex *t = TEX(a);
    if (a[1] >= t->levels || !a[2]) return D3DERR_INVALIDCALL;
    *(D3DSURFACE_DESC *)G(a[2]) = (D3DSURFACE_DESC){t->fmt, D3DRTYPE_SURFACE, t->usage, t->pool, 0, 0,
                                                    gfx_mipdim(t->w, a[1]), gfx_mipdim(t->h, a[1])};
    return D3D_OK;
}
static u32 IDirect3DTexture9_GetSurfaceLevel(u32 *a) { GFX_ENTER("IDirect3DTexture9_GetSurfaceLevel");   // (Level, ppSurface)
    int id = gfx_tex_id(a[0]);
    if (!a[2]) return D3DERR_INVALIDCALL;
    u32 s = gfx_tex_surface(id, a[1]);
    GU32(a[2]) = s;
    if (!s) return D3DERR_INVALIDCALL;
    gfx_obj_addref(s);
    return D3D_OK;
}
static u32 lock(int id, u32 l, u32 plr, u32 prect, u32 flags) {
    gfx_tex *t = &gfx_texs[id];
    if (l >= t->levels || !plr) return D3DERR_INVALIDCALL;
    if (t->usage & D3DUSAGE_RENDERTARGET) { LOG("gfx: LockRect on render target texture #%u", t->serial); return D3DERR_INVALIDCALL; }
    u8 *m = gfx_tex_mem(id, l);
    u32 pitch = gfx_level_pitch(t->fmt, gfx_mipdim(t->w, l));
    const gfx_fmt *f = gfx_format(t->fmt);
    if (prect) {
        RECT9 *r = G(prect);
        if (f->compressed) m += (r->top / 4) * pitch + (r->left / 4) * f->bpp;
        else m += r->top * pitch + r->left * f->bpp;
    }
    D3DLOCKED_RECT *lr = G(plr);
    lr->Pitch = (i32)pitch; lr->pBits = GA(m);
    t->locked |= 1u << l;
    gfx_stats.locks++;
    return D3D_OK;
}
static u32 unlock(int id, u32 l) {
    gfx_tex *t = &gfx_texs[id];
    if (l >= t->levels || !(t->locked & (1u << l))) return D3DERR_INVALIDCALL;
    t->locked &= ~(1u << l);
    gfx_tex_changed(id, l);
    return D3D_OK;
}
static u32 IDirect3DTexture9_LockRect(u32 *a) { GFX_ENTER("IDirect3DTexture9_LockRect"); return lock(gfx_tex_id(a[0]), a[1], a[2], a[3], a[4]); }   // (Level, pLockedRect, pRect, Flags)
static u32 IDirect3DTexture9_UnlockRect(u32 *a) { GFX_ENTER("IDirect3DTexture9_UnlockRect"); return unlock(gfx_tex_id(a[0]), a[1]); }
static u32 IDirect3DTexture9_AddDirtyRect(u32 *a) { GFX_ENTER("IDirect3DTexture9_AddDirtyRect"); return D3D_OK; }

const hle_entry d3d9_texture_vt[] = {   // vtable: IDirect3DTexture9
    IMPL(IDirect3DTexture9, QueryInterface, 3), IMPL(IDirect3DTexture9, AddRef, 1),
    IMPL(IDirect3DTexture9, Release, 1), IMPL(IDirect3DTexture9, GetDevice, 2),
    METHOD_TODO(IDirect3DTexture9, SetPrivateData, 5), METHOD_TODO(IDirect3DTexture9, GetPrivateData, 4),
    METHOD_TODO(IDirect3DTexture9, FreePrivateData, 2), IMPL(IDirect3DTexture9, SetPriority, 2),
    IMPL(IDirect3DTexture9, GetPriority, 1), IMPL(IDirect3DTexture9, PreLoad, 1),
    IMPL(IDirect3DTexture9, GetType, 1), METHOD_TODO(IDirect3DTexture9, SetLOD, 2),
    METHOD_TODO(IDirect3DTexture9, GetLOD, 1), IMPL(IDirect3DTexture9, GetLevelCount, 1),
    METHOD_TODO(IDirect3DTexture9, SetAutoGenFilterType, 2),
    METHOD_TODO(IDirect3DTexture9, GetAutoGenFilterType, 1),
    METHOD_TODO(IDirect3DTexture9, GenerateMipSubLevels, 1), IMPL(IDirect3DTexture9, GetLevelDesc, 3),
    IMPL(IDirect3DTexture9, GetSurfaceLevel, 3), IMPL(IDirect3DTexture9, LockRect, 5),
    IMPL(IDirect3DTexture9, UnlockRect, 2), IMPL(IDirect3DTexture9, AddDirtyRect, 2),
};
const int d3d9_texture_vt_n = sizeof(d3d9_texture_vt) / sizeof(d3d9_texture_vt[0]);

// ---- IDirect3DSurface9 -------------------------------------------------------------------------------
#define SURF(a) gfx_surf_of((a)[0])
static u32 IDirect3DSurface9_QueryInterface(u32 *a) { GFX_ENTER("IDirect3DSurface9_QueryInterface");
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirect3DSurface9_) || guid_eq(a[1], &IID_IDirect3DResource9_)) {
        gfx_obj_addref(a[0]); GU32(a[2]) = a[0]; return S_OK_;
    }
    char b[40]; LOG("IDirect3DSurface9::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], b));
    GU32(a[2]) = 0; return E_NOINTERFACE_;
}
static u32 IDirect3DSurface9_AddRef(u32 *a) { GFX_ENTER("IDirect3DSurface9_AddRef"); SURF(a); return gfx_obj_addref(a[0]); }
static u32 IDirect3DSurface9_Release(u32 *a) { GFX_ENTER("IDirect3DSurface9_Release"); SURF(a); return gfx_obj_release(a[0]); }
#define IDirect3DSurface9_GetDevice IDirect3DTexture9_GetDevice
static u32 IDirect3DSurface9_GetType(u32 *a) { GFX_ENTER("IDirect3DSurface9_GetType"); return D3DRTYPE_SURFACE; }
static u32 IDirect3DSurface9_GetContainer(u32 *a) { GFX_ENTER("IDirect3DSurface9_GetContainer");   // (riid, ppContainer)
    gfx_surf *s = SURF(a);
    if (!a[2]) return D3DERR_INVALIDCALL;
    if (s->kind == SURF_TEXLEVEL && gfx_texs[s->tex].obj && (guid_eq(a[1], &IID_IDirect3DTexture9_) || guid_eq(a[1], &IID_IDirect3DBaseTexture9_))) {
        GU32(a[2]) = gfx_texs[s->tex].obj; gfx_obj_addref(a[0]); return D3D_OK;
    }
    if (guid_eq(a[1], &IID_IDirect3DDevice9_)) { com_AddRef(&d3d9_device); GU32(a[2]) = d3d9_device; return D3D_OK; }
    GU32(a[2]) = 0; return E_NOINTERFACE_;
}
static u32 IDirect3DSurface9_GetDesc(u32 *a) { GFX_ENTER("IDirect3DSurface9_GetDesc");
    gfx_surf *s = SURF(a);
    if (!a[1]) return D3DERR_INVALIDCALL;
    *(D3DSURFACE_DESC *)G(a[1]) = (D3DSURFACE_DESC){s->fmt, D3DRTYPE_SURFACE, s->usage, s->pool, 0, 0, s->w, s->h};
    return D3D_OK;
}
static u32 IDirect3DSurface9_LockRect(u32 *a) { GFX_ENTER("IDirect3DSurface9_LockRect");   // (pLockedRect, pRect, Flags)
    gfx_surf *s = SURF(a);
    if (s->kind == SURF_TEXLEVEL) return lock(s->tex, s->level, a[1], a[2], a[3]);
    if (s->kind != SURF_PLAIN || !a[1]) return D3DERR_INVALIDCALL;
    u32 pitch = gfx_level_pitch(s->fmt, s->w);
    u8 *m = G(s->mem);
    if (a[2]) { RECT9 *r = G(a[2]); m += r->top * pitch + r->left * gfx_format(s->fmt)->bpp; }
    D3DLOCKED_RECT *lr = G(a[1]); lr->Pitch = (i32)pitch; lr->pBits = GA(m);
    return D3D_OK;
}
static u32 IDirect3DSurface9_UnlockRect(u32 *a) { GFX_ENTER("IDirect3DSurface9_UnlockRect");
    gfx_surf *s = SURF(a);
    if (s->kind == SURF_TEXLEVEL) return unlock(s->tex, s->level);
    return s->kind == SURF_PLAIN ? D3D_OK : D3DERR_INVALIDCALL;
}

const hle_entry d3d9_surface_vt[] = {   // vtable: IDirect3DSurface9
    IMPL(IDirect3DSurface9, QueryInterface, 3), IMPL(IDirect3DSurface9, AddRef, 1),
    IMPL(IDirect3DSurface9, Release, 1), IMPL(IDirect3DSurface9, GetDevice, 2),
    METHOD_TODO(IDirect3DSurface9, SetPrivateData, 5), METHOD_TODO(IDirect3DSurface9, GetPrivateData, 4),
    METHOD_TODO(IDirect3DSurface9, FreePrivateData, 2), METHOD_TODO(IDirect3DSurface9, SetPriority, 2),
    METHOD_TODO(IDirect3DSurface9, GetPriority, 1), METHOD_TODO(IDirect3DSurface9, PreLoad, 1),
    IMPL(IDirect3DSurface9, GetType, 1), IMPL(IDirect3DSurface9, GetContainer, 3),
    IMPL(IDirect3DSurface9, GetDesc, 2), IMPL(IDirect3DSurface9, LockRect, 4),
    IMPL(IDirect3DSurface9, UnlockRect, 1), METHOD_TODO(IDirect3DSurface9, GetDC, 2),
    METHOD_TODO(IDirect3DSurface9, ReleaseDC, 2),
};
const int d3d9_surface_vt_n = sizeof(d3d9_surface_vt) / sizeof(d3d9_surface_vt[0]);
