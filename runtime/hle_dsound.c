// DSOUND: DirectSoundCreate8 (ord 11), DirectSoundCaptureEnumerateA (ord 7), IDirectSound8,
// IDirectSoundBuffer8 and IDirectSoundNotify, with a software mixer on one SDL audio device
// (44100 Hz stereo S16). Sample data lives in guest memory (Lock hands out pointers into it).
//
// Cursor model: the mixer consumes each playing buffer in chunks (one SDL callback). The write cursor is
// the end of what has been consumed; the play cursor moves linearly through the last consumed chunk
// over the chunk's real-time duration. Position notifications fire when the mixer consumes past the
// offset; they are signalled (kernel32!SetEvent) from a helper thread that has a TEB.
//
// Modes: normal = SDL device; MBAA_AUDIO=none or no device = a timer thread mixes into nothing so
// cursors keep advancing; dsound_manual_mix = 1 (self-test) = nothing runs until dsound_mix() is called.
#define _GNU_SOURCE
#include "platform.h"
#include "com_util.h"
#include <math.h>
#include <pthread.h>
#include <time.h>

#define DS_OK                    0u
#define DSERR_INVALIDPARAM       0x80070057u
#define DSERR_INVALIDCALL        0x88780032u
#define DSERR_BADFORMAT          0x88780064u
#define DSERR_NOINTERFACE        0x80004002u
#define DSERR_CONTROLUNAVAIL     0x8878001Eu
#define DSERR_PRIOLEVELNEEDED    0x88780046u
#define DSERR_ALREADYINITIALIZED 0x88780082u
#define DSERR_UNSUPPORTED        0x80004001u
#define DSERR_OBJECTNOTFOUND     0x88781161u
#define DSERR_BUFFERTOOSMALL     0x887800B4u
#define DSERR_OUTOFMEMORY         0x8007000Eu

#define DSBCAPS_PRIMARYBUFFER       0x00000001u
#define DSBCAPS_LOCSOFTWARE         0x00000008u
#define DSBCAPS_CTRLFREQUENCY       0x00000020u
#define DSBCAPS_CTRLPAN             0x00000040u
#define DSBCAPS_CTRLVOLUME          0x00000080u
#define DSBCAPS_CTRLPOSITIONNOTIFY  0x00000100u
#define DSBCAPS_LOCHARDWARE         0x00000004u
#define DSBPLAY_LOOPING             0x00000001u
#define DSBSTATUS_PLAYING           0x00000001u
#define DSBSTATUS_LOOPING           0x00000004u
#define DSBSTATUS_LOCSOFTWARE       0x00000008u
#define DSBLOCK_FROMWRITECURSOR     0x00000001u
#define DSBLOCK_ENTIREBUFFER        0x00000002u
#define DSBPN_OFFSETSTOP            0xFFFFFFFFu
#define DSBFREQUENCY_ORIGINAL       0u
#define DSBFREQUENCY_MIN            100u
#define DSBFREQUENCY_MAX            200000u
#define DSBSIZE_MIN                 4u
#define DSBSIZE_MAX                 0x0FFFFFFFu

#define OUT_RATE 44100

