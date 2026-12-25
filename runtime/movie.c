// MPEG-1 movie player: the game's three movies (opening, title background, versus background) are MPEG-1 video,
// two of them in a program stream with MP2 sound, one a bare video stream. Decoding is pl_mpeg.
//
// One thread per open movie decodes against a wall clock: it keeps the picture that belongs to the current
// position in `front` (BGRX, top row first) and keeps the sound decoded AUDIO_LEAD seconds ahead in a FIFO that
// the DirectSound mixer drains through dsound_source(). The game only ever asks "give me the current picture"
// (ISampleGrabber::GetCurrentBuffer), so pictures that come too late are simply never shown.
//
// Falling behind: decoding 640x480 at 60 pictures a second is close to what one Switch core can do. Two thirds of
// the pictures are B pictures, which nothing else refers to; when the decoder is more than LATE_SKIP behind the
// clock it drops those undecoded until it has caught up (sound is never dropped).
#define _GNU_SOURCE
#pragma GCC optimize("O3")
#include "movie.h"
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#define PL_MPEG_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "pl_mpeg.h"
#pragma GCC diagnostic pop

// hle_dsound.c: fn adds `frames` stereo float frames at 44100 Hz to acc; called from the mixer.
typedef void (*dsound_source_fn)(void *user, float *acc, int frames);
void dsound_source(dsound_source_fn fn, void *user, int add);
#define OUT_RATE 44100

#define AUDIO_LEAD 0.20      // seconds of sound kept decoded ahead of the clock
#define LATE_SKIP  0.050     // drop B pictures when the next picture is this late
#define LATE_KEEP  0.010     // ... until it is no more than this late

struct movie {
    plm_t *plm;                       // program stream (video + sound), or
    plm_video_t *vid;                 // bare video stream
    int w, h, has_audio, arate;
    double fps, duration;
    struct { u32 ofs, pic; } *gops; int ngops;   // bare video: where each group of pictures starts, for seeking

    pthread_t thread;
    pthread_mutex_t mtx;              // state, clock, front picture
    pthread_cond_t cv;
    int quit, state, seek_pending, ended;
    int audio_end;                    // all sound has been decoded (an empty FIFO is then not an underrun)
    void (*on_end)(void *user); void *on_end_user;
    double seek_to, base_pos;         // position when the clock last (re)started
    u64 run_t0;
    u8 *front, *back;                 // w*h*4 each
    int have_front;

    pthread_mutex_t amtx;             // sound FIFO (interleaved stereo float at arate)
    float *fifo; int fifo_cap, fifo_r, fifo_n;
    double rpos;                      // fractional read position for resampling
    float gain;

    // statistics for the log
    u32 n_shown, n_skipped, n_underrun; double late_max, dec_max, dec_sum;
};

static u64 now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + t.tv_nsec; }
static double clock_pos(movie *m) {   // with mtx held
    double p = m->state == MOVIE_RUNNING ? m->base_pos + (now_ns() - m->run_t0) / 1e9 : m->base_pos;
    return p > m->duration ? m->duration : p;
}

// ---- sound ---------------------------------------------------------------------------------------------
static void audio_source(void *user, float *acc, int frames) {
    movie *m = user;
    if (m->state != MOVIE_RUNNING) return;   // unlocked read: one mixer call early or late does not matter
    pthread_mutex_lock(&m->amtx);
    double step = (double)m->arate / OUT_RATE;
    for (int i = 0; i < frames; i++) {
        if (m->fifo_n < 2) { if (!m->audio_end) m->n_underrun++; break; }
        const float *a = &m->fifo[2 * m->fifo_r], *b = &m->fifo[2 * ((m->fifo_r + 1) % m->fifo_cap)];
        float f = (float)m->rpos;
        acc[2 * i] += (a[0] + (b[0] - a[0]) * f) * m->gain;
        acc[2 * i + 1] += (a[1] + (b[1] - a[1]) * f) * m->gain;
        m->rpos += step;
        int adv = (int)m->rpos;
        if (adv > m->fifo_n - 1) adv = m->fifo_n - 1;
        m->rpos -= (int)m->rpos; m->fifo_r = (m->fifo_r + adv) % m->fifo_cap; m->fifo_n -= adv;
    }
    pthread_mutex_unlock(&m->amtx);
}
static int fifo_room(movie *m) {
    pthread_mutex_lock(&m->amtx); int n = m->fifo_cap - m->fifo_n; pthread_mutex_unlock(&m->amtx);
    return n;
}
static void fifo_push(movie *m, const float *s, int n) {
    pthread_mutex_lock(&m->amtx);
    for (int i = 0; i < n && m->fifo_n < m->fifo_cap; i++) {
        int w = (m->fifo_r + m->fifo_n) % m->fifo_cap;
        m->fifo[2 * w] = s[2 * i]; m->fifo[2 * w + 1] = s[2 * i + 1]; m->fifo_n++;
    }
    pthread_mutex_unlock(&m->amtx);
}

