// Checks the movie player's colour conversion (runtime/movie.c, movie_yuv_to_bgrx):
//   1. against the formula it documents, value for value - on aarch64 this is the NEON code against plain C;
//   2. against pl_mpeg's own conversion, which uses more precise arithmetic: differences must stay small.
//
//   gcc -O2 -Iruntime tools/test_yuv.c runtime/movie.c -lm -lpthread -o test_yuv && ./test_yuv
// For the NEON path without a Switch: cross-compile with aarch64-linux-gnu-gcc -static and run under qemu-aarch64.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "movie.h"
#include "pl_mpeg.h"

void dsound_source(void (*fn)(void *, float *, int), void *user, int add) { (void)fn; (void)user; (void)add; }

static u8 clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (u8)v; }
static u32 rnd_state = 12345;
static u32 rnd(void) { rnd_state = rnd_state * 1664525u + 1013904223u; return rnd_state >> 8; }

int main(void) {
    enum { W = 640, H = 480, PW = 640, CW = 320 };
    u8 *y = malloc(PW * H), *cb = malloc(CW * H / 2), *cr = malloc(CW * H / 2);
    u8 *got = malloc(W * H * 4), *plm = malloc(W * H * 4);
    int bad = 0, worst = 0, worst_legal = 0;
    for (int pass = 0; pass < 3; pass++) {   // 0: any byte values, 1: video range only, 2: extremes
        for (int i = 0; i < PW * H; i++) y[i] = pass == 0 ? rnd() : pass == 1 ? 16 + rnd() % 220 : (rnd() & 1 ? 255 : 0);
        for (int i = 0; i < CW * H / 2; i++) {
            cb[i] = pass == 0 ? rnd() : pass == 1 ? 16 + rnd() % 225 : (rnd() & 1 ? 255 : 0);
            cr[i] = pass == 0 ? rnd() : pass == 1 ? 16 + rnd() % 225 : (rnd() & 1 ? 255 : 0);
        }
        memset(got, 0, W * H * 4); memset(plm, 255, W * H * 4);
        movie_yuv_to_bgrx(y, PW, cb, cr, CW, got, W, H);
        plm_frame_t f = {0, W, H, {PW, H, y}, {CW, H / 2, cr}, {CW, H / 2, cb}};
        plm_frame_to_bgra(&f, plm, W * 4);
        for (int row = 0; row < H; row++)
            for (int x = 0; x < W; x++) {
                int u = cb[(row >> 1) * CW + (x >> 1)] - 128, v = cr[(row >> 1) * CW + (x >> 1)] - 128, yy = (y[row * PW + x] - 16) * 75;
                u8 want[4] = {clamp8(((yy >> 1) + ((u * 129) >> 1)) >> 5), clamp8((yy - (u * 25 + v * 52)) >> 6), clamp8((yy + v * 102) >> 6), 255};
                const u8 *g = got + (row * W + x) * 4, *p = plm + (row * W + x) * 4;
                if (memcmp(g, want, 4)) { if (bad++ < 5) printf("pass %d (%d,%d): got %d %d %d %d, formula gives %d %d %d %d\n", pass, x, row, g[0], g[1], g[2], g[3], want[0], want[1], want[2], want[3]); }
                for (int c = 0; c < 3; c++) {
                    int d = abs(g[c] - p[c]);
                    if (d > worst) worst = d;
                    if (pass == 1 && d > worst_legal) worst_legal = d;
                }
            }
    }
    printf("%s: %d of %d pixels differ from the formula; largest difference from pl_mpeg's conversion: %d levels (%d for video-range input)\n",
#ifdef __aarch64__
           "NEON",
#else
           "plain C",
#endif
           bad, 3 * W * H, worst, worst_legal);
    return bad || worst_legal > 3;
}