typedef struct __attribute__((packed)) {
    u16 wFormatTag, nChannels; u32 nSamplesPerSec, nAvgBytesPerSec; u16 nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX_;
typedef struct { u32 dwSize, dwFlags, dwBufferBytes, dwReserved, lpwfxFormat; WGUID guid3DAlgorithm; } DSBUFFERDESC_;
typedef struct { u32 dwSize, dwFlags, dwBufferBytes, dwUnlockTransferRate, dwPlayCpuOverhead; } DSBCAPS_;
typedef struct { u32 v[24]; } DSCAPS_;
_Static_assert(sizeof(WAVEFORMATEX_) == 18, "WAVEFORMATEX");
_Static_assert(sizeof(DSBUFFERDESC_) == 36, "DSBUFFERDESC");
_Static_assert(sizeof(DSBCAPS_) == 20, "DSBCAPS");
_Static_assert(sizeof(DSCAPS_) == 96, "DSCAPS");

static const WGUID IID_IDirectSound_ = {0x279AFA83, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
static const WGUID IID_IDirectSound8_ = {0xC50A7E93, 0xF395, 0x4834, {0x9E, 0xF6, 0x7F, 0xA9, 0x9D, 0xE5, 0x09, 0x66}};
static const WGUID IID_IDirectSoundBuffer_ = {0x279AFA85, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
static const WGUID IID_IDirectSoundBuffer8_ = {0x6825A449, 0x7524, 0x4D82, {0x92, 0x0F, 0x50, 0xE3, 0x6A, 0xB3, 0xAB, 0x1E}};
static const WGUID IID_IDirectSoundNotify_ = {0xB0210783, 0x89CD, 0x11D0, {0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16}};

// ---- host state --------------------------------------------------------------------------------------
typedef struct { u32 gmem, size; int refs; } sdata;        // sample storage shared by duplicates
typedef struct { u32 ofs, ev; } dnotify;
typedef struct {
    int used, primary;
    sdata *data;
    WAVEFORMATEX_ wfx;
    u32 flags;
    int playing, looping;
    double pos;                    // mixer read position in frames
    u32 freq;                      // 0 = format rate
    i32 volume, pan;
    float lgain, rgain;
    u32 chunk_start, chunk_bytes;  // last consumed chunk (bytes) for the play cursor
    u64 chunk_t0, chunk_dur;       // ns
    dnotify *notify; u32 nnotify;
    u32 gobj, gnotify;             // guest objects (gnotify = 0 until QueryInterface)
} dsbuf;
// The game makes one buffer per voice sample of every loaded character; a match between two tag teams (four
// characters) needs well over a thousand at once. bufs_hi = one past the highest slot ever used (what the mixer scans).
#define MAX_BUFS 8192
static dsbuf bufs[MAX_BUFS];
static int bufs_hi, bufs_used, bufs_peak;
static pthread_mutex_t mix_mtx = PTHREAD_MUTEX_INITIALIZER;
static SDL_AudioDeviceID audio_dev;
int dsound_manual_mix;             // self-test: no device, no timer thread
static u32 ds_obj, primary_rate = 22050;

typedef struct { u32 vtbl, refs, host; } ds_obj_t;
extern const hle_entry ds8_vt[], dsbuf_vt[], dsnotify_vt[];
extern const int ds8_vt_n, dsbuf_vt_n, dsnotify_vt_n;

static u64 now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + t.tv_nsec; }
static float db_to_lin(i32 hdb) { return hdb <= -10000 ? 0.0f : (float)pow(10.0, hdb / 2000.0); }
static void update_gain(dsbuf *b) {
    float v = db_to_lin(b->volume);
    b->lgain = v * (b->pan > 0 ? db_to_lin(-b->pan) : 1.0f);
    b->rgain = v * (b->pan < 0 ? db_to_lin(b->pan) : 1.0f);
}
static u32 buf_frames(const dsbuf *b) { return b->data->size / b->wfx.nBlockAlign; }

// ---- notifications (signalled from a thread with a TEB) ------------------------------------------------
static u32 nq[256]; static int nq_head, nq_tail;
static pthread_mutex_t nq_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t nq_cv = PTHREAD_COND_INITIALIZER;
static int nq_thread_started;
static const hle_entry *set_event;
static void *notify_thread(void *p) {
    teb_create_for_this_thread();
    for (;;) {
        pthread_mutex_lock(&nq_mtx);
        while (nq_head == nq_tail) pthread_cond_wait(&nq_cv, &nq_mtx);
        u32 ev = nq[nq_tail]; nq_tail = (nq_tail + 1) % 256;
        pthread_mutex_unlock(&nq_mtx);
        u32 arg[2] = {0, ev};   // arg[0] stands in for the return address slot
        set_event->fn(&arg[1]);
    }
    return NULL;
}
static void notify_push(u32 ev) {   // called with mix_mtx held
    if (dsound_manual_mix) {   // self-test: synchronous, through the same HLE entry
        if (set_event) { u32 arg[2] = {0, ev}; set_event->fn(&arg[1]); }
        return;
    }
    pthread_mutex_lock(&nq_mtx);
    if ((nq_head + 1) % 256 != nq_tail) { nq[nq_head] = ev; nq_head = (nq_head + 1) % 256; }
    pthread_cond_signal(&nq_cv);
    pthread_mutex_unlock(&nq_mtx);
}
static void fire_range(dsbuf *b, u32 from, u32 len) {   // bytes [from, from+len) consumed (may wrap)
    for (u32 i = 0; i < b->nnotify; i++) {
        u32 o = b->notify[i].ofs;
        if (o == DSBPN_OFFSETSTOP) continue;
        u32 d = (o + b->data->size - from) % b->data->size;
        if (d < len) notify_push(b->notify[i].ev);
    }
}
static void fire_stop(dsbuf *b) {
    for (u32 i = 0; i < b->nnotify; i++) if (b->notify[i].ofs == DSBPN_OFFSETSTOP) notify_push(b->notify[i].ev);
}

// ---- mixer -------------------------------------------------------------------------------------------
static inline void read_frame(const dsbuf *b, const u8 *base, u32 idx, float *l, float *r) {
    const u8 *p = base + idx * b->wfx.nBlockAlign;
    int ch = b->wfx.nChannels;
    switch (b->wfx.wBitsPerSample) {
    case 8:  *l = (p[0] - 128) / 128.0f; *r = ch > 1 ? (p[1] - 128) / 128.0f : *l; break;
    case 16: { i16 s0, s1; memcpy(&s0, p, 2); *l = s0 / 32768.0f; if (ch > 1) { memcpy(&s1, p + 2, 2); *r = s1 / 32768.0f; } else *r = *l; break; }
    case 32: { float f0, f1; memcpy(&f0, p, 4); *l = f0; if (ch > 1) { memcpy(&f1, p + 4, 4); *r = f1; } else *r = *l; break; }
    default: *l = *r = 0;
    }
}
static void mix_one(dsbuf *b, float *acc, int frames, u64 t0, u64 dur) {
    const u8 *base = G(b->data->gmem);
    u32 n = buf_frames(b), rate = b->freq ? b->freq : b->wfx.nSamplesPerSec, ba = b->wfx.nBlockAlign;
    double step = (double)rate / OUT_RATE, pos = b->pos;
    if (!n) { b->playing = 0; fire_stop(b); return; }   // shorter than one frame: nothing to play
    u32 start = (u32)pos, wraps = 0;
    int i = 0, stopped = 0;
    for (; i < frames; i++) {
        u32 idx = (u32)pos, nxt = idx + 1;
        if (nxt >= n) nxt = b->looping ? 0 : idx;
        float f = (float)(pos - idx), l0, r0, l1, r1;
        read_frame(b, base, idx, &l0, &r0);
        read_frame(b, base, nxt, &l1, &r1);
        acc[2 * i] += (l0 + (l1 - l0) * f) * b->lgain;
        acc[2 * i + 1] += (r0 + (r1 - r0) * f) * b->rgain;
        pos += step;
        if (pos >= n) {
            if (b->looping) { while (pos >= n) { pos -= n; wraps++; } }
            else { stopped = 1; i++; break; }
        }
    }
    // bytes consumed this chunk, starting at frame `start`
    u64 used = stopped ? n - start : (u64)wraps * n + (u32)pos - start;
    u32 consumed = used >= n ? b->data->size : (u32)used * ba;
    fire_range(b, start * ba, consumed);
    b->chunk_start = start * ba; b->chunk_bytes = consumed; b->chunk_t0 = t0; b->chunk_dur = dur * i / frames;
    if (stopped) {
        b->playing = 0; b->pos = 0; b->chunk_start = 0; b->chunk_bytes = 0;
        fire_stop(b);
    } else b->pos = pos;
}
// ---- output limiter ------------------------------------------------------------------------------------
// The game's voices are mastered at full scale and play on top of the music, so the sum goes over the 16-bit range.
// Windows' mixer has a limiter there; hard clipping instead is audible as crackle. This is a look-ahead peak
// limiter: the signal is delayed LIM_LA-1 frames, the gain each frame needs is held as a minimum over LIM_LA frames,
// released slowly, and then averaged over LIM_LA frames, so the gain is already down when a peak comes out and
// never moves faster than 1/LIM_LA per frame.
#define LIM_LA 64
#define LIM_CEIL 0.98f
static struct {
    float dl[LIM_LA][2], tg[LIM_LA], er[LIM_LA];
    float env; double sum;
    int i, nlow, init;
} lim;
// In place on `frames` stereo float frames; returns how many frames had their gain reduced.
u32 dsound_limit(float *acc, int frames) {
    const float rel = 1.0f - expf(-1.0f / (0.150f * OUT_RATE));   // 150 ms release
    u32 reduced = 0;
    if (!lim.init) {
        lim.init = 1; lim.env = 1.0f; lim.sum = LIM_LA;
        for (int k = 0; k < LIM_LA; k++) { lim.tg[k] = 1.0f; lim.er[k] = 1.0f; }
    }
    for (int n = 0; n < frames; n++) {
        int i = lim.i, o = (i + 1) % LIM_LA;
        float l = acc[2 * n], r = acc[2 * n + 1];
        float pk = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r);
        float t = pk > LIM_CEIL ? LIM_CEIL / pk : 1.0f;
        if (lim.tg[i] < 1.0f) lim.nlow--;
        if (t < 1.0f) lim.nlow++;
        lim.tg[i] = t; lim.dl[i][0] = l; lim.dl[i][1] = r;
        float m = 1.0f;
        if (lim.nlow) for (int k = 0; k < LIM_LA; k++) if (lim.tg[k] < m) m = lim.tg[k];
        float e = lim.env + (1.0f - lim.env) * rel;
        if (e > 0.999f) e = 1.0f;   // also where float steps toward 1.0 would stall
        if (e > m) e = m;
        lim.env = e;
        lim.sum += (double)e - lim.er[i]; lim.er[i] = e;
        float g;
        if (!lim.nlow && e == 1.0f && lim.sum > LIM_LA - 1e-3) { g = 1.0f; lim.sum = LIM_LA; }   // idle: also clears rounding drift
        else { g = (float)(lim.sum / LIM_LA); if (g > 1.0f) g = 1.0f; reduced++; }
        acc[2 * n] = lim.dl[o][0] * g; acc[2 * n + 1] = lim.dl[o][1] * g;
        lim.i = o;
    }
    return reduced;
}

// Mixer health, reported by dsound_report() from the frame loop: how late the device asked for audio (a gap much
// longer than one buffer means the output ran dry), how long mixing took, how often the limiter worked and how many
// samples still hit the 16-bit limits after it.
static struct { u32 calls, late, clipped, limited, voices_max; u64 gap_max, mix_max, lock_max, last, frames; float peak; } ms;
int dsound_no_limiter;             // self-test of the mixer: exact samples, no delay
// Sound that does not come from a DirectSound buffer (the movie player): fn adds `frames` stereo float frames at
// OUT_RATE to acc. Called from the mixer with mix_mtx held, so removing a source waits for a mix in progress.
typedef void (*dsound_source_fn)(void *user, float *acc, int frames);
#define MAX_SOURCES 4
static struct { dsound_source_fn fn; void *user; } sources[MAX_SOURCES];
void dsound_source(dsound_source_fn fn, void *user, int add) {
    pthread_mutex_lock(&mix_mtx);
    for (int i = 0; i < MAX_SOURCES; i++) {
        if (add && !sources[i].fn) { sources[i].fn = fn; sources[i].user = user; break; }
        if (!add && sources[i].fn == fn && sources[i].user == user) { sources[i].fn = NULL; break; }
    }
    pthread_mutex_unlock(&mix_mtx);
}
// Mixes `frames` stereo frames of all playing buffers into out (S16 interleaved).
void dsound_mix(i16 *out, int frames) {
    static float *acc; static int acc_n;
    if (frames > acc_n) { acc = realloc(acc, frames * 2 * sizeof(float)); acc_n = frames; }
    memset(acc, 0, frames * 2 * sizeof(float));
    u64 t0 = dsound_manual_mix ? 0 : now_ns(), dur = dsound_manual_mix ? 0 : (u64)frames * 1000000000ull / OUT_RATE;
    u32 voices = 0, clipped = 0, limited = 0;
    pthread_mutex_lock(&mix_mtx);
    u64 t1 = dsound_manual_mix ? 0 : now_ns();
    for (int i = 0; i < bufs_hi; i++)
        if (bufs[i].used && !bufs[i].primary && bufs[i].playing) { mix_one(&bufs[i], acc, frames, t0, dur); voices++; }
    for (int i = 0; i < MAX_SOURCES; i++) if (sources[i].fn) { sources[i].fn(sources[i].user, acc, frames); voices++; }
    pthread_mutex_unlock(&mix_mtx);
    float peak = 0;
    for (int i = 0; i < frames * 2; i++) if (fabsf(acc[i]) > peak) peak = fabsf(acc[i]);
    if (!dsound_manual_mix && !dsound_no_limiter) limited = dsound_limit(acc, frames);
    for (int i = 0; i < frames * 2; i++) {
        float v = acc[i] * 32768.0f;
        if (v > 32767.0f) { out[i] = 32767; clipped++; }
        else if (v < -32768.0f) { out[i] = -32768; clipped++; }
        else out[i] = (i16)lrintf(v);
    }
    if (!dsound_manual_mix) {
        u64 t2 = now_ns(), gap = ms.last ? t0 - ms.last : 0;
        ms.last = t0; ms.calls++; ms.frames += frames; ms.clipped += clipped; ms.limited += limited;
        if (gap > dur + dur / 2) ms.late++;
        if (gap > ms.gap_max) ms.gap_max = gap;
        if (t2 - t0 > ms.mix_max) ms.mix_max = t2 - t0;
        if (t1 - t0 > ms.lock_max) ms.lock_max = t1 - t0;
        if (voices > ms.voices_max) ms.voices_max = voices;
        if (peak > ms.peak) ms.peak = peak;
    }
}
void dsound_report(void) {   // unlocked reads of counters: a torn value only spoils one report line
    static u64 t_prev;
    u64 t = now_ns();
    if (!ms.calls) { t_prev = t; return; }
    // The device plays OUT_RATE frames a second. If it asks for fewer, the output had gaps in it.
    double rate = t_prev ? ms.frames * 1e9 / (double)(t - t_prev) : 0;
    LOG("dsound: %u mixer calls (%.0f frames/s), %u late; longest gap %.1f ms, longest mix %.2f ms (lock wait %.2f ms), up to %u voices, "
        "mix peak %.2f of full scale, limiter active %.0f ms, %u clipped samples; %d sound buffers (most so far %d)",
        ms.calls, rate, ms.late, ms.gap_max / 1e6, ms.mix_max / 1e6, ms.lock_max / 1e6, ms.voices_max, ms.peak, ms.limited * 1000.0 / OUT_RATE, ms.clipped,
        bufs_used, bufs_peak);
    u64 last = ms.last; memset(&ms, 0, sizeof ms); ms.last = last; t_prev = t;
}
static void SDLCALL audio_cb(void *ud, Uint8 *stream, int len) {
#ifdef __SWITCH__
    static int once;
    if (!once) { once = 1; void nx_audio_thread(void); nx_audio_thread(); }
#endif
    dsound_mix((i16 *)stream, len / 4);
}
static void *null_audio_thread(void *p) {   // no device: keep consuming in real time
    static i16 scratch[441 * 2];
    for (;;) { struct timespec ts = {0, 10000000}; nanosleep(&ts, NULL); dsound_mix(scratch, 441); }
    return NULL;
}
static void audio_start(void) {
    set_event = hle_lookup("kernel32", "SetEvent");
    if (!set_event) LOG("dsound: kernel32!SetEvent not available, position notifications disabled");
    if (dsound_manual_mix) return;
    pthread_t t;
    if (set_event && !nq_thread_started) { nq_thread_started = 1; pthread_create(&t, NULL, notify_thread, NULL); }
    const char *mode = getenv("MBAA_AUDIO");
    if (!(mode && !strcmp(mode, "none"))) {
        if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO)) LOG("dsound: SDL audio init: %s", SDL_GetError());
        SDL_AudioSpec want = {0}, have;
        want.freq = OUT_RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.callback = audio_cb;
#ifdef __SWITCH__
        // SDL's Switch backend hands over the next buffer only once it has seen the current one start, and it sees
        // that 5-10 ms late. A 512-frame buffer (11.6 ms) is over before the next one arrives: measured 40960 frames/s
        // asked for instead of 44100, the rest was silence between buffers.
        want.samples = 1024;
#else
        want.samples = 512;
#endif
        audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (audio_dev) { SDL_PauseAudioDevice(audio_dev, 0); LOG("dsound: SDL audio %s, %d Hz, %d-frame buffer", SDL_GetCurrentAudioDriver(), have.freq, have.samples); return; }
        LOG("dsound: no audio device (%s), mixing into nothing", SDL_GetError());
    }
    pthread_create(&t, NULL, null_audio_thread, NULL);
}

