// d3dx9_36: the math helpers (exact D3DX semantics: row vectors, left-handed, results computed into a
// temporary so in/out may alias; float arguments arrive as raw 32-bit stack slots) and logging stubs
// for the resource/effect creators, whose argument logs are the input for the renderer design.
#include "gfx.h"
#undef GFX_ENTER
#define GFX_ENTER GFX_ENTER_LAZY   // see gfx_res.c
#include "com_util.h"
#include "gfx_image.h"
#include <math.h>
#include <sys/stat.h>

typedef struct { float x, y, z; } V3;
typedef struct { float x, y, z, w; } V4;
#define F(i) u2f(a[i])
// double-precision libm (the float variants are IFUNCs that do not link statically from the sysroot libm.a)
static float fsin(float x) { return (float)sin(x); }
static float fcos(float x) { return (float)cos(x); }

static V3 v3_sub(V3 a, V3 b) { return (V3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static float v3_dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 v3_cross(V3 a, V3 b) { return (V3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static V3 v3_norm(V3 v) {
    float n = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    if (n == 0.0f) return (V3){0, 0, 0};
    return (V3){v.x / n, v.y / n, v.z / n};
}
static void ident(D3DMATRIX *m) { memset(m, 0, sizeof *m); m->m[0][0] = m->m[1][1] = m->m[2][2] = m->m[3][3] = 1.0f; }
static u32 put_mat(u32 out, const D3DMATRIX *m) { *(D3DMATRIX *)G(out) = *m; return out; }

HLE(d3dx9_36, D3DXMatrixMultiply, 3) {
    const D3DMATRIX *x = G(a[1]), *y = G(a[2]);
    D3DMATRIX t;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            t.m[i][j] = x->m[i][0] * y->m[0][j] + x->m[i][1] * y->m[1][j] + x->m[i][2] * y->m[2][j] + x->m[i][3] * y->m[3][j];
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixRotationX, 2) {
    D3DMATRIX t; ident(&t); float s = fsin(F(1)), c = fcos(F(1));
    t.m[1][1] = c; t.m[1][2] = s; t.m[2][1] = -s; t.m[2][2] = c;
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixRotationY, 2) {
    D3DMATRIX t; ident(&t); float s = fsin(F(1)), c = fcos(F(1));
    t.m[0][0] = c; t.m[0][2] = -s; t.m[2][0] = s; t.m[2][2] = c;
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixRotationZ, 2) {
    D3DMATRIX t; ident(&t); float s = fsin(F(1)), c = fcos(F(1));
    t.m[0][0] = c; t.m[0][1] = s; t.m[1][0] = -s; t.m[1][1] = c;
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixRotationYawPitchRoll, 4) {   // = RotZ(roll) * RotX(pitch) * RotY(yaw)
    float sy = fsin(F(1)), cy = fcos(F(1)), sp = fsin(F(2)), cp = fcos(F(2)), sr = fsin(F(3)), cr = fcos(F(3));
    D3DMATRIX t; ident(&t);
    t.m[0][0] = sr * sp * sy + cr * cy; t.m[0][1] = sr * cp; t.m[0][2] = sr * sp * cy - cr * sy;
    t.m[1][0] = cr * sp * sy - sr * cy; t.m[1][1] = cr * cp; t.m[1][2] = cr * sp * cy + sr * sy;
    t.m[2][0] = cp * sy;                t.m[2][1] = -sp;     t.m[2][2] = cp * cy;
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixTranslation, 4) {
    D3DMATRIX t; ident(&t);
    t.m[3][0] = F(1); t.m[3][1] = F(2); t.m[3][2] = F(3);
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixScaling, 4) {
    D3DMATRIX t; ident(&t);
    t.m[0][0] = F(1); t.m[1][1] = F(2); t.m[2][2] = F(3);
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixLookAtLH, 4) {   // (out, eye, at, up)
    V3 eye = *(V3 *)G(a[1]), at = *(V3 *)G(a[2]), up = *(V3 *)G(a[3]);
    V3 z = v3_norm(v3_sub(at, eye));
    V3 x = v3_cross(up, z), y = v3_cross(z, x);
    x = v3_norm(x); y = v3_norm(y);
    D3DMATRIX t;
    t.m[0][0] = x.x; t.m[1][0] = x.y; t.m[2][0] = x.z; t.m[3][0] = -v3_dot(x, eye);
    t.m[0][1] = y.x; t.m[1][1] = y.y; t.m[2][1] = y.z; t.m[3][1] = -v3_dot(y, eye);
    t.m[0][2] = z.x; t.m[1][2] = z.y; t.m[2][2] = z.z; t.m[3][2] = -v3_dot(z, eye);
    t.m[0][3] = 0;   t.m[1][3] = 0;   t.m[2][3] = 0;   t.m[3][3] = 1;
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXMatrixPerspectiveFovLH, 5) {   // (out, fovy, aspect, zn, zf)
    float fovy = F(1), aspect = F(2), zn = F(3), zf = F(4);
    D3DMATRIX t; ident(&t);
    t.m[0][0] = 1.0f / (aspect * (float)tan(fovy / 2.0f));
    t.m[1][1] = 1.0f / (float)tan(fovy / 2.0f);
    t.m[2][2] = zf / (zf - zn);
    t.m[2][3] = 1.0f;
    t.m[3][2] = (zf * zn) / (zn - zf);
    t.m[3][3] = 0.0f;
    return put_mat(a[0], &t);
}
HLE(d3dx9_36, D3DXVec3Normalize, 2) {
    V3 r = v3_norm(*(V3 *)G(a[1]));
    *(V3 *)G(a[0]) = r; return a[0];
}

static V4 xform4(const V3 *v, const D3DMATRIX *m) {
    return (V4){m->m[0][0] * v->x + m->m[1][0] * v->y + m->m[2][0] * v->z + m->m[3][0],
                m->m[0][1] * v->x + m->m[1][1] * v->y + m->m[2][1] * v->z + m->m[3][1],
                m->m[0][2] * v->x + m->m[1][2] * v->y + m->m[2][2] * v->z + m->m[3][2],
                m->m[0][3] * v->x + m->m[1][3] * v->y + m->m[2][3] * v->z + m->m[3][3]};
}
static V3 xform_coord(const V3 *v, const D3DMATRIX *m) {
    V4 r = xform4(v, m);   // D3DX divides by w without checking for 0
    return (V3){r.x / r.w, r.y / r.w, r.z / r.w};
}
HLE(d3dx9_36, D3DXVec3Transform, 3) {   // (D3DXVECTOR4 *out, v, m)
    V4 r = xform4(G(a[1]), G(a[2]));
    *(V4 *)G(a[0]) = r; return a[0];
}
HLE(d3dx9_36, D3DXVec3TransformCoord, 3) {
    V3 r = xform_coord(G(a[1]), G(a[2]));
    *(V3 *)G(a[0]) = r; return a[0];
}
HLE(d3dx9_36, D3DXVec3TransformArray, 6) {   // (V4 *out, outstride, V3 *v, vstride, m, n); strides in bytes
    const D3DMATRIX m = *(D3DMATRIX *)G(a[4]);
    for (u32 i = 0; i < a[5]; i++) {
        V4 r = xform4(G(a[2] + i * a[3]), &m);
        *(V4 *)G(a[0] + i * a[1]) = r;
    }
    return a[0];
}
HLE(d3dx9_36, D3DXVec3TransformCoordArray, 6) {
    const D3DMATRIX m = *(D3DMATRIX *)G(a[4]);
    for (u32 i = 0; i < a[5]; i++) {
        V3 r = xform_coord(G(a[2] + i * a[3]), &m);
        *(V3 *)G(a[0] + i * a[1]) = r;
    }
    return a[0];
}

// ---- resource / effect creation: log, then stop (renderer not designed yet) -------------------------
static void hex16(char *out, u32 p, u32 n) {
    out[0] = 0;
    if (!p) { strcpy(out, "(null)"); return; }
    for (u32 i = 0; i < 16 && i < n; i++) sprintf(out + strlen(out), "%02x ", GU8(p + i));
    strcat(out, " |");
    for (u32 i = 0; i < 16 && i < n; i++) { u8 c = GU8(p + i); sprintf(out + strlen(out), "%c", c >= 32 && c < 127 ? c : '.'); }
    strcat(out, "|");
}

#define D3DX_DEFAULT 0xFFFFFFFFu
HLE(d3dx9_36, D3DXCreateTexture, 8) {   // (dev, w, h, levels, usage, fmt, pool, ppTex)
    GFX_ENTER("D3DXCreateTexture");
    u32 w = a[1], h = a[2], levels = a[3], fmt = a[5];
    if (!a[7]) return D3DERR_INVALIDCALL;
    if (!w || w == D3DX_DEFAULT) w = 256;   // D3DXCheckTextureRequirements defaults
    if (!h || h == D3DX_DEFAULT) h = 256;
    if (levels == D3DX_DEFAULT) levels = 0;
    if (fmt == D3DFMT_UNKNOWN || fmt == D3DX_DEFAULT) fmt = D3DFMT_A8R8G8B8;
    gfx_check_thread("D3DXCreateTexture");
    int id = gfx_tex_new(w, h, levels, a[4], fmt, a[6], 1);
    if (id < 0) return D3DERR_INVALIDCALL;
    GU32(a[7]) = gfx_texs[id].obj;
    static int n_ct_log;
    if (n_ct_log++ < 40)
        LOG("D3DXCreateTexture(%ux%u levels=%u usage=%x fmt=%u pool=%u) -> #%u %08x from %08x", w, h, gfx_texs[id].levels, a[4], fmt,
        a[6], gfx_texs[id].serial, GU32(a[7]), a[-1]);
    return D3D_OK;
}
// D3DXFillTexture: calls the guest's  void WINAPI fn(D3DXVECTOR4 *out, const D3DXVECTOR2 *texcoord,
// const D3DXVECTOR2 *texelsize, void *data)  for every texel of every level (texcoord = texel centre).
HLE(d3dx9_36, D3DXFillTexture, 3) {   // (pTexture, pFunction, pData)
    GFX_ENTER("D3DXFillTexture");
    int id = gfx_tex_id(a[0]);
    gfx_tex *t = &gfx_texs[id];
    float *tmp = galloc(32);   // out[4], uv[2], size[2]
    u32 g_out = GA(tmp), g_uv = g_out + 16, g_sz = g_out + 24;
    u32 bpp = gfx_format(t->fmt)->bpp;
    if (gfx_format(t->fmt)->compressed) DIE("D3DXFillTexture on a compressed texture");
    for (u32 l = 0; l < t->levels; l++) {
        u32 w = gfx_mipdim(t->w, l), hh = gfx_mipdim(t->h, l), pitch = gfx_level_pitch(t->fmt, w);
        u8 *m = gfx_tex_mem(id, l);
        tmp[6] = 1.0f / w; tmp[7] = 1.0f / hh;
        for (u32 y = 0; y < hh; y++)
            for (u32 x = 0; x < w; x++) {
                tmp[4] = (x + 0.5f) / w; tmp[5] = (y + 0.5f) / hh;
                tmp[0] = tmp[1] = tmp[2] = tmp[3] = 0;
                guest_call(a[1], 4, g_out, g_uv, g_sz, a[2]);
                gfx_pack(t->fmt, m + y * pitch + x * bpp, tmp);
            }
        gfx_tex_changed(id, l);
    }
    gfree(tmp);
    LOG("D3DXFillTexture(#%u %ux%u fmt=%u levels=%u fn=%08x) from %08x", t->serial, t->w, t->h, t->fmt, t->levels, a[1], a[-1]);
    return D3D_OK;
}
typedef struct { u32 Width, Height, Depth, MipLevels, Format, ResourceType, ImageFileFormat; } D3DXIMAGE_INFO;
#define D3DXIFF_BMP 0
#define D3DXIFF_JPG 1
#define D3DXIFF_PNG 3
#define D3DXIFF_DDS 4
static void fill_image_info(u32 p, const img_info *ii) {
    if (!p) return;
    *(D3DXIMAGE_INFO *)G(p) = (D3DXIMAGE_INFO){ii->w, ii->h, 1, 1, ii->d3dfmt, D3DRTYPE_TEXTURE, ii->container == IMG_PNG ? D3DXIFF_PNG : ii->container == IMG_DDS ? D3DXIFF_DDS : ii->container == IMG_JPG ? D3DXIFF_JPG : D3DXIFF_BMP};
    if (ii->container == IMG_DDS) ((D3DXIMAGE_INFO *)G(p))->MipLevels = ii->dds_levels;
}
HLE(d3dx9_36, D3DXGetImageInfoFromFileInMemory, 3) {   // (data, size, info)
    img_info ii;
    if (!a[0] || !img_info_get(G(a[0]), a[1], &ii)) {
        char h[96]; hex16(h, a[0], a[1]);
        DIE("D3DXGetImageInfoFromFileInMemory: unsupported image container (size %u) from %08x: %s", a[1], a[-1], h);
    }
    fill_image_info(a[2], &ii);
    return D3D_OK;
}
#define D3DX_DEFAULT_NONPOW2 0xFFFFFFFEu
#define D3DX_FROM_FILE 0xFFFFFFFDu
#define D3DX_FILTER_NONE 1u
static u32 pow2_up(u32 v) { u32 p = 1; while (p < v) p <<= 1; return p; }
// DDS: the file's texels are copied unchanged, so only exact size / same format requests are supported.
static u32 create_from_dds(u32 *a, img_info *ii) {
    GFX_ENTER("D3DXCreateTextureFromFileInMemoryEx");
    u32 w = a[3], h = a[4], levels = a[5], fmt = a[7];
    // same size rules as the other containers: 0 / D3DX_DEFAULT round the file size up to a power of two
    if (!w || w == D3DX_DEFAULT) w = pow2_up(ii->w); else if (w == D3DX_DEFAULT_NONPOW2 || w == D3DX_FROM_FILE) w = ii->w;
    if (!h || h == D3DX_DEFAULT) h = pow2_up(ii->h); else if (h == D3DX_DEFAULT_NONPOW2 || h == D3DX_FROM_FILE) h = ii->h;
    if (fmt == D3DFMT_UNKNOWN || fmt == D3DX_DEFAULT || fmt == D3DX_FROM_FILE) fmt = ii->d3dfmt;
    if (levels == D3DX_FROM_FILE || levels == D3DX_DEFAULT || levels == 0) levels = ii->dds_levels;
    // a larger texture is only supported with D3DX_FILTER_NONE (image copied to the top-left corner, rest zero)
    // and one level
    int padded = (w != ii->w || h != ii->h) && w >= ii->w && h >= ii->h && (a[9] & 0xff) == 1 && levels == 1;
    if ((!padded && (w != ii->w || h != ii->h)) || fmt != ii->d3dfmt || levels > ii->dds_levels || !gfx_format(fmt) || a[11])
        DIE("D3DXCreateTextureFromFileInMemoryEx: DDS %ux%u fmt=%x levels=%u -> %ux%u fmt=%x levels=%u key=%08x not implemented",
            ii->w, ii->h, ii->d3dfmt, ii->dds_levels, w, h, fmt, levels, a[11]);
    int id = gfx_tex_new(w, h, levels, a[6], fmt, a[8], 1);
    if (id < 0) return D3DERR_INVALIDCALL;
    gfx_tex *t = &gfx_texs[id];
    u32 off = ii->dds_off;
    for (u32 l = 0; l < t->levels; l++) {
        u32 fw = gfx_mipdim(ii->w, l), fh = gfx_mipdim(ii->h, l);
        u32 sz = gfx_level_size(fmt, fw, fh);
        if (off + sz > a[2]) DIE("D3DXCreateTextureFromFileInMemoryEx: DDS truncated");
        u8 *dst = gfx_tex_mem(id, l);
        if (padded) {
            u32 dp = gfx_level_pitch(fmt, w), sp = gfx_level_pitch(fmt, fw);
            u32 rows = gfx_format(fmt)->compressed ? (fh + 3) / 4 : fh;
            memset(dst, 0, gfx_level_size(fmt, w, h));
            for (u32 r = 0; r < rows; r++) memcpy(dst + r * dp, (u8 *)G(a[1]) + off + r * sp, sp);
            // A compressed image whose size is not a multiple of 4 (arcade mode has a 333x34 DXT4 one) ends in
            // partial blocks; what the file holds past the image's edge is arbitrary. The texture must be transparent
            // black there, so those blocks are decoded, cleared outside the image and encoded again. Whole blocks
            // stay exactly as they are in the file.
            if (gfx_format(fmt)->compressed && ((fw & 3) || (fh & 3))) {
                u32 aw = (fw + 3) & ~3u, ah = (fh + 3) & ~3u, bb = gfx_format(fmt)->bpp;
                u8 *tmp = malloc((size_t)aw * ah * 4);
                gfx_dxt_decode(fmt, dst, dp, aw, ah, tmp, aw * 4);
                for (u32 y = 0; y < ah; y++)
                    for (u32 x = (y < fh ? fw : 0); x < aw; x++) memset(tmp + ((size_t)y * aw + x) * 4, 0, 4);
                if (fw & 3) gfx_dxt_encode(fmt, tmp + (aw - 4) * 4, aw * 4, 4, ah, dst + (aw / 4 - 1) * bb, dp);
                if (fh & 3) gfx_dxt_encode(fmt, tmp + (size_t)(ah - 4) * aw * 4, aw * 4, aw, 4, dst + (ah / 4 - 1) * dp, dp);
                free(tmp);
            }
        } else memcpy(dst, (u8 *)G(a[1]) + off, sz);
        off += sz;
        gfx_tex_changed(id, l);
    }
    fill_image_info(a[12], ii);
    if (a[13]) DIE("D3DXCreateTextureFromFileInMemoryEx: palette output not implemented");
    GU32(a[14]) = t->obj;
    LOG("D3DXCreateTextureFromFileInMemoryEx: %ux%u DDS fmt=%x levels=%u (asked %ux%u levels %u filter %x) -> #%u pool=%u from %08x",
        w, h, fmt, t->levels, a[3], a[4], a[5], a[9], t->serial, a[8], a[-1]);
    if (getenv("MBAA_DUMP_TEX") && gfx_format(fmt)->compressed) {
        u8 *dec = malloc((size_t)w * h * 4);
        gfx_dxt_decode(fmt, gfx_tex_mem(id, 0), gfx_level_pitch(fmt, w), w, h, dec, w * 4);
        char n[64]; snprintf(n, sizeof n, "tex_%04u.png", t->serial); gfx_dump_bgra_png(n, dec, w, h, w * 4);
        free(dec);
    }
    return D3D_OK;
}
HLE(d3dx9_36, D3DXCreateTextureFromFileInMemoryEx, 15) {
    GFX_ENTER("D3DXCreateTextureFromFileInMemoryEx");
    // (dev, data, size, w, h, levels, usage, fmt, pool, filter, mipfilter, colorkey, srcinfo, palette, ppTex)
    u32 w = a[3], h = a[4], levels = a[5], fmt = a[7], filter = a[9], key = a[11];
    img_info ii;
    if (a[1] && img_info_get(G(a[1]), a[2], &ii) && ii.container == IMG_DDS) return create_from_dds(a, &ii);
    u8 *px = a[1] ? img_decode_bgra(G(a[1]), a[2], &ii) : NULL;
    if (!px) {
        char hx[96]; hex16(hx, a[1], a[2]);
        DIE("D3DXCreateTextureFromFileInMemoryEx: cannot decode image (size %u) from %08x: %s", a[2], a[-1], hx);
    }
    // D3DX: 0 / D3DX_DEFAULT = file size rounded up to a power of two; D3DX_DEFAULT_NONPOW2 / FROM_FILE = exact
    if (!w || w == D3DX_DEFAULT) w = pow2_up(ii.w); else if (w == D3DX_DEFAULT_NONPOW2 || w == D3DX_FROM_FILE) w = ii.w;
    if (!h || h == D3DX_DEFAULT) h = pow2_up(ii.h); else if (h == D3DX_DEFAULT_NONPOW2 || h == D3DX_FROM_FILE) h = ii.h;
    if (levels == D3DX_FROM_FILE) levels = 1; else if (levels == D3DX_DEFAULT) levels = 0;
    if (fmt == D3DFMT_UNKNOWN || fmt == D3DX_DEFAULT || fmt == D3DX_FROM_FILE) {
        fmt = ii.d3dfmt;
        if (fmt == D3DFMT_P8) fmt = D3DFMT_A8R8G8B8;   // D3DX picks the closest texture format the device has
        else if (fmt == D3DFMT_R8G8B8) fmt = D3DFMT_X8R8G8B8;
    }
    if ((filter & 0xff) != D3DX_FILTER_NONE && (w != ii.w || h != ii.h)) DIE("D3DXCreateTextureFromFileInMemoryEx: scaling filter %x not implemented", filter);
    int id = gfx_tex_new(w, h, levels, a[6], fmt, a[8], 1);
    if (id < 0) { free(px); return D3DERR_INVALIDCALL; }
    gfx_tex *t = &gfx_texs[id];
    if (t->levels > 1) DIE("D3DXCreateTextureFromFileInMemoryEx: mip generation (%u levels) not implemented", t->levels);
    u8 *m = gfx_tex_mem(id, 0);
    u32 pitch = gfx_level_pitch(fmt, w), bpp = gfx_format(fmt)->bpp;
    for (u32 y = 0; y < ii.h && y < h; y++)   // D3DX_FILTER_NONE: copied to the top-left corner, rest stays 0
        for (u32 x = 0; x < ii.w && x < w; x++) {
            u8 *s = px + ((size_t)y * ii.w + x) * 4;
            u32 argb = (u32)s[3] << 24 | s[2] << 16 | s[1] << 8 | s[0];
            if (key && argb == key) memset(s, 0, 4);   // colour key -> transparent black
            if (fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8) memcpy(m + y * pitch + x * 4, s, 4);
            else { float c[4] = {s[2] / 255.0f, s[1] / 255.0f, s[0] / 255.0f, s[3] / 255.0f}; gfx_pack(fmt, m + y * pitch + x * bpp, c); }
        }
    free(px);
    gfx_tex_changed(id, 0);
    fill_image_info(a[12], &ii);
    if (a[13]) DIE("D3DXCreateTextureFromFileInMemoryEx: palette output not implemented");
    GU32(a[14]) = t->obj;
    LOG("D3DXCreateTextureFromFileInMemoryEx: %ux%u %s (type %u, file fmt %u) -> #%u %ux%u fmt=%u pool=%u filter=%x key=%08x from %08x",
        ii.w, ii.h, ii.container == IMG_PNG ? "PNG" : ii.container == IMG_JPG ? "JPG" : "BMP", ii.png_ctype, ii.d3dfmt, t->serial, w, h, fmt, a[8], filter, key, a[-1]);
    if (getenv("MBAA_DUMP_TEX")) { char n[64]; snprintf(n, sizeof n, "tex_%04u.png", t->serial); gfx_dump_bgra_png(n, m, w, h, pitch); }
    return D3D_OK;
}
// D3DXLoadSurfaceFromSurface: CPU copy with format conversion (render targets are read back / written with
// glTexSubImage2D). Implemented: D3DX_FILTER_NONE / POINT (nearest) when sizes differ, any filter when the
// rect sizes are equal (all D3DX filters are the identity then; dithering ignored), optional colour key.
static int is_rt(gfx_surf *s) { return s->kind == SURF_TEXLEVEL && (gfx_texs[s->tex].usage & D3DUSAGE_RENDERTARGET); }
HLE(d3dx9_36, D3DXLoadSurfaceFromSurface, 8) {   // (dst, dstpal, dstrect, src, srcpal, srcrect, filter, colorkey)
    GFX_ENTER("D3DXLoadSurfaceFromSurface");
    gfx_surf *d = gfx_surf_of(a[0]), *s = gfx_surf_of(a[3]);
    if (!d || !s) return D3DERR_INVALIDCALL;
    RECT9 dr = a[2] ? *(RECT9 *)G(a[2]) : (RECT9){0, 0, (i32)d->w, (i32)d->h};
    RECT9 sr = a[5] ? *(RECT9 *)G(a[5]) : (RECT9){0, 0, (i32)s->w, (i32)s->h};
    u32 filter = a[6], key = a[7];
    i32 dw = dr.right - dr.left, dh = dr.bottom - dr.top, sw = sr.right - sr.left, sh = sr.bottom - sr.top;
    static int nlog;
    if (nlog++ < 32)
        LOG("D3DXLoadSurfaceFromSurface: %ux%u fmt=%u%s rect(%d,%d %dx%d) <- %ux%u fmt=%u%s rect(%d,%d %dx%d) filter=%x key=%08x from %08x",
            d->w, d->h, d->fmt, is_rt(d) ? " RT" : "", dr.left, dr.top, dw, dh, s->w, s->h, s->fmt, is_rt(s) ? " RT" : "",
            sr.left, sr.top, sw, sh, filter, key, a[-1]);
    if ((a[1] || a[4]) && (d->fmt == D3DFMT_P8 || s->fmt == D3DFMT_P8)) DIE("D3DXLoadSurfaceFromSurface: palettised formats not implemented");
    // (palettes passed with non-palettised formats are ignored, as D3DX does)
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return D3DERR_INVALIDCALL;
    if ((dw != sw || dh != sh) && (filter & 0xff) != 1 && (filter & 0xff) != 2)
        DIE("D3DXLoadSurfaceFromSurface: scaling %dx%d -> %dx%d with filter %x not implemented", sw, sh, dw, dh, filter);
    if (is_rt(s) && is_rt(d) && !key) {
        gfx_stretch(s, &sr, d, &dr, 0);
        return D3D_OK;
    }
    // source pixels
    u32 spitch; const u8 *sp = gfx_surf_mem(s, &spitch);
    u8 *tmp = NULL;
    u32 sfmt = s->fmt;
    if (!sp) {
        if (!is_rt(s)) DIE("D3DXLoadSurfaceFromSurface: unreadable source surface");
        spitch = s->w * 4;
        tmp = malloc((size_t)spitch * s->h);
        gfx_surf_read_rt(s, tmp, spitch);
        sp = tmp; sfmt = D3DFMT_A8R8G8B8;   // (X8 sources: alpha forced below)
    }
    static int dxt_slow = -1;   // MBAA_DXT_SLOW=1: test aid, sends block copies through decode + re-encode
    if (dxt_slow < 0) { dxt_slow = getenv("MBAA_DXT_SLOW") != NULL; }
    static u32 n_blockcopy, n_reenc;
    if (gfx_format(d->fmt)->compressed && ((dxt_slow ? n_reenc++ : n_blockcopy++) == 0)) LOG("D3DXLoadSurfaceFromSurface: first copy into a compressed texture (%s)", dxt_slow ? "forced re-encode" : "normal");
    if (!dxt_slow && gfx_format(sfmt)->compressed && sfmt == d->fmt && dw == sw && dh == sh && !key &&
        !((dr.left | dr.top | sr.left | sr.top) & 3) && (!(dw & 3) || dr.left + dw == (i32)d->w) && (!(dh & 3) || dr.top + dh == (i32)d->h)) {
        // same compressed format, block-aligned, no scaling: copy 4x4 blocks
        u32 dpitch; u8 *dp = gfx_surf_mem(d, &dpitch);
        if (!dp) DIE("D3DXLoadSurfaceFromSurface: unwritable compressed destination");
        u32 bsz = gfx_format(sfmt)->bpp;
        for (i32 by = 0; by < (dh + 3) / 4; by++)
            memcpy(dp + (dr.top / 4 + by) * dpitch + (dr.left / 4) * bsz, sp + (sr.top / 4 + by) * spitch + (sr.left / 4) * bsz, ((dw + 3) / 4) * bsz);
        gfx_surf_touched(d);
        free(tmp);
        return D3D_OK;
    }
    if (gfx_format(sfmt)->compressed) {
        // decode the blocks the source rectangle touches to BGRA, then convert like any other source
        // (sprite sheets are cut into many small pieces: decoding the whole sheet per piece took seconds on the console)
        i32 x0 = sr.left & ~3, y0 = sr.top & ~3;
        i32 x1 = (sr.right + 3) & ~3, y1 = (sr.bottom + 3) & ~3;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (i32)s->w) x1 = (i32)s->w;
        if (y1 > (i32)s->h) y1 = (i32)s->h;
        u32 aw = (u32)(x1 - x0), ah = (u32)(y1 - y0);
        u8 *dec = malloc((size_t)aw * 4 * ah);
        gfx_dxt_decode(sfmt, sp + (y0 / 4) * spitch + (x0 / 4) * gfx_format(sfmt)->bpp, spitch, aw, ah, dec, aw * 4);
        free(tmp); tmp = dec; sp = dec; spitch = aw * 4; sfmt = D3DFMT_A8R8G8B8;
        sr.left -= x0; sr.right -= x0; sr.top -= y0; sr.bottom -= y0;
    }
    u32 dpitch; u8 *dp = gfx_surf_mem(d, &dpitch);
    if (!dp && is_rt(d) && dw == sw && dh == sh && !key && (sfmt == D3DFMT_A8R8G8B8 || sfmt == D3DFMT_X8R8G8B8) &&
        (d->fmt == D3DFMT_X8R8G8B8 || (d->fmt == D3DFMT_A8R8G8B8 && sfmt == D3DFMT_A8R8G8B8))) {
        // 32-bit pixels to a 32-bit render target of the same size: upload the source rows as they are. The game does
        // this with every movie picture (1024x512); the per-pixel loop below took 38 ms a call on the console. An X8
        // target is sampled with alpha 1 whatever is stored, so the source's fourth byte does not matter there.
        gfx_units_invalidate();
        glBindTexture(GL_TEXTURE_2D, gfx_tex_gl(d->tex));
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(spitch / 4));
        glTexSubImage2D(GL_TEXTURE_2D, d->level, dr.left, dr.top, dw, dh, GL_BGRA, GL_UNSIGNED_BYTE, sp + sr.top * spitch + sr.left * 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        free(tmp);
        return D3D_OK;
    }
    u8 *dtmp = NULL, *cbuf = NULL, *cdst = NULL;
    u32 dfmt = d->fmt, cpitch = 0, caw = 0, cah = 0;
    if (dp && gfx_format(dfmt)->compressed) {
        // Pixels into a DXT texture that are not a plain block copy (rare; seen once, during match loading): decode the
        // blocks the rectangle touches, write into those, encode them again below.
        static int once;
        if (!once++) LOG("D3DXLoadSurfaceFromSurface: re-encoding into a compressed texture (%ux%u fmt %x rect(%d,%d %dx%d) <- %ux%u fmt %u (%u%s) rect(%d,%d %dx%d) filter %x key %x from %08x)",
            d->w, d->h, d->fmt, dr.left, dr.top, dw, dh, s->w, s->h, sfmt, s->fmt, is_rt(s) ? " RT" : "", sr.left, sr.top, sw, sh, filter, key, a[-1]);
        i32 x0 = dr.left & ~3, y0 = dr.top & ~3, x1 = (dr.right + 3) & ~3, y1 = (dr.bottom + 3) & ~3;
        if (x0 < 0 || y0 < 0 || x1 > (i32)((d->w + 3) & ~3u) || y1 > (i32)((d->h + 3) & ~3u)) { free(tmp); return D3DERR_INVALIDCALL; }
        caw = (u32)(x1 - x0); cah = (u32)(y1 - y0); cpitch = dpitch;
        cdst = dp + (y0 / 4) * dpitch + (x0 / 4) * gfx_format(dfmt)->bpp;
        cbuf = malloc((size_t)caw * 4 * cah);
        gfx_dxt_decode(dfmt, cdst, cpitch, caw, cah, cbuf, caw * 4);
        dpitch = caw * 4; dp = cbuf - (ptrdiff_t)y0 * dpitch - (ptrdiff_t)x0 * 4; dfmt = D3DFMT_A8R8G8B8;
    }
    if (!dp) {
        if (!is_rt(d)) DIE("D3DXLoadSurfaceFromSurface: unwritable destination surface");
        dpitch = dw * 4; dtmp = malloc((size_t)dpitch * dh); dp = dtmp - dr.top * dpitch - dr.left * 4; dfmt = D3DFMT_A8R8G8B8;
    }
    u32 sb = gfx_format(sfmt)->bpp, db = gfx_format(dfmt)->bpp;
    int x8 = s->fmt == D3DFMT_X8R8G8B8;
    if (sfmt == dfmt && dw == sw && dh == sh && !key && !(x8 && d->fmt != D3DFMT_X8R8G8B8) && !gfx_format(sfmt)->compressed) {
        // same format and size, nothing to convert (the game's sprite cache does this constantly): copy rows
        for (i32 y = 0; y < dh; y++)
            memcpy(dp + (dr.top + y) * dpitch + dr.left * db, sp + (sr.top + y) * spitch + sr.left * sb, (size_t)dw * sb);
        goto converted;
    }
    for (i32 y = 0; y < dh; y++)
        for (i32 x = 0; x < dw; x++) {
            i32 sx = sr.left + (i32)((i64)x * sw / dw), sy = sr.top + (i32)((i64)y * sh / dh);
            float c[4];
            gfx_unpack(sfmt, sp + sy * spitch + sx * sb, c);
            if (x8) c[3] = 1;
            if (key) {
                u32 argb = (u32)(c[3] * 255 + 0.5f) << 24 | (u32)(c[0] * 255 + 0.5f) << 16 | (u32)(c[1] * 255 + 0.5f) << 8 | (u32)(c[2] * 255 + 0.5f);
                if (argb == key) c[0] = c[1] = c[2] = c[3] = 0;
            }
            gfx_pack(dfmt, dp + (dr.top + y) * dpitch + (dr.left + x) * db, c);
        }
converted:
    if (cbuf) { gfx_dxt_encode(d->fmt, cbuf, caw * 4, caw, cah, cdst, cpitch); free(cbuf); }
    if (dtmp) {
        gfx_tex *t = &gfx_texs[d->tex];
        gfx_units_invalidate();
        glBindTexture(GL_TEXTURE_2D, gfx_tex_gl(d->tex));
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexSubImage2D(GL_TEXTURE_2D, d->level, dr.left, dr.top, dw, dh, GL_BGRA, GL_UNSIGNED_BYTE, dtmp);
        glBindTexture(GL_TEXTURE_2D, 0);
        free(dtmp);
    } else gfx_surf_touched(d);
    free(tmp);
    return D3D_OK;
}
HLE(d3dx9_36, D3DXSaveSurfaceToFileA, 5) {
    GFX_ENTER("D3DXSaveSurfaceToFileA");
    LOG("D3DXSaveSurfaceToFileA(file=\"%s\" fmt=%u src=%x pal=%x rect=%x) from %08x", a[0] ? GS(a[0]) : "", a[1], a[2], a[3], a[4], a[-1]);
    // the game's screenshot function: nothing is written (no files from the port into the game directory)
    return D3D_OK;
}
// ID3DXFont: object exists so the game can use it; DrawTextA draws nothing (logs each distinct string once)
// and returns the height the text would take.
extern const hle_entry d3dx_font_vt[];
extern const int d3dx_font_vt_n;
static i32 font_height = 12;
HLE(d3dx9_36, D3DXCreateFontA, 12) {
    GFX_ENTER("D3DXCreateFontA");
    LOG("D3DXCreateFontA(dev=%x height=%d width=%u weight=%u miplevels=%u italic=%u charset=%u precision=%u quality=%u "
        "pitchfamily=%x out=%x) from %08x", a[0], (i32)a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[11], a[-1]);
    if (!a[11]) return D3DERR_INVALIDCALL;
    font_height = (i32)a[1] < 0 ? -(i32)a[1] : (i32)a[1];
    GU32(a[11]) = GA(com_new_(d3dx_font_vt, d3dx_font_vt_n, sizeof(gobj)));
    return D3D_OK;
}
#define ID3DXFont_AddRef com_AddRef
#define ID3DXFont_Release com_Release_keep
static u32 ID3DXFont_OnLostDevice(u32 *a) { GFX_ENTER("ID3DXFont_OnLostDevice"); return D3D_OK; }
static u32 ID3DXFont_OnResetDevice(u32 *a) { GFX_ENTER("ID3DXFont_OnResetDevice"); return D3D_OK; }
static u32 ID3DXFont_DrawTextA(u32 *a) { GFX_ENTER("ID3DXFont_DrawTextA");   // (pSprite, pString, Count, pRect, Format, Color)
    char buf[256] = "";
    if (a[2]) { i32 n = (i32)a[3]; if (n < 0 || n > 255) n = 255; snprintf(buf, sizeof buf, "%.*s", n, GS(a[2])); }
    static u32 hashes[256]; static int nh;
    u32 h = 2166136261u; for (char *c = buf; *c; c++) h = (h ^ (u8)*c) * 16777619u;
    int seen = 0; for (int i = 0; i < nh; i++) if (hashes[i] == h) seen = 1;
    if (!seen && nh < 256) { hashes[nh++] = h; LOG("ID3DXFont::DrawTextA (not drawn) fmt=%x color=%08x \"%s\"", a[5], a[6], buf); }
    int lines = 1; for (char *c = buf; *c; c++) if (*c == '\n') lines++;
    if (a[4] && (a[5] & 0x400 /*DT_CALCRECT*/)) {
        RECT9 *r = G(a[4]); r->right = r->left + (i32)strlen(buf) * (font_height / 2); r->bottom = r->top + lines * font_height;
    }
    return (u32)(lines * font_height);
}

const hle_entry d3dx_font_vt[] = {   // vtable: ID3DXFont
    METHOD_TODO(ID3DXFont, QueryInterface, 3), IMPL(ID3DXFont, AddRef, 1),
    IMPL(ID3DXFont, Release, 1), METHOD_TODO(ID3DXFont, GetDevice, 2),
    METHOD_TODO(ID3DXFont, GetDescA, 2), METHOD_TODO(ID3DXFont, GetDescW, 2),
    METHOD_TODO(ID3DXFont, GetTextMetricsA, 2), METHOD_TODO(ID3DXFont, GetTextMetricsW, 2),
    METHOD_TODO(ID3DXFont, GetDC, 1), METHOD_TODO(ID3DXFont, GetGlyphData, 5),
    METHOD_TODO(ID3DXFont, PreloadCharacters, 3), METHOD_TODO(ID3DXFont, PreloadGlyphs, 3),
    METHOD_TODO(ID3DXFont, PreloadTextA, 3), METHOD_TODO(ID3DXFont, PreloadTextW, 3),
    IMPL(ID3DXFont, DrawTextA, 7), METHOD_TODO(ID3DXFont, DrawTextW, 7),
    IMPL(ID3DXFont, OnLostDevice, 1), IMPL(ID3DXFont, OnResetDevice, 1),
};
const int d3dx_font_vt_n = sizeof(d3dx_font_vt) / sizeof(d3dx_font_vt[0]);

const hle_entry d3dx_sprite_vt[] = {   // vtable: ID3DXSprite
    METHOD_TODO(ID3DXSprite, QueryInterface, 3), METHOD_TODO(ID3DXSprite, AddRef, 1),
    METHOD_TODO(ID3DXSprite, Release, 1), METHOD_TODO(ID3DXSprite, GetDevice, 2),
    METHOD_TODO(ID3DXSprite, GetTransform, 2), METHOD_TODO(ID3DXSprite, SetTransform, 2),
    METHOD_TODO(ID3DXSprite, SetWorldViewRH, 3), METHOD_TODO(ID3DXSprite, SetWorldViewLH, 3),
    METHOD_TODO(ID3DXSprite, Begin, 2), METHOD_TODO(ID3DXSprite, Draw, 6), METHOD_TODO(ID3DXSprite, Flush, 1),
    METHOD_TODO(ID3DXSprite, End, 1), METHOD_TODO(ID3DXSprite, OnLostDevice, 1),
    METHOD_TODO(ID3DXSprite, OnResetDevice, 1),
};
const int d3dx_sprite_vt_n = sizeof(d3dx_sprite_vt) / sizeof(d3dx_sprite_vt[0]);

const hle_entry d3dx_buffer_vt[] = {   // vtable: ID3DXBuffer
    METHOD_TODO(ID3DXBuffer, QueryInterface, 3), METHOD_TODO(ID3DXBuffer, AddRef, 1),
    METHOD_TODO(ID3DXBuffer, Release, 1), METHOD_TODO(ID3DXBuffer, GetBufferPointer, 1),
    METHOD_TODO(ID3DXBuffer, GetBufferSize, 1),
};
const int d3dx_buffer_vt_n = sizeof(d3dx_buffer_vt) / sizeof(d3dx_buffer_vt[0]);

const hle_entry d3dx_line_vt[] = {   // vtable: ID3DXLine
    METHOD_TODO(ID3DXLine, QueryInterface, 3), METHOD_TODO(ID3DXLine, AddRef, 1),
    METHOD_TODO(ID3DXLine, Release, 1), METHOD_TODO(ID3DXLine, GetDevice, 2), METHOD_TODO(ID3DXLine, Begin, 1),
    METHOD_TODO(ID3DXLine, Draw, 4), METHOD_TODO(ID3DXLine, DrawTransform, 5),
    METHOD_TODO(ID3DXLine, SetPattern, 2), METHOD_TODO(ID3DXLine, GetPattern, 1),
    METHOD_TODO(ID3DXLine, SetPatternScale, 2), METHOD_TODO(ID3DXLine, GetPatternScale, 1),
    METHOD_TODO(ID3DXLine, SetWidth, 2), METHOD_TODO(ID3DXLine, GetWidth, 1),
    METHOD_TODO(ID3DXLine, SetAntialias, 2), METHOD_TODO(ID3DXLine, GetAntialias, 1),
    METHOD_TODO(ID3DXLine, SetGLLines, 2), METHOD_TODO(ID3DXLine, GetGLLines, 1),
    METHOD_TODO(ID3DXLine, End, 1), METHOD_TODO(ID3DXLine, OnLostDevice, 1),
    METHOD_TODO(ID3DXLine, OnResetDevice, 1),
};
const int d3dx_line_vt_n = sizeof(d3dx_line_vt) / sizeof(d3dx_line_vt[0]);