// ---- YCbCr 4:2:0 -> B,G,R,X ------------------------------------------------------------------------------
// pl_mpeg's own conversion takes about as long as decoding a picture does. This one uses 16-bit fixed point
// (BT.601 video range, 6 fraction bits; blue is computed at half scale so the sum stays inside 16 bits), 16 pixels
// at a time with NEON on the Switch. The C version computes exactly the same values (tools/test_yuv.c compares).
static inline u8 clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (u8)v; }
static void yuv_row_c(const u8 *y, const u8 *cb, const u8 *cr, u8 *d, int x0, int w) {
    for (int x = x0; x < w; x++) {
        int u = cb[x >> 1] - 128, v = cr[x >> 1] - 128, yy = (y[x] - 16) * 75;
        d[4 * x] = clamp8(((yy >> 1) + ((u * 129) >> 1)) >> 5);
        d[4 * x + 1] = clamp8((yy - (u * 25 + v * 52)) >> 6);
        d[4 * x + 2] = clamp8((yy + v * 102) >> 6);
        d[4 * x + 3] = 255;
    }
}
#ifdef __aarch64__
#include <arm_neon.h>
static int yuv_row_neon(const u8 *y, const u8 *cb, const u8 *cr, u8 *d, int w) {   // returns the pixels done
    const int16x8_t c128 = vdupq_n_s16(128), c16 = vdupq_n_s16(16);
    int x = 0;
    for (; x + 16 <= w; x += 16) {
        int16x8_t u = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cb + x / 2))), c128);
        int16x8_t v = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cr + x / 2))), c128);
        int16x8_t rv = vmulq_n_s16(v, 102);
        int16x8_t gv = vaddq_s16(vmulq_n_s16(u, 25), vmulq_n_s16(v, 52));
        int16x8_t bu = vshrq_n_s16(vmulq_n_s16(u, 129), 1);
        int16x8x2_t r2 = vzipq_s16(rv, rv), g2 = vzipq_s16(gv, gv), b2 = vzipq_s16(bu, bu);   // one chroma sample per two pixels
        uint8x16_t yy = vld1q_u8(y + x);
        int16x8_t y0 = vmulq_n_s16(vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(yy))), c16), 75);
        int16x8_t y1 = vmulq_n_s16(vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(yy))), c16), 75);
        uint8x16x4_t px;
        px.val[0] = vcombine_u8(vqshrun_n_s16(vaddq_s16(vshrq_n_s16(y0, 1), b2.val[0]), 5), vqshrun_n_s16(vaddq_s16(vshrq_n_s16(y1, 1), b2.val[1]), 5));
        px.val[1] = vcombine_u8(vqshrun_n_s16(vsubq_s16(y0, g2.val[0]), 6), vqshrun_n_s16(vsubq_s16(y1, g2.val[1]), 6));
        px.val[2] = vcombine_u8(vqshrun_n_s16(vaddq_s16(y0, r2.val[0]), 6), vqshrun_n_s16(vaddq_s16(y1, r2.val[1]), 6));
        px.val[3] = vdupq_n_u8(255);
        vst4q_u8(d + 4 * x, px);
    }
    return x;
}
#endif
void movie_yuv_to_bgrx(const u8 *y, int ystride, const u8 *cb, const u8 *cr, int cstride, u8 *dst, int w, int h) {
    for (int row = 0; row < h; row++) {
        const u8 *yr = y + (size_t)row * ystride, *cbr = cb + (size_t)(row >> 1) * cstride, *crr = cr + (size_t)(row >> 1) * cstride;
        u8 *d = dst + (size_t)row * w * 4;
        int done = 0;
#ifdef __aarch64__
        done = yuv_row_neon(yr, cbr, crr, d, w);
#endif
        yuv_row_c(yr, cbr, crr, d, done, w);
    }
}