// ---- buffers -----------------------------------------------------------------------------------------
static dsbuf *BUF(u32 *a) { return &bufs[((ds_obj_t *)G(a[0]))->host]; }
static int buf_alloc(void) {   // with mix_mtx held; -1 = table full (the caller returns DSERR_OUTOFMEMORY)
    for (int i = 0; i < MAX_BUFS; i++)
        if (!bufs[i].used) {
            memset(&bufs[i], 0, sizeof bufs[i]);
            bufs[i].used = 1;
            if (i >= bufs_hi) bufs_hi = i + 1;
            if (++bufs_used > bufs_peak) bufs_peak = bufs_used;
            return i;
        }
    static int once;
    if (!once++) LOG("dsound: all %d sound buffers are in use; creating another one fails from here on", MAX_BUFS);
    return -1;
}
static u32 new_buf_obj(int h) {
    ds_obj_t *o = com_new_(dsbuf_vt, dsbuf_vt_n, sizeof(ds_obj_t));
    o->host = h; bufs[h].gobj = GA(o); bufs[h].used = 1;
    return GA(o);
}
static int valid_format(const WAVEFORMATEX_ *w) {
    int tag = w->wFormatTag;
    if (tag == 0xFFFE && w->cbSize >= 22) {   // WAVE_FORMAT_EXTENSIBLE: SubFormat GUID Data1 = PCM(1)/FLOAT(3)
        tag = (u16)*(u32 *)((u8 *)w + 18 + 6);
    }
    if (w->nChannels < 1 || w->nChannels > 8 || !w->nSamplesPerSec || w->nBlockAlign != w->nChannels * w->wBitsPerSample / 8) return 0;
    if (tag == 1) return w->wBitsPerSample == 8 || w->wBitsPerSample == 16;
    if (tag == 3) return w->wBitsPerSample == 32;
    return 0;
}

