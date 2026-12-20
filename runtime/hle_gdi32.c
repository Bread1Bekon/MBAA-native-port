// GDI32: just enough for the game's glyph cache (0x4ef400..): CreateFontIndirectA + GetDC +
// GetTextMetricsA, then GetGlyphOutlineA(GGO_BITMAP or GGO_GRAY8_BITMAP) per Shift-JIS character.
// TODO(font): real glyph rasterisation (e.g. a bundled Japanese TTF via stb_truetype/FreeType).
// For now glyphs have plausible metrics and blank bitmaps.
#include "guest.h"

typedef struct { i32 lfHeight, lfWidth, lfEscapement, lfOrientation, lfWeight; u8 lfItalic, lfUnderline, lfStrikeOut, lfCharSet,
                 lfOutPrecision, lfClipPrecision, lfQuality, lfPitchAndFamily; char lfFaceName[32]; } LOGFONTA32;
_Static_assert(sizeof(LOGFONTA32) == 60, "LOGFONTA");

#define MAXFONT 64
#define FONT_BASE 0x50000u
#define DC_BASE 0x40000u
#define STOCK_BASE 0x70000u
static LOGFONTA32 fonts[MAXFONT]; static u8 font_used[MAXFONT];
static struct { u32 hwnd, font; } dcs[64]; static int ndcs;

static LOGFONTA32 *font_of(u32 h) { return (h >= FONT_BASE && h < FONT_BASE + MAXFONT * 4 && font_used[(h - FONT_BASE) / 4]) ? &fonts[(h - FONT_BASE) / 4] : NULL; }
static int dc_idx(u32 hdc) { return (hdc >= DC_BASE && hdc < DC_BASE + 64 * 4 && (int)((hdc - DC_BASE) / 4) < ndcs) ? (int)((hdc - DC_BASE) / 4) : -1; }
// One DC per window (like a CS_OWNDC class); user32 GetDC/BeginPaint come here.
u32 gdi_get_dc(u32 hwnd) {
    for (int i = 0; i < ndcs; i++) if (dcs[i].hwnd == hwnd) return DC_BASE + i * 4;
    if (ndcs >= 64) DIE("too many DCs");
    dcs[ndcs].hwnd = hwnd; dcs[ndcs].font = 0;
    return DC_BASE + ndcs++ * 4;
}
static int dc_font_height(u32 hdc) {
    int i = dc_idx(hdc); LOGFONTA32 *f = i >= 0 ? font_of(dcs[i].font) : NULL;
    int h = f ? (f->lfHeight < 0 ? -f->lfHeight : f->lfHeight) : 16;
    return h ? h : 16;
}

HLE(gdi32, CreateFontIndirectA, 1) {
    for (int i = 0; i < MAXFONT; i++)
        if (!font_used[i]) {
            font_used[i] = 1; fonts[i] = *(LOGFONTA32 *)G(a[0]);
            LOG("CreateFontIndirectA(\"%.32s\", height %d, weight %d, charset %u) -> %x", fonts[i].lfFaceName, fonts[i].lfHeight, fonts[i].lfWeight, fonts[i].lfCharSet, FONT_BASE + i * 4);
            return FONT_BASE + i * 4;
        }
    return 0;
}
HLE(gdi32, DeleteObject, 1) { if (font_of(a[0])) font_used[(a[0] - FONT_BASE) / 4] = 0; return 1; }
HLE(gdi32, GetStockObject, 1) { return STOCK_BASE + a[0]; }
HLE(gdi32, SelectObject, 2) {
    int i = dc_idx(a[0]); if (i < 0) return 0;
    if (font_of(a[1]) || a[1] == STOCK_BASE + 13 /*SYSTEM_FONT*/) { u32 old = dcs[i].font; dcs[i].font = a[1]; return old ? old : STOCK_BASE + 13; }
    return STOCK_BASE;   // brushes/pens/bitmaps: nothing to track
}
HLE(gdi32, GetDeviceCaps, 2) {
    switch (a[1]) {
    case 8: return 1920;    // HORZRES
    case 10: return 1080;   // VERTRES
    case 12: return 32;     // BITSPIXEL
    case 14: return 1;      // PLANES
    case 88: case 90: return 96;   // LOGPIXELSX/Y
    case 116: return 60;    // VREFRESH
    }
    return 0;
}
HLE(gdi32, GetTextMetricsA, 2) {
    int h = dc_font_height(a[0]);
    u8 *tm = G(a[1]); memset(tm, 0, 56);
    i32 *l = (i32 *)tm;
    int i = dc_idx(a[0]); LOGFONTA32 *f = i >= 0 ? font_of(dcs[i].font) : NULL;
    l[0] = h; l[1] = h * 7 / 8; l[2] = h - l[1]; l[3] = 0; l[4] = 0;   // height, ascent, descent, internal/external leading
    l[5] = h / 2; l[6] = h; l[7] = f && f->lfWeight ? f->lfWeight : 400; l[8] = 0; l[9] = l[10] = 96;
    tm[44] = 0x20; tm[45] = 0xFF; tm[46] = 0x1F; tm[47] = 0x20;   // first, last, default, break char
    tm[51] = 0x31;                                                  // pitch&family: FIXED_PITCH? no: VARIABLE|TT|MODERN
    tm[52] = f ? f->lfCharSet : 128;                                // SHIFTJIS_CHARSET
    return 1;
}
// GLYPHMETRICS: gmBlackBoxX, gmBlackBoxY, gmptGlyphOrigin{x,y}, gmCellIncX(i16), gmCellIncY(i16)
HLE(gdi32, GetGlyphOutlineA, 7) {
    u32 ch = a[1], fmt = a[2] & 0x7F; int h = dc_font_height(a[0]);
    int wide = ch > 0xFF;                         // DBCS (Shift-JIS lead+trail) = full width
    int adv = wide ? h : (h + 1) / 2;
    int blank = ch == ' ' || ch == 0x8140;        // ASCII / ideographic space
    u32 bw = blank ? 1 : (adv > 1 ? adv - 1 : 1), bh = blank ? 1 : h * 7 / 8;
    u32 *gm = G(a[3]);
    gm[0] = bw; gm[1] = bh; gm[2] = 0; gm[3] = h * 7 / 8;
    *(i16 *)&gm[4] = adv; *((i16 *)&gm[4] + 1) = 0;
    u32 pitch, size;
    switch (fmt) {
    case 0: return 1;                                         // GGO_METRICS
    case 1: pitch = ((bw + 31) / 32) * 4; break;              // GGO_BITMAP: 1bpp, DWORD-aligned rows
    case 4: case 5: case 6: pitch = (bw + 3) & ~3u; break;    // GGO_GRAY2/4/8: 1 byte per pixel
    default: return 0xFFFFFFFF;                               // outline formats: unsupported (GDI_ERROR)
    }
    size = blank ? 0 : pitch * bh;
    if (a[4] && a[5]) memset(G(a[5]), 0, a[4] < size ? a[4] : size);
    return size;
}