// ---- decode thread ---------------------------------------------------------------------------------------
// Moves the decoder to the last point at or before t where decoding can start (an intra picture) and returns its
// media time. The caller decodes on from there; pictures before t are late and get dropped or pass in a blink.
static double decoder_seek(movie *m, double t) {
    double at = 0;
    if (m->plm) {
        if (t > 0.05) { plm_seek(m->plm, t, 0); at = plm_get_time(m->plm); }
        else plm_rewind(m->plm);
    } else {
        u32 pic = (u32)(t * m->fps); int g = 0;
        while (g + 1 < m->ngops && m->gops[g + 1].pic <= pic) g++;
        plm_video_rewind(m->vid);
        if (m->ngops && m->gops[g].pic) {
            plm_buffer_seek(m->vid->buffer, m->gops[g].ofs);
            plm_video_set_time(m->vid, m->gops[g].pic / m->fps);
            m->vid->frames_decoded = (int)m->gops[g].pic;
            at = m->gops[g].pic / m->fps;
        }
    }
    pthread_mutex_lock(&m->amtx); m->fifo_n = 0; m->rpos = 0; pthread_mutex_unlock(&m->amtx);
    return at;
}
static void *decode_thread(void *arg) {
    movie *m = arg;
#ifdef __SWITCH__
    void nx_movie_thread(void); nx_movie_thread();
#endif
    plm_video_t *vid = m->plm ? m->plm->video_decoder : m->vid;
    double vtime = 0, atime = 0;      // media time of the next picture / of the end of the decoded sound
    int video_end = 0, skipping = 0;
    int after_seek = 0;               // B pictures right after a seek refer to a picture that was not decoded
    for (;;) {
        pthread_mutex_lock(&m->mtx);
        while (!m->quit && !m->seek_pending && (m->state != MOVIE_RUNNING || (video_end && m->ended)))
            pthread_cond_wait(&m->cv, &m->mtx);
        if (m->quit) { pthread_mutex_unlock(&m->mtx); break; }
        int seek = m->seek_pending; double seek_to = m->seek_to;
        m->seek_pending = 0;
        double target = clock_pos(m);
        int running = m->state == MOVIE_RUNNING;
        pthread_mutex_unlock(&m->mtx);
        if (seek) {
            vtime = atime = decoder_seek(m, seek_to);
            video_end = 0; skipping = 0; after_seek = seek_to > 0.05; m->audio_end = 0;
            if (!running) continue;
        }

        int worked = 0;
        if (m->has_audio) {
            while (atime < target + AUDIO_LEAD && fifo_room(m) >= PLM_AUDIO_SAMPLES_PER_FRAME) {
                plm_samples_t *s = plm_decode_audio(m->plm);
                if (!s) { m->audio_end = 1; break; }
                fifo_push(m, s->interleaved, s->count);
                atime = s->time + (double)s->count / m->arate; worked = 1;
            }
        }
        if (!video_end && vtime <= target) {
            double late = target - vtime;
            if (late > LATE_SKIP) skipping = 1; else if (late < LATE_KEEP) skipping = 0;
            vid->skip_b_frames = skipping || after_seek;
            u64 t0 = now_ns();
            plm_frame_t *f = m->plm ? plm_decode_video(m->plm) : plm_video_decode(vid);
            if (!f) video_end = 1;
            else {
                vtime = f->time + 1.0 / m->fps;
                if (vid->frame_skipped && vid->picture_type == PLM_VIDEO_PICTURE_TYPE_B) m->n_skipped++;
                else {
                    after_seek = 0;
                    movie_yuv_to_bgrx(f->y.data, (int)f->y.width, f->cb.data, f->cr.data, (int)f->cb.width, m->back, m->w, m->h);
                    double dt = (now_ns() - t0) / 1e9;
                    pthread_mutex_lock(&m->mtx);
                    u8 *t = m->front; m->front = m->back; m->back = t; m->have_front = 1;
                    m->n_shown++; m->dec_sum += dt;
                    if (dt > m->dec_max) m->dec_max = dt;
                    if (late > m->late_max) m->late_max = late;
                    pthread_mutex_unlock(&m->mtx);
                }
            }
            worked = 1;
        }
        if (video_end) {   // the movie is over when the clock has run to the end as well
            pthread_mutex_lock(&m->mtx);
            int fire = !m->ended && clock_pos(m) >= m->duration - 0.5 / m->fps;
            if (fire) m->ended = 1;
            pthread_mutex_unlock(&m->mtx);
            if (fire && m->on_end) m->on_end(m->on_end_user);
        }
        if (!worked) usleep(2000);
    }
    return NULL;
}

