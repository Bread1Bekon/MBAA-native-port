// Image file decoders for D3DXCreateTextureFromFileInMemoryEx / D3DXGetImageInfoFromFileInMemory.
// Only what the game's data uses: PNG (self-contained inflate; zlib is not in the 32-bit sysroot), BMP,
// baseline JPEG, DDS (DXTn data passed through).
// Output is always 32-bit BGRA (D3DFMT_A8R8G8B8 memory order), rows top first.
#include "gfx_image.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

// ---- inflate (RFC 1951) ------------------------------------------------------------------------------
typedef struct { const u8 *p, *end; u32 bits, nbits; int err; } bitin;
static u32 getbits(bitin *b, u32 n) {
    while (b->nbits < n) {
        if (b->p >= b->end) { b->err = 1; return 0; }
        b->bits |= (u32)*b->p++ << b->nbits; b->nbits += 8;
    }
    u32 v = b->bits & ((1u << n) - 1);
    b->bits >>= n; b->nbits -= n;
    return v;
}
typedef struct { u16 count[16], sym[288]; } huff;
static void huff_build(huff *h, const u8 *len, u32 n) {
    u16 offs[16];
    memset(h->count, 0, sizeof h->count);
    for (u32 i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (u32 i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (u16)i;
}
static int huff_decode(bitin *b, const huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= (int)getbits(b, 1);
        int count = h->count[len];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count; first += count; first <<= 1; code <<= 1;
        if (b->err) return -1;
    }
    b->err = 1;
    return -1;
}
static const u16 len_base[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const u8 len_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const u16 dist_base[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                4097, 6145, 8193, 12289, 16385, 24577};
static const u8 dist_extra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// raw deflate stream -> out (size outn); returns bytes written or -1
static long inflate_raw(const u8 *in, size_t inn, u8 *out, size_t outn) {
    bitin b = {in, in + inn, 0, 0, 0};
    size_t o = 0;
    int last;
    do {
        last = (int)getbits(&b, 1);
        u32 type = getbits(&b, 2);
        if (type == 0) {
            b.bits = 0; b.nbits = 0;
            if (b.end - b.p < 4) return -1;
            u32 len = b.p[0] | b.p[1] << 8;
            b.p += 4;
            if ((size_t)(b.end - b.p) < len || outn - o < len) return -1;
            memcpy(out + o, b.p, len); b.p += len; o += len;
            continue;
        }
        huff lit, dist;
        if (type == 1) {
            u8 l[288];
            for (int i = 0; i < 144; i++) l[i] = 8;
            for (int i = 144; i < 256; i++) l[i] = 9;
            for (int i = 256; i < 280; i++) l[i] = 7;
            for (int i = 280; i < 288; i++) l[i] = 8;
            huff_build(&lit, l, 288);
            for (int i = 0; i < 30; i++) l[i] = 5;
            huff_build(&dist, l, 30);
        } else if (type == 2) {
            u32 hlit = getbits(&b, 5) + 257, hdist = getbits(&b, 5) + 1, hclen = getbits(&b, 4) + 4;
            static const u8 ord[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            u8 cl[19] = {0}, l[320] = {0};
            for (u32 i = 0; i < hclen; i++) cl[ord[i]] = (u8)getbits(&b, 3);
            huff clh; huff_build(&clh, cl, 19);
            for (u32 i = 0; i < hlit + hdist;) {
                int sym = huff_decode(&b, &clh);
                if (sym < 0) return -1;
                if (sym < 16) l[i++] = (u8)sym;
                else {
                    u8 v = 0; u32 rep;
                    if (sym == 16) { if (!i) return -1; v = l[i - 1]; rep = 3 + getbits(&b, 2); }
                    else if (sym == 17) rep = 3 + getbits(&b, 3);
                    else rep = 11 + getbits(&b, 7);
                    if (i + rep > hlit + hdist) return -1;
                    while (rep--) l[i++] = v;
                }
            }
            huff_build(&lit, l, hlit);
            huff_build(&dist, l + hlit, hdist);
        } else return -1;
        for (;;) {
            int sym = huff_decode(&b, &lit);
            if (sym < 0 || b.err) return -1;
            if (sym < 256) { if (o >= outn) return -1; out[o++] = (u8)sym; continue; }
            if (sym == 256) break;
            sym -= 257;
            if (sym >= 29) return -1;
            u32 len = len_base[sym] + getbits(&b, len_extra[sym]);
            int ds = huff_decode(&b, &dist);
            if (ds < 0 || ds >= 30) return -1;
            u32 d = dist_base[ds] + getbits(&b, dist_extra[ds]);
            if (d > o || outn - o < len) return -1;
            for (u32 i = 0; i < len; i++, o++) out[o] = out[o - d];
        }
        if (b.err) return -1;
    } while (!last);
    return (long)o;
}

// ---- PNG ---------------------------------------------------------------------------------------------
static u32 rd32be(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static int png_header(const u8 *d, size_t n, img_info *info) {
    if (n < 33 || memcmp(d, "\x89PNG\r\n\x1a\n", 8) || memcmp(d + 12, "IHDR", 4)) return 0;
    info->w = rd32be(d + 16); info->h = rd32be(d + 20);
    info->png_depth = d[24]; info->png_ctype = d[25]; info->png_interlace = d[28];
    int alpha = info->png_ctype == 4 || info->png_ctype == 6;
    // tRNS anywhere before IDAT also means alpha
    for (size_t p = 8; p + 8 <= n;) {
        u32 len = rd32be(d + p);
        if (!memcmp(d + p + 4, "tRNS", 4)) alpha = 1;
        if (!memcmp(d + p + 4, "IDAT", 4)) break;
        p += 12 + (size_t)len;
    }
    info->has_alpha = alpha;
    info->container = IMG_PNG;
    // what D3DX reports as the file's format
    if (info->png_ctype == 3) info->d3dfmt = D3DFMT_P8;
    else if (info->png_ctype == 0) info->d3dfmt = D3DFMT_L8;
    else if (info->png_ctype == 4) info->d3dfmt = D3DFMT_A8L8;
    else info->d3dfmt = alpha ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8;
    return 1;
}

static u8 paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (u8)(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

static u8 *png_decode(const u8 *d, size_t n, img_info *info) {
    if (info->png_interlace) { LOG("png: interlaced PNG not implemented"); return NULL; }
    u32 w = info->w, h = info->h, depth = info->png_depth, ct = info->png_ctype;
    int chans = ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : ct == 6 ? 4 : 0;
    if (!chans || (depth != 8 && !(depth < 8 && (ct == 0 || ct == 3)))) { LOG("png: colour type %u depth %u not implemented", ct, depth); return NULL; }
    u8 pal[256][4]; memset(pal, 255, sizeof pal);
    int trns_gray = -1; int trns_rgb[3] = {-1, -1, -1};
    size_t zn = 0, zcap = n; u8 *z = malloc(zcap);
    for (size_t p = 8; p + 12 <= n;) {
        u32 len = rd32be(d + p); const u8 *c = d + p + 8; const char *t = (const char *)d + p + 4;
        if (p + 12 + (size_t)len > n) break;
        if (!memcmp(t, "PLTE", 4)) for (u32 i = 0; i < len / 3 && i < 256; i++) { pal[i][0] = c[i * 3]; pal[i][1] = c[i * 3 + 1]; pal[i][2] = c[i * 3 + 2]; }
        else if (!memcmp(t, "tRNS", 4)) {
            if (ct == 3) for (u32 i = 0; i < len && i < 256; i++) pal[i][3] = c[i];
            else if (ct == 0 && len >= 2) trns_gray = c[0] << 8 | c[1];
            else if (ct == 2 && len >= 6) for (int k = 0; k < 3; k++) trns_rgb[k] = c[k * 2] << 8 | c[k * 2 + 1];
        } else if (!memcmp(t, "IDAT", 4)) { memcpy(z + zn, c, len); zn += len; }
        else if (!memcmp(t, "IEND", 4)) break;
        p += 12 + (size_t)len;
    }
    size_t stride = ((size_t)w * chans * depth + 7) / 8, rawn = (stride + 1) * h;
    u8 *raw = malloc(rawn);
    long got = zn > 2 ? inflate_raw(z + 2, zn - 2, raw, rawn) : -1;   // skip the zlib header
    free(z);
    if (got != (long)rawn) { LOG("png: inflate failed (%ld of %zu bytes)", got, rawn); free(raw); return NULL; }
    // unfilter in place
    size_t bpp = (chans * depth + 7) / 8;
    u8 *prev = NULL;
    for (u32 y = 0; y < h; y++) {
        u8 *row = raw + y * (stride + 1), f = row[0], *cur = row + 1;
        for (size_t i = 0; i < stride; i++) {
            int a = i >= bpp ? cur[i - bpp] : 0, b = prev ? prev[i] : 0, c = prev && i >= bpp ? prev[i - bpp] : 0;
            switch (f) {
            case 0: break;
            case 1: cur[i] += a; break;
            case 2: cur[i] += b; break;
            case 3: cur[i] += (a + b) / 2; break;
            case 4: cur[i] += paeth(a, b, c); break;
            default: LOG("png: bad filter %u", f); free(raw); return NULL;
            }
        }
        prev = cur;
    }
    u8 *out = malloc((size_t)w * h * 4);
    for (u32 y = 0; y < h; y++) {
        const u8 *s = raw + y * (stride + 1) + 1;
        u8 *o = out + (size_t)y * w * 4;
        for (u32 x = 0; x < w; x++, o += 4) {
            u32 r, g, b, al = 255;
            if (depth < 8) {
                u32 v = (s[x * depth / 8] >> (8 - depth - (x * depth) % 8)) & ((1u << depth) - 1);
                if (ct == 3) { r = pal[v][0]; g = pal[v][1]; b = pal[v][2]; al = pal[v][3]; }
                else { r = g = b = v * 255 / ((1u << depth) - 1); if ((int)v == trns_gray) al = 0; }
            } else switch (ct) {
            case 0: r = g = b = s[x]; if ((int)s[x] == trns_gray) al = 0; break;
            case 2:
                r = s[x * 3]; g = s[x * 3 + 1]; b = s[x * 3 + 2];
                if ((int)r == trns_rgb[0] && (int)g == trns_rgb[1] && (int)b == trns_rgb[2]) al = 0;
                break;
            case 3: r = pal[s[x]][0]; g = pal[s[x]][1]; b = pal[s[x]][2]; al = pal[s[x]][3]; break;
            case 4: r = g = b = s[x * 2]; al = s[x * 2 + 1]; break;
            default: r = s[x * 4]; g = s[x * 4 + 1]; b = s[x * 4 + 2]; al = s[x * 4 + 3]; break;
            }
            o[0] = (u8)b; o[1] = (u8)g; o[2] = (u8)r; o[3] = (u8)al;
        }
    }
    free(raw);
    return out;
}

// ---- BMP (uncompressed 24/32-bit, BITMAPINFOHEADER) --------------------------------------------------
static u32 rd32le(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static int bmp_header(const u8 *d, size_t n, img_info *info) {
    if (n < 54 || d[0] != 'B' || d[1] != 'M' || rd32le(d + 14) < 40) return 0;
    i32 w = (i32)rd32le(d + 18), h = (i32)rd32le(d + 22);
    u32 bpp = d[28] | d[29] << 8, comp = rd32le(d + 30);
    info->container = IMG_BMP;
    info->w = (u32)w; info->h = (u32)(h < 0 ? -h : h);
    info->bmp_topdown = h < 0; info->bmp_bpp = bpp; info->bmp_comp = comp; info->bmp_off = rd32le(d + 10);
    info->d3dfmt = bpp == 24 ? D3DFMT_R8G8B8 : bpp == 32 ? D3DFMT_X8R8G8B8 : bpp == 8 ? D3DFMT_P8 : D3DFMT_UNKNOWN;
    info->bmp_hdr = rd32le(d + 14); info->bmp_ncolors = rd32le(d + 46);
    return 1;
}
static u8 *bmp_decode(const u8 *d, size_t n, img_info *ii) {
    if (ii->bmp_comp != 0 || (ii->bmp_bpp != 24 && ii->bmp_bpp != 32 && ii->bmp_bpp != 8)) { LOG("bmp: %u bpp compression %u not implemented", ii->bmp_bpp, ii->bmp_comp); return NULL; }
    u32 bytes = ii->bmp_bpp / 8, stride = (ii->w * bytes + 3) & ~3u;
    if (ii->bmp_off + (size_t)stride * ii->h > n) { LOG("bmp: truncated"); return NULL; }
    u8 *out = malloc((size_t)ii->w * ii->h * 4);
    for (u32 y = 0; y < ii->h; y++) {
        const u8 *s = d + ii->bmp_off + (size_t)stride * (ii->bmp_topdown ? y : ii->h - 1 - y);
        u8 *o = out + (size_t)y * ii->w * 4;
        if (bytes == 1) {   // palette entries are B, G, R, reserved
            const u8 *pal = d + 14 + ii->bmp_hdr;
            u32 nc = ii->bmp_ncolors ? ii->bmp_ncolors : 256;
            for (u32 x = 0; x < ii->w; x++, o += 4) {
                u32 i = s[x];
                if (i >= nc || pal + i * 4 + 4 > d + n) { o[0] = o[1] = o[2] = 0; }
                else { o[0] = pal[i * 4]; o[1] = pal[i * 4 + 1]; o[2] = pal[i * 4 + 2]; }
                o[3] = 255;
            }
        } else
            for (u32 x = 0; x < ii->w; x++, o += 4, s += bytes) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 255; }
    }
    return out;
}

// ---- DDS (header only: the texel data is used as is) ------------------------------------------------
static int dds_header(const u8 *d, size_t n, img_info *info) {
    if (n < 128 || memcmp(d, "DDS ", 4) || rd32le(d + 4) != 124) return 0;
    u32 flags = rd32le(d + 8), pfflags = rd32le(d + 80), fourcc = rd32le(d + 84), bits = rd32le(d + 88);
    info->container = IMG_DDS;
    info->h = rd32le(d + 12); info->w = rd32le(d + 16);
    info->dds_levels = (flags & 0x20000) && rd32le(d + 28) ? rd32le(d + 28) : 1;
    info->dds_off = 128;
    if (pfflags & 4 /*DDPF_FOURCC*/) info->d3dfmt = fourcc;   // D3DFMT_DXTn are the FourCCs
    else if ((pfflags & 0x40 /*DDPF_RGB*/) && bits == 32)
        info->d3dfmt = (pfflags & 1 /*ALPHAPIXELS*/) ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8;
    else info->d3dfmt = D3DFMT_UNKNOWN;
    if ((pfflags & 0x40) && bits == 32 && (rd32le(d + 92) != 0xff0000 || rd32le(d + 96) != 0xff00 || rd32le(d + 100) != 0xff))
        info->d3dfmt = D3DFMT_UNKNOWN;
    return 1;
}

// ---- JPEG (baseline / extended sequential Huffman, 1 or 3 components) --------------------------------
typedef struct { u8 bits[17]; u8 val[256]; int mincode[17], maxcode[18], valptr[17]; } jhuff;
typedef struct {
    const u8 *p, *end;
    u32 bitbuf; int bitcnt; int marker_hit;
    u16 q[4][64];
    jhuff dc[4], ac[4];
    struct { int id, h, v, tq, td, ta, pred; u8 *plane; int pw, ph; } c[3];
    int nc, w, h, hmax, vmax, restart;
} jdec;
static const u8 jzz[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
                           35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
static void jhuff_build(jhuff *t) {
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        t->valptr[l] = k; t->mincode[l] = code;
        code += t->bits[l]; k += t->bits[l];
        t->maxcode[l] = t->bits[l] ? code - 1 : -1;
        code <<= 1;
    }
    t->maxcode[17] = 0x7fffffff;
}
static int jbit(jdec *j) {
    if (!j->bitcnt) {
        u8 b = 0;
        if (!j->marker_hit && j->p < j->end) {
            b = *j->p++;
            if (b == 0xff) {
                u8 n = j->p < j->end ? *j->p : 0;
                if (n == 0) j->p++;
                else { j->marker_hit = 1; j->p--; b = 0; }
            }
        }
        j->bitbuf = b; j->bitcnt = 8;
    }
    j->bitcnt--;
    return (j->bitbuf >> j->bitcnt) & 1;
}
static int jbits(jdec *j, int n) { int v = 0; while (n--) v = v << 1 | jbit(j); return v; }
static int jdecode(jdec *j, const jhuff *t) {
    int code = 0;
    for (int l = 1; l <= 16; l++) {
        code = code << 1 | jbit(j);
        if (t->maxcode[l] >= 0 && code <= t->maxcode[l]) return t->val[t->valptr[l] + code - t->mincode[l]];
    }
    return -1;
}
static int jextend(int v, int t) { return t && v < (1 << (t - 1)) ? v - (1 << t) + 1 : v; }
static void jidct(const int *in, u8 *out, int stride) {
    static float cs[8][8]; static int init;
    if (!init) {
        for (int x = 0; x < 8; x++) for (int u = 0; u < 8; u++) cs[x][u] = (u ? 1.0f : 0.70710678f) * cosf((2 * x + 1) * u * 3.14159265f / 16);
        init = 1;
    }
    float tmp[64];
    for (int y = 0; y < 8; y++)          // rows of coefficients (v index) -> horizontal pass
        for (int x = 0; x < 8; x++) { float s = 0; for (int u = 0; u < 8; u++) s += cs[x][u] * in[y * 8 + u]; tmp[y * 8 + x] = s; }
    for (int x = 0; x < 8; x++)
        for (int y = 0; y < 8; y++) {
            float s = 0; for (int v = 0; v < 8; v++) s += cs[y][v] * tmp[v * 8 + x];
            int r = (int)lrintf(s / 4 + 128);
            out[y * stride + x] = (u8)(r < 0 ? 0 : r > 255 ? 255 : r);
        }
}
static u8 *jpeg_decode(const u8 *d, size_t n, img_info *info) {
    jdec *j = calloc(1, sizeof *j);
    const u8 *p = d + 2, *end = d + n;
    u8 *out = NULL;
    int sof = 0;
    while (p + 4 <= end) {
        if (p[0] != 0xff) { LOG("jpeg: bad marker"); goto fail; }
        u8 m = p[1];
        if (m == 0xff) { p++; continue; }
        if (m == 0xd8 || (m >= 0xd0 && m <= 0xd7)) { p += 2; continue; }
        if (m == 0xd9) break;
        u32 len = p[2] << 8 | p[3];
        const u8 *s = p + 4, *se = p + 2 + len;
        if (se > end) { LOG("jpeg: truncated"); goto fail; }
        if (m == 0xdb) {
            while (s < se) { int pq = s[0] >> 4, tq = s[0] & 3; s++; for (int i = 0; i < 64; i++) { j->q[tq][jzz[i]] = pq ? (u16)(s[0] << 8 | s[1]) : s[0]; s += pq ? 2 : 1; } }
        } else if (m == 0xc4) {
            while (s < se) {
                int tc = s[0] >> 4, th = s[0] & 3; s++;
                jhuff *t = tc ? &j->ac[th] : &j->dc[th];
                int tot = 0; for (int i = 1; i <= 16; i++) { t->bits[i] = s[i - 1]; tot += s[i - 1]; }
                s += 16; memcpy(t->val, s, tot > 256 ? 256 : tot); s += tot;
                jhuff_build(t);
            }
        } else if (m == 0xc0 || m == 0xc1) {
            sof = 1;
            if (s[0] != 8) { LOG("jpeg: %u-bit samples not implemented", s[0]); goto fail; }
            j->h = s[1] << 8 | s[2]; j->w = s[3] << 8 | s[4]; j->nc = s[5];
            if (j->nc != 1 && j->nc != 3) { LOG("jpeg: %d components not implemented", j->nc); goto fail; }
            for (int i = 0; i < j->nc; i++) {
                j->c[i].id = s[6 + i * 3]; j->c[i].h = s[7 + i * 3] >> 4; j->c[i].v = s[7 + i * 3] & 15; j->c[i].tq = s[8 + i * 3] & 3;
                if (j->c[i].h > j->hmax) j->hmax = j->c[i].h;
                if (j->c[i].v > j->vmax) j->vmax = j->c[i].v;
            }
        } else if (m >= 0xc2 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
            LOG("jpeg: SOF%d (progressive/lossless/arithmetic) not implemented", m - 0xc0); goto fail;
        } else if (m == 0xdd) {
            j->restart = s[0] << 8 | s[1];
        } else if (m == 0xda) {
            if (!sof) goto fail;
            int ns = s[0];
            if (ns != j->nc) { LOG("jpeg: non-interleaved scans not implemented"); goto fail; }
            for (int i = 0; i < ns; i++) {
                int id = s[1 + i * 2];
                for (int k = 0; k < j->nc; k++) if (j->c[k].id == id) { j->c[k].td = s[2 + i * 2] >> 4; j->c[k].ta = s[2 + i * 2] & 3; }
            }
            int mcuw = 8 * j->hmax, mcuh = 8 * j->vmax, mx = (j->w + mcuw - 1) / mcuw, my = (j->h + mcuh - 1) / mcuh;
            for (int k = 0; k < j->nc; k++) {
                j->c[k].pw = mx * j->c[k].h * 8; j->c[k].ph = my * j->c[k].v * 8;
                j->c[k].plane = calloc(1, (size_t)j->c[k].pw * j->c[k].ph);
            }
            j->p = se; j->end = end;
            int mcus = 0;
            for (int yy = 0; yy < my; yy++)
                for (int xx = 0; xx < mx; xx++) {
                    if (j->restart && mcus && mcus % j->restart == 0) {
                        // byte-align, expect RSTn
                        j->bitcnt = 0; j->marker_hit = 0;
                        while (j->p + 1 < end && !(j->p[0] == 0xff && j->p[1] >= 0xd0 && j->p[1] <= 0xd7)) j->p++;
                        if (j->p + 1 < end) j->p += 2;
                        for (int k = 0; k < j->nc; k++) j->c[k].pred = 0;
                    }
                    mcus++;
                    for (int k = 0; k < j->nc; k++)
                        for (int by = 0; by < j->c[k].v; by++)
                            for (int bx = 0; bx < j->c[k].h; bx++) {
                                int blk[64] = {0};
                                int t = jdecode(j, &j->dc[j->c[k].td]);
                                if (t < 0) { LOG("jpeg: bad DC code"); goto fail; }
                                j->c[k].pred += jextend(jbits(j, t), t);
                                blk[0] = j->c[k].pred * j->q[j->c[k].tq][0];
                                for (int i = 1; i < 64;) {
                                    int rs = jdecode(j, &j->ac[j->c[k].ta]);
                                    if (rs < 0) { LOG("jpeg: bad AC code"); goto fail; }
                                    int r = rs >> 4, sz = rs & 15;
                                    if (!sz) { if (r == 15) { i += 16; continue; } break; }
                                    i += r;
                                    if (i > 63) break;
                                    blk[jzz[i]] = jextend(jbits(j, sz), sz) * j->q[j->c[k].tq][jzz[i]];
                                    i++;
                                }
                                int px = (xx * j->c[k].h + bx) * 8, py = (yy * j->c[k].v + by) * 8;
                                jidct(blk, j->c[k].plane + (size_t)py * j->c[k].pw + px, j->c[k].pw);
                            }
                }
            break;   // single scan
        }
        p = se;
    }
    if (!j->c[0].plane) { LOG("jpeg: no image data"); goto fail; }
    out = malloc((size_t)j->w * j->h * 4);
    for (int y = 0; y < j->h; y++)
        for (int x = 0; x < j->w; x++) {
            u8 *o = out + ((size_t)y * j->w + x) * 4;
            float Y = j->c[0].plane[(size_t)(y * j->c[0].v / j->vmax) * j->c[0].pw + x * j->c[0].h / j->hmax];
            if (j->nc == 1) { o[0] = o[1] = o[2] = (u8)Y; o[3] = 255; continue; }
            float cb = j->c[1].plane[(size_t)(y * j->c[1].v / j->vmax) * j->c[1].pw + x * j->c[1].h / j->hmax] - 128.0f;
            float cr = j->c[2].plane[(size_t)(y * j->c[2].v / j->vmax) * j->c[2].pw + x * j->c[2].h / j->hmax] - 128.0f;
            float r = Y + 1.402f * cr, g = Y - 0.344136f * cb - 0.714136f * cr, b = Y + 1.772f * cb;
            o[2] = (u8)(r < 0 ? 0 : r > 255 ? 255 : r + 0.5f); o[1] = (u8)(g < 0 ? 0 : g > 255 ? 255 : g + 0.5f);
            o[0] = (u8)(b < 0 ? 0 : b > 255 ? 255 : b + 0.5f); o[3] = 255;
        }
fail:
    for (int k = 0; k < 3; k++) free(j->c[k].plane);
    free(j);
    (void)info;
    return out;
}
static int jpeg_header(const u8 *d, size_t n, img_info *info) {
    if (n < 4 || d[0] != 0xff || d[1] != 0xd8) return 0;
    for (const u8 *p = d + 2; p + 9 < d + n;) {
        if (p[0] != 0xff) return 0;
        u8 m = p[1];
        if (m == 0xff) { p++; continue; }
        u32 len = p[2] << 8 | p[3];
        if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
            info->container = IMG_JPG;
            info->h = p[5] << 8 | p[6]; info->w = p[7] << 8 | p[8];
            info->d3dfmt = D3DFMT_X8R8G8B8;
            return 1;
        }
        p += 2 + len;
    }
    return 0;
}

int img_info_get(const u8 *d, size_t n, img_info *info) {
    memset(info, 0, sizeof *info);
    if (dds_header(d, n, info)) return 1;
    if (png_header(d, n, info)) return 1;
    if (bmp_header(d, n, info)) return 1;
    if (jpeg_header(d, n, info)) return 1;
    return 0;
}
u8 *img_decode_bgra(const u8 *d, size_t n, img_info *info) {
    if (!img_info_get(d, n, info)) return NULL;
    if (info->container == IMG_PNG) return png_decode(d, n, info);
    if (info->container == IMG_BMP) return bmp_decode(d, n, info);
    if (info->container == IMG_JPG) return jpeg_decode(d, n, info);
    return NULL;
}