static u32 IDirectSoundBuffer8_QueryInterface(u32 *a) {
    dsbuf *b = BUF(a);
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirectSoundBuffer_) || (guid_eq(a[1], &IID_IDirectSoundBuffer8_) && !b->primary)) {
        com_AddRef(a); GU32(a[2]) = a[0]; return DS_OK;
    }
    if (guid_eq(a[1], &IID_IDirectSoundNotify_) && (b->flags & DSBCAPS_CTRLPOSITIONNOTIFY)) {
        if (!b->gnotify) {
            ds_obj_t *n = com_new_(dsnotify_vt, dsnotify_vt_n, sizeof(ds_obj_t));
            n->host = ((ds_obj_t *)G(a[0]))->host; n->refs = 0; b->gnotify = GA(n);
        }
        ((ds_obj_t *)G(b->gnotify))->refs++;
        com_AddRef(a);   // the notify interface keeps the buffer alive
        GU32(a[2]) = b->gnotify; return DS_OK;
    }
    char s[40]; LOG("IDirectSoundBuffer8::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], s));
    GU32(a[2]) = 0; return DSERR_NOINTERFACE;
}
#define IDirectSoundBuffer8_AddRef com_AddRef
static u32 IDirectSoundBuffer8_Release(u32 *a) {
    ds_obj_t *o = G(a[0]);
    if (--o->refs) return o->refs;
    pthread_mutex_lock(&mix_mtx);
    dsbuf *b = &bufs[o->host];
    if (b->data && --b->data->refs == 0) { gfree(G(b->data->gmem)); free(b->data); }
    free(b->notify);
    if (b->gnotify) gfree(G(b->gnotify));
    memset(b, 0, sizeof *b);
    bufs_used--;
    pthread_mutex_unlock(&mix_mtx);
    gfree(o);
    return 0;
}
static u32 IDirectSoundBuffer8_GetCaps(u32 *a) {
    dsbuf *b = BUF(a);
    if (!a[1]) return DSERR_INVALIDPARAM;
    DSBCAPS_ *c = G(a[1]);
    if (c->dwSize < sizeof *c) return DSERR_INVALIDPARAM;
    c->dwFlags = b->flags | (b->flags & DSBCAPS_LOCHARDWARE ? 0 : DSBCAPS_LOCSOFTWARE);
    c->dwBufferBytes = b->primary ? 32768 : b->data->size;
    c->dwUnlockTransferRate = 0; c->dwPlayCpuOverhead = 0;
    return DS_OK;
}
static void cursors(dsbuf *b, u32 *play, u32 *write) {
    if (b->primary || !b->data) { *play = *write = 0; return; }
    u32 size = b->data->size, ba = b->wfx.nBlockAlign;
    u32 w = (u32)b->pos * ba % size;
    if (!b->playing) { *play = *write = w; return; }
    u64 el = dsound_manual_mix ? b->chunk_dur : now_ns() - b->chunk_t0;
    u32 adv = b->chunk_dur && el < b->chunk_dur ? (u32)((u64)b->chunk_bytes * el / b->chunk_dur) / ba * ba : b->chunk_bytes;
    *play = (b->chunk_start + adv) % size;
    *write = w;
}
static u32 IDirectSoundBuffer8_GetCurrentPosition(u32 *a) {   // (pdwCurrentPlayCursor, pdwCurrentWriteCursor)
    u32 p, w;
    pthread_mutex_lock(&mix_mtx); cursors(BUF(a), &p, &w); pthread_mutex_unlock(&mix_mtx);
    if (a[1]) GU32(a[1]) = p;
    if (a[2]) GU32(a[2]) = w;
    return DS_OK;
}
static u32 IDirectSoundBuffer8_GetFormat(u32 *a) {   // (pwfx, dwSizeAllocated, pdwSizeWritten)
    dsbuf *b = BUF(a);
    u32 need = sizeof(WAVEFORMATEX_);
    if (!a[1]) { if (!a[3]) return DSERR_INVALIDPARAM; GU32(a[3]) = need; return DS_OK; }
    u32 n = a[2] < need ? a[2] : need;
    WAVEFORMATEX_ w = b->wfx; w.cbSize = 0;
    memcpy(G(a[1]), &w, n);
    if (a[3]) GU32(a[3]) = n;
    return DS_OK;
}
static u32 IDirectSoundBuffer8_GetVolume(u32 *a) {
    dsbuf *b = BUF(a);
    if (!a[1]) return DSERR_INVALIDPARAM;
    if (!(b->flags & DSBCAPS_CTRLVOLUME) && !b->primary) return DSERR_CONTROLUNAVAIL;
    GU32(a[1]) = (u32)b->volume; return DS_OK;
}
static u32 IDirectSoundBuffer8_GetPan(u32 *a) {
    dsbuf *b = BUF(a);
    if (!a[1]) return DSERR_INVALIDPARAM;
    if (!(b->flags & DSBCAPS_CTRLPAN) && !b->primary) return DSERR_CONTROLUNAVAIL;
    GU32(a[1]) = (u32)b->pan; return DS_OK;
}
static u32 IDirectSoundBuffer8_GetFrequency(u32 *a) {
    dsbuf *b = BUF(a);
    if (!a[1]) return DSERR_INVALIDPARAM;
    if (!(b->flags & DSBCAPS_CTRLFREQUENCY)) return DSERR_CONTROLUNAVAIL;
    GU32(a[1]) = b->freq ? b->freq : b->wfx.nSamplesPerSec; return DS_OK;
}
static u32 IDirectSoundBuffer8_GetStatus(u32 *a) {
    dsbuf *b = BUF(a);
    if (!a[1]) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&mix_mtx);
    u32 s = b->playing ? DSBSTATUS_PLAYING | (b->looping ? DSBSTATUS_LOOPING : 0) : 0;
    pthread_mutex_unlock(&mix_mtx);
    if (!(b->flags & DSBCAPS_LOCHARDWARE)) s |= DSBSTATUS_LOCSOFTWARE;
    if (b->primary) s = b->playing ? DSBSTATUS_PLAYING | DSBSTATUS_LOOPING : 0;
    GU32(a[1]) = s; return DS_OK;
}
static u32 IDirectSoundBuffer8_Initialize(u32 *a) { return DSERR_ALREADYINITIALIZED; }
static u32 IDirectSoundBuffer8_Lock(u32 *a) {   // (dwOffset, dwBytes, ppv1, pdw1, ppv2, pdw2, dwFlags)
    dsbuf *b = BUF(a);
    if (b->primary) return DSERR_PRIOLEVELNEEDED;
    u32 size = b->data->size, ofs = a[1], len = a[2], flags = a[7];
    static int nlock;
    if (b->playing && getenv("MBAA_SNDLOG") && nlock++ < 200) {
        u32 p, w; pthread_mutex_lock(&mix_mtx); cursors(b, &p, &w); pthread_mutex_unlock(&mix_mtx);
        LOG("dsound: Lock(buf %d, ofs=%u len=%u flags=%x) while playing: play cursor %u, mixer at %u, size %u", (int)(b - bufs), ofs, len, flags, p, w, size);
    }
    if (flags & DSBLOCK_FROMWRITECURSOR) { u32 p; pthread_mutex_lock(&mix_mtx); cursors(b, &p, &ofs); pthread_mutex_unlock(&mix_mtx); }
    if (flags & DSBLOCK_ENTIREBUFFER) len = size;
    if (!a[3] || !a[4] || ofs >= size || len > size || len == 0) {
        static int nbad;
        if (nbad++ < 8) LOG("dsound: Lock(buf %d, ofs=%u len=%u flags=%x) refused: buffer is %u bytes (%u Hz x%u, %u-bit)", (int)(b - bufs), ofs, a[2], flags, size, b->wfx.nSamplesPerSec, b->wfx.nChannels, b->wfx.wBitsPerSample);
        return DSERR_INVALIDPARAM;
    }
    u32 first = len < size - ofs ? len : size - ofs;
    GU32(a[3]) = b->data->gmem + ofs; GU32(a[4]) = first;
    if (a[5]) GU32(a[5]) = first < len ? b->data->gmem : 0;
    if (a[6]) GU32(a[6]) = len - first;
    return DS_OK;
}
static u32 IDirectSoundBuffer8_Play(u32 *a) {   // (dwReserved1, dwPriority, dwFlags)
    dsbuf *b = BUF(a);
    static int nplay;
    if (getenv("MBAA_SNDLOG") && nplay++ < 400)
        LOG("dsound: Play(buf %d, %u bytes, %u Hz x%u, flags=%x%s%s) vol=%d pos=%u", (int)(b - bufs), b->data ? b->data->size : 0, b->wfx.nSamplesPerSec,
            b->wfx.nChannels, b->flags, (a[3] & DSBPLAY_LOOPING) ? ", looping" : "", b->playing ? ", already playing" : "", b->volume, (u32)b->pos);
    pthread_mutex_lock(&mix_mtx);
    if (!b->playing) { b->chunk_start = (u32)b->pos * (b->primary ? 0 : b->wfx.nBlockAlign); b->chunk_bytes = 0; }
    b->playing = 1; b->looping = (a[3] & DSBPLAY_LOOPING) != 0;
    pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSoundBuffer8_SetCurrentPosition(u32 *a) {
    dsbuf *b = BUF(a);
    if (b->primary) return DSERR_INVALIDCALL;
    if (a[1] >= b->data->size) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&mix_mtx);
    { u32 n = buf_frames(b); b->pos = n ? (a[1] / b->wfx.nBlockAlign) % n : 0; }   // a position in a trailing partial frame wraps
    b->chunk_start = (u32)b->pos * b->wfx.nBlockAlign; b->chunk_bytes = 0;
    pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSoundBuffer8_SetFormat(u32 *a) {
    dsbuf *b = BUF(a);
    if (!b->primary) return DSERR_INVALIDCALL;
    if (!a[1]) return DSERR_INVALIDPARAM;
    WAVEFORMATEX_ *w = G(a[1]);
    LOG("dsound: primary SetFormat(tag=%u ch=%u rate=%u bits=%u)", w->wFormatTag, w->nChannels, w->nSamplesPerSec, w->wBitsPerSample);
    if (!valid_format(w)) return DSERR_BADFORMAT;
    b->wfx = *w; b->wfx.cbSize = 0; primary_rate = w->nSamplesPerSec;
    return DS_OK;
}
static u32 IDirectSoundBuffer8_SetVolume(u32 *a) {
    dsbuf *b = BUF(a);
    if (!(b->flags & DSBCAPS_CTRLVOLUME) && !b->primary) return DSERR_CONTROLUNAVAIL;
    if ((i32)a[1] > 0 || (i32)a[1] < -10000) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&mix_mtx); b->volume = (i32)a[1]; update_gain(b); pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSoundBuffer8_SetPan(u32 *a) {
    dsbuf *b = BUF(a);
    if (!(b->flags & DSBCAPS_CTRLPAN) && !b->primary) return DSERR_CONTROLUNAVAIL;
    if ((i32)a[1] > 10000 || (i32)a[1] < -10000) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&mix_mtx); b->pan = (i32)a[1]; update_gain(b); pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSoundBuffer8_SetFrequency(u32 *a) {
    dsbuf *b = BUF(a);
    if (!(b->flags & DSBCAPS_CTRLFREQUENCY) || b->primary) return DSERR_CONTROLUNAVAIL;
    if (a[1] != DSBFREQUENCY_ORIGINAL && (a[1] < DSBFREQUENCY_MIN || a[1] > DSBFREQUENCY_MAX)) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&mix_mtx); b->freq = a[1]; pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSoundBuffer8_Stop(u32 *a) {
    dsbuf *b = BUF(a);
    pthread_mutex_lock(&mix_mtx);
    if (b->playing) {
        b->playing = 0;
        if (!b->primary) fire_stop(b);
    }
    pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSoundBuffer8_Unlock(u32 *a) { return DS_OK; }   // data is written in place
static u32 IDirectSoundBuffer8_Restore(u32 *a) { return DS_OK; }
static u32 IDirectSoundBuffer8_SetFX(u32 *a) { return DSERR_CONTROLUNAVAIL; }
static u32 IDirectSoundBuffer8_AcquireResources(u32 *a) { return DS_OK; }
static u32 IDirectSoundBuffer8_GetObjectInPath(u32 *a) { if (a[4]) GU32(a[4]) = 0; return DSERR_OBJECTNOTFOUND; }

// ---- IDirectSoundNotify ------------------------------------------------------------------------------
static u32 IDirectSoundNotify_QueryInterface(u32 *a) {
    dsbuf *b = BUF(a);
    if (guid_eq(a[1], &IID_IDirectSoundNotify_) || guid_eq(a[1], &IID_IUnknown_)) { com_AddRef(a); com_AddRef(&b->gobj); GU32(a[2]) = a[0]; return DS_OK; }
    u32 args[3] = {b->gobj, a[1], a[2]};
    return IDirectSoundBuffer8_QueryInterface(args);
}
static u32 IDirectSoundNotify_AddRef(u32 *a) { com_AddRef(&BUF(a)->gobj); return com_AddRef(a); }
static u32 IDirectSoundNotify_Release(u32 *a) {
    u32 r = --((ds_obj_t *)G(a[0]))->refs;
    u32 args[1] = {BUF(a)->gobj};
    IDirectSoundBuffer8_Release(args);   // may free the notify object together with the buffer
    return r;
}
static u32 IDirectSoundNotify_SetNotificationPositions(u32 *a) {   // (count, DSBPOSITIONNOTIFY *)
    dsbuf *b = BUF(a);
    if (a[1] && !a[2]) return DSERR_INVALIDPARAM;
    dnotify *n = a[1] ? malloc(a[1] * sizeof *n) : NULL;
    for (u32 i = 0; i < a[1]; i++) {
        n[i] = *(dnotify *)G(a[2] + i * 8);
        if (n[i].ofs != DSBPN_OFFSETSTOP && n[i].ofs >= b->data->size) { free(n); return DSERR_INVALIDPARAM; }
    }
    LOG("dsound: SetNotificationPositions(%u)%s", a[1], b->playing ? " while playing" : "");
    pthread_mutex_lock(&mix_mtx);
    free(b->notify); b->notify = n; b->nnotify = a[1];
    pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}

// ---- IDirectSound8 -----------------------------------------------------------------------------------
static u32 IDirectSound8_QueryInterface(u32 *a) {
    if (guid_eq(a[1], &IID_IUnknown_) || guid_eq(a[1], &IID_IDirectSound_) || guid_eq(a[1], &IID_IDirectSound8_)) {
        com_AddRef(a); GU32(a[2]) = a[0]; return DS_OK;
    }
    char s[40]; LOG("IDirectSound8::QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], s));
    GU32(a[2]) = 0; return DSERR_NOINTERFACE;
}
#define IDirectSound8_AddRef com_AddRef
#define IDirectSound8_Release com_Release_keep
static u32 IDirectSound8_CreateSoundBuffer(u32 *a) {   // (pcDSBufferDesc, ppDSBuffer, pUnkOuter)
    if (!a[1] || !a[2]) return DSERR_INVALIDPARAM;
    GU32(a[2]) = 0;
    DSBUFFERDESC_ *d = G(a[1]);
    if (d->dwSize != 36 && d->dwSize != 20) return DSERR_INVALIDPARAM;
    if (d->dwFlags & DSBCAPS_PRIMARYBUFFER) {
        LOG("dsound: CreateSoundBuffer(primary, flags=%x)", d->dwFlags);
        pthread_mutex_lock(&mix_mtx);
        int h = buf_alloc();
        if (h < 0) { pthread_mutex_unlock(&mix_mtx); return DSERR_OUTOFMEMORY; }
        bufs[h].primary = 1; bufs[h].flags = d->dwFlags;
        bufs[h].wfx = (WAVEFORMATEX_){1, 2, 22050, 22050 * 4, 4, 16, 0};   // DirectSound's default primary format
        update_gain(&bufs[h]);
        GU32(a[2]) = new_buf_obj(h);
        pthread_mutex_unlock(&mix_mtx);
        return DS_OK;
    }
    if (!d->lpwfxFormat) return DSERR_INVALIDPARAM;
    WAVEFORMATEX_ *w = G(d->lpwfxFormat);
    if (!valid_format(w)) {
        LOG("dsound: bad format tag=%u ch=%u rate=%u bits=%u align=%u", w->wFormatTag, w->nChannels, w->nSamplesPerSec, w->wBitsPerSample, w->nBlockAlign);
        return DSERR_BADFORMAT;
    }
    if (d->dwBufferBytes < DSBSIZE_MIN || d->dwBufferBytes > DSBSIZE_MAX) return DSERR_INVALIDPARAM;
    // The size stays exactly as asked, even when it is not a whole number of frames: the game sizes its arcade-mode
    // voice clips from a duration (469897 bytes of 16-bit mono), locks that full length and does not check the
    // result. DirectSound accepts it; the odd last byte is simply never played (buf_frames rounds down).
    u32 size = d->dwBufferBytes;
    static int nlog;
    if (nlog++ < 32) LOG("dsound: CreateSoundBuffer(flags=%x bytes=%u fmt=%u ch=%u rate=%u bits=%u)", d->dwFlags, size, w->wFormatTag, w->nChannels, w->nSamplesPerSec, w->wBitsPerSample);
    sdata *sd = malloc(sizeof *sd);
    sd->gmem = GA(galloc(size)); sd->size = size; sd->refs = 1;
    if (w->wBitsPerSample == 8) memset(G(sd->gmem), 0x80, size);
    pthread_mutex_lock(&mix_mtx);
    int h = buf_alloc();
    if (h < 0) { pthread_mutex_unlock(&mix_mtx); gfree(G(sd->gmem)); free(sd); return DSERR_OUTOFMEMORY; }
    dsbuf *b = &bufs[h];
    b->data = sd; b->wfx = *w; b->wfx.cbSize = 0; b->wfx.wFormatTag = w->wBitsPerSample == 32 ? 3 : 1;
    b->flags = d->dwFlags;
    update_gain(b);
    GU32(a[2]) = new_buf_obj(h);
    pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSound8_GetCaps(u32 *a) {
    if (!a[1]) return DSERR_INVALIDPARAM;
    DSCAPS_ *c = G(a[1]);
    if (c->v[0] < sizeof *c) return DSERR_INVALIDPARAM;
    memset(c->v + 1, 0, sizeof *c - 4);
    c->v[1] = 0x00000f5f;   // DSCAPS_PRIMARYMONO|STEREO|8BIT|16BIT|CONTINUOUSRATE|SECONDARYMONO|STEREO|8BIT|16BIT
    c->v[2] = DSBFREQUENCY_MIN; c->v[3] = DSBFREQUENCY_MAX; c->v[4] = 1;   // rates, dwPrimaryBuffers
    return DS_OK;
}
static u32 IDirectSound8_DuplicateSoundBuffer(u32 *a) {   // (original, ppDuplicate)
    if (!a[1] || !a[2]) return DSERR_INVALIDPARAM;
    u32 orig[1] = {a[1]};
    dsbuf *o = BUF(orig);
    if (o->primary) return DSERR_INVALIDCALL;
    pthread_mutex_lock(&mix_mtx);
    int h = buf_alloc();
    if (h < 0) { pthread_mutex_unlock(&mix_mtx); GU32(a[2]) = 0; return DSERR_OUTOFMEMORY; }
    dsbuf *b = &bufs[h];
    b->data = o->data; o->data->refs++;
    b->wfx = o->wfx; b->flags = o->flags; b->volume = o->volume; b->pan = o->pan; b->freq = o->freq;
    update_gain(b);
    GU32(a[2]) = new_buf_obj(h);
    pthread_mutex_unlock(&mix_mtx);
    return DS_OK;
}
static u32 IDirectSound8_SetCooperativeLevel(u32 *a) { LOG("dsound: SetCooperativeLevel(hwnd=%x level=%u)", a[1], a[2]); return DS_OK; }
static u32 IDirectSound8_Compact(u32 *a) { return DS_OK; }
static u32 IDirectSound8_GetSpeakerConfig(u32 *a) { if (!a[1]) return DSERR_INVALIDPARAM; GU32(a[1]) = 4; /*DSSPEAKER_STEREO*/ return DS_OK; }
static u32 IDirectSound8_SetSpeakerConfig(u32 *a) { return DS_OK; }
static u32 IDirectSound8_Initialize(u32 *a) { return DSERR_ALREADYINITIALIZED; }
static u32 IDirectSound8_VerifyCertification(u32 *a) { if (a[1]) GU32(a[1]) = 1; /*DS_CERTIFIED*/ return DS_OK; }

HLE_ORD(dsound, 11, DirectSoundCreate8, 3) {   // (lpcGuidDevice, ppDS8, pUnkOuter)
    LOG("dsound: DirectSoundCreate8(device=%x)", a[0]);
    if (!a[1]) return DSERR_INVALIDPARAM;
    if (!ds_obj) { audio_start(); ds_obj = GA(com_new_(ds8_vt, ds8_vt_n, sizeof(com_hdr))); }
    else com_AddRef(&ds_obj);
    GU32(a[1]) = ds_obj;
    return DS_OK;
}
HLE_ORD(dsound, 7, DirectSoundCaptureEnumerateA, 2) { return DS_OK; }   // no capture devices

// ---- vtables (checked by tools/com_vtables.py) ------------------------------------------------------
const hle_entry ds8_vt[] = {   // vtable: IDirectSound8
    IMPL(IDirectSound8, QueryInterface, 3), IMPL(IDirectSound8, AddRef, 1), IMPL(IDirectSound8, Release, 1),
    IMPL(IDirectSound8, CreateSoundBuffer, 4), IMPL(IDirectSound8, GetCaps, 2),
    IMPL(IDirectSound8, DuplicateSoundBuffer, 3), IMPL(IDirectSound8, SetCooperativeLevel, 3),
    IMPL(IDirectSound8, Compact, 1), IMPL(IDirectSound8, GetSpeakerConfig, 2),
    IMPL(IDirectSound8, SetSpeakerConfig, 2), IMPL(IDirectSound8, Initialize, 2),
    IMPL(IDirectSound8, VerifyCertification, 2),
};
const int ds8_vt_n = sizeof(ds8_vt) / sizeof(ds8_vt[0]);

const hle_entry dsbuf_vt[] = {   // vtable: IDirectSoundBuffer8
    IMPL(IDirectSoundBuffer8, QueryInterface, 3), IMPL(IDirectSoundBuffer8, AddRef, 1),
    IMPL(IDirectSoundBuffer8, Release, 1), IMPL(IDirectSoundBuffer8, GetCaps, 2),
    IMPL(IDirectSoundBuffer8, GetCurrentPosition, 3), IMPL(IDirectSoundBuffer8, GetFormat, 4),
    IMPL(IDirectSoundBuffer8, GetVolume, 2), IMPL(IDirectSoundBuffer8, GetPan, 2),
    IMPL(IDirectSoundBuffer8, GetFrequency, 2), IMPL(IDirectSoundBuffer8, GetStatus, 2),
    IMPL(IDirectSoundBuffer8, Initialize, 3), IMPL(IDirectSoundBuffer8, Lock, 8),
    IMPL(IDirectSoundBuffer8, Play, 4), IMPL(IDirectSoundBuffer8, SetCurrentPosition, 2),
    IMPL(IDirectSoundBuffer8, SetFormat, 2), IMPL(IDirectSoundBuffer8, SetVolume, 2),
    IMPL(IDirectSoundBuffer8, SetPan, 2), IMPL(IDirectSoundBuffer8, SetFrequency, 2),
    IMPL(IDirectSoundBuffer8, Stop, 1), IMPL(IDirectSoundBuffer8, Unlock, 5),
    IMPL(IDirectSoundBuffer8, Restore, 1), IMPL(IDirectSoundBuffer8, SetFX, 4),
    IMPL(IDirectSoundBuffer8, AcquireResources, 4), IMPL(IDirectSoundBuffer8, GetObjectInPath, 5),
};
const int dsbuf_vt_n = sizeof(dsbuf_vt) / sizeof(dsbuf_vt[0]);

const hle_entry dsnotify_vt[] = {   // vtable: IDirectSoundNotify
    IMPL(IDirectSoundNotify, QueryInterface, 3), IMPL(IDirectSoundNotify, AddRef, 1),
    IMPL(IDirectSoundNotify, Release, 1), IMPL(IDirectSoundNotify, SetNotificationPositions, 3),
};
const int dsnotify_vt_n = sizeof(dsnotify_vt) / sizeof(dsnotify_vt[0]);
