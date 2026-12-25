// MPEG-1 movie player behind the DirectShow replacement (hle_dshow.c). Host side only: no guest memory.
#pragma once
#include "guest.h"

typedef struct movie movie;
enum { MOVIE_STOPPED, MOVIE_PAUSED, MOVIE_RUNNING };   // same numbers as DirectShow's FILTER_STATE

movie *movie_open(const char *host_path);              // NULL if the file is missing or not MPEG-1
void   movie_close(movie *m);
int    movie_width(const movie *m);
int    movie_height(const movie *m);
double movie_fps(const movie *m);
double movie_duration(const movie *m);                 // seconds
void   movie_set_state(movie *m, int state);
int    movie_state(movie *m);
double movie_position(movie *m);                       // seconds, stops at the duration
void   movie_seek(movie *m, double seconds);
// Copies the picture for the current position as B,G,R,X bytes. pitch may be negative (dst then points at the
// last row). Returns 0 while no picture has been decoded yet.
int    movie_frame(movie *m, u8 *dst, int pitch);
// fn is called from the decode thread (a host thread without a TEB) each time the end of the movie is reached.
void   movie_on_end(movie *m, void (*fn)(void *user), void *user);
void   movie_set_volume(movie *m, i32 hundredths_db);  // 0 = full, -10000 = silent
// Colour conversion of one decoded picture (exposed for tools/test_yuv.c). Planes may be wider than w.
void   movie_yuv_to_bgrx(const u8 *y, int ystride, const u8 *cb, const u8 *cr, int cstride, u8 *dst, int w, int h);