// ---- interface -------------------------------------------------------------------------------------------
// A bare video stream carries neither its duration nor an index: count the pictures and note where each group of
// pictures starts (start codes 00 00 01 00 and 00 00 01 B8). Returns the number of pictures.
static u32 index_pictures(movie *m, const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    u8 *buf = malloc(1 << 16);
    u32 code = 0xffffffff, n = 0, pos = 0; size_t got;
    while ((got = fread(buf, 1, 1 << 16, f)) > 0)
        for (size_t i = 0; i < got; i++, pos++) {
            code = code << 8 | buf[i];
            if (code == 0x00000100) n++;
            else if (code == 0x000001B8) {
                if (!(m->ngops & 63)) m->gops = realloc(m->gops, (m->ngops + 64) * sizeof *m->gops);
                m->gops[m->ngops].ofs = pos - 3; m->gops[m->ngops++].pic = n;
            }
        }
    free(buf); fclose(f);
    return n;
}
movie *movie_open(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    u8 head[4] = {0}; size_t got = fread(head, 1, 4, f); fclose(f);
    if (got != 4 || head[0] || head[1] || head[2] != 1) return NULL;
    movie *m = calloc(1, sizeof *m);
    if (head[3] == 0xBA) {            // pack header: program stream
        m->plm = plm_create_with_filename(path);
        if (!m->plm || !plm_has_headers(m->plm) || !plm_get_num_video_streams(m->plm)) { if (m->plm) plm_destroy(m->plm); free(m); return NULL; }
        m->w = plm_get_width(m->plm); m->h = plm_get_height(m->plm); m->fps = plm_get_framerate(m->plm);
        m->duration = plm_get_duration(m->plm);
        m->has_audio = plm_get_num_audio_streams(m->plm) > 0;
        if (m->has_audio) m->arate = plm_get_samplerate(m->plm);
    } else if (head[3] == 0xB3) {     // sequence header: bare video
        m->vid = plm_video_create_with_buffer(plm_buffer_create_with_filename(path), 1);
        if (!plm_video_has_header(m->vid)) { plm_video_destroy(m->vid); free(m); return NULL; }
        m->w = plm_video_get_width(m->vid); m->h = plm_video_get_height(m->vid); m->fps = plm_video_get_framerate(m->vid);
        m->duration = index_pictures(m, path) / m->fps;
    } else { free(m); return NULL; }
    if (m->w <= 0 || m->h <= 0 || m->fps <= 0 || m->duration <= 0) { LOG("movie: %s: unusable stream (%dx%d, %.2f fps, %.2f s)", path, m->w, m->h, m->fps, m->duration); movie_close(m); return NULL; }
    m->front = malloc((size_t)m->w * m->h * 4); m->back = malloc((size_t)m->w * m->h * 4);
    memset(m->front, 0xff, (size_t)m->w * m->h * 4); memset(m->back, 0xff, (size_t)m->w * m->h * 4);
    m->gain = 1.0f;
    pthread_mutex_init(&m->mtx, NULL); pthread_mutex_init(&m->amtx, NULL); pthread_cond_init(&m->cv, NULL);
    if (m->has_audio) {
        m->fifo_cap = m->arate; m->fifo = calloc((size_t)m->fifo_cap * 2, sizeof(float));
        dsound_source(audio_source, m, 1);
    }
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 512 << 10);
    pthread_create(&m->thread, &at, decode_thread, m);
    pthread_attr_destroy(&at);
    LOG("movie: %s: %dx%d, %.2f pictures/s, %.2f s%s", path, m->w, m->h, m->fps, m->duration, m->has_audio ? ", with sound" : ", no sound");
    return m;
}
void movie_close(movie *m) {
    if (!m) return;
    if (m->front) {   // fully opened: the thread exists
        pthread_mutex_lock(&m->mtx); m->quit = 1; pthread_cond_broadcast(&m->cv); pthread_mutex_unlock(&m->mtx);
        pthread_join(m->thread, NULL);
        if (m->has_audio) dsound_source(audio_source, m, 0);
        if (m->n_shown + m->n_skipped)
            LOG("movie: closed after %u pictures shown, %u dropped; decoding took %.1f ms on average, %.1f ms at most; "
                "latest picture was %.0f ms late; sound ran dry %u times", m->n_shown, m->n_skipped,
                m->n_shown ? m->dec_sum * 1000 / m->n_shown : 0, m->dec_max * 1000, m->late_max * 1000, m->n_underrun);
    }
    if (m->plm) plm_destroy(m->plm);
    if (m->vid) plm_video_destroy(m->vid);
    free(m->front); free(m->back); free(m->fifo); free(m->gops); free(m);
}
int movie_width(const movie *m) { return m->w; }
int movie_height(const movie *m) { return m->h; }
double movie_fps(const movie *m) { return m->fps; }
double movie_duration(const movie *m) { return m->duration; }
void movie_set_state(movie *m, int state) {
    pthread_mutex_lock(&m->mtx);
    if (state != m->state) {
        m->base_pos = clock_pos(m);
        m->state = state; m->run_t0 = now_ns();
        pthread_cond_broadcast(&m->cv);
    }
    pthread_mutex_unlock(&m->mtx);
}
int movie_state(movie *m) { pthread_mutex_lock(&m->mtx); int s = m->state; pthread_mutex_unlock(&m->mtx); return s; }
double movie_position(movie *m) { pthread_mutex_lock(&m->mtx); double p = clock_pos(m); pthread_mutex_unlock(&m->mtx); return p; }
void movie_seek(movie *m, double t) {
    if (t < 0) t = 0;
    if (t > m->duration) t = m->duration;
    pthread_mutex_lock(&m->mtx);
    m->base_pos = t; m->run_t0 = now_ns();
    m->seek_pending = 1; m->seek_to = t; m->ended = 0;
    pthread_cond_broadcast(&m->cv);
    pthread_mutex_unlock(&m->mtx);
}
int movie_frame(movie *m, u8 *dst, int pitch) {
    pthread_mutex_lock(&m->mtx);
    int ok = m->have_front;
    if (ok) for (int y = 0; y < m->h; y++) memcpy(dst + (ptrdiff_t)y * pitch, m->front + (size_t)y * m->w * 4, (size_t)m->w * 4);
    pthread_mutex_unlock(&m->mtx);
    return ok;
}
void movie_on_end(movie *m, void (*fn)(void *user), void *user) {
    pthread_mutex_lock(&m->mtx); m->on_end = fn; m->on_end_user = user; pthread_mutex_unlock(&m->mtx);
}
void movie_set_volume(movie *m, i32 hdb) {
    float g = hdb <= -10000 ? 0.0f : (float)pow(10.0, hdb / 2000.0);
    pthread_mutex_lock(&m->amtx); m->gain = g > 1.0f ? 1.0f : g; pthread_mutex_unlock(&m->amtx);
}
