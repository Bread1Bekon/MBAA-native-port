// Image file decoding for D3DX (gfx_image.c).
#pragma once
#include "d3d9_types.h"

enum { IMG_NONE, IMG_PNG, IMG_BMP, IMG_DDS, IMG_JPG };   // values are not D3DXIMAGE_FILEFORMAT
typedef struct {
    int container;          // IMG_*
    u32 w, h;
    u32 d3dfmt;             // the format D3DX reports for the file (D3DXIMAGE_INFO.Format)
    int has_alpha;
    u32 png_depth, png_ctype, png_interlace;
    u32 dds_levels, dds_off;   // DDS: texel data of level 0.. follows at dds_off in d3dfmt layout
    u32 bmp_bpp, bmp_comp, bmp_off, bmp_hdr, bmp_ncolors; int bmp_topdown;
} img_info;

int img_info_get(const u8 *data, size_t n, img_info *info);           // 0 if the container is not supported
u8 *img_decode_bgra(const u8 *data, size_t n, img_info *info);        // malloc'd w*h*4 BGRA, top row first; NULL on failure (and for DDS)
