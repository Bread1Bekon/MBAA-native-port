// DirectShow (quartz/qedit through ole32!CoCreateInstance): just enough of a filter graph for the game's movie
// class (CDxDShowMovie, ..\..\Dxtools\Dshowtool.cpp). The game builds
//     graph = FilterGraph;  grabber = SampleGrabber (RGB32);  graph->AddFilter(grabber);  graph->RenderFile(path)
// and then, every frame, copies ISampleGrabber::GetCurrentBuffer into a texture. Position, looping and the end of
// the movie go through IMediaControl / IMediaSeeking / IMediaEventEx, the sound volume through IBasicAudio.
// There are no real filters or pins here: RenderFile opens the file with the MPEG-1 player in movie.c and the
// grabber reads that player's current picture.
//
// A graph and all the interfaces queried from it share one reference count, like a COM aggregate; the same goes
// for the grabber's two interfaces. MBAA_NOMOVIE=1 (or a file "nomovie.txt" in the game folder) makes
// CoCreateInstance fail as it did before this existed; the game then runs without its movies.
#define _GNU_SOURCE
#include "platform.h"
#include "com_util.h"
#include "hle_k32.h"
#include "movie.h"
#include <unistd.h>

#define S_OK                 0u
#define E_NOTIMPL            0x80004001u
#define E_NOINTERFACE        0x80004002u
#define E_POINTER            0x80004003u
#define E_ABORT              0x80004004u
#define E_FAIL               0x80004005u
#define E_OUTOFMEMORY        0x8007000Eu
#define REGDB_E_CLASSNOTREG  0x80040154u
#define VFW_E_NOT_CONNECTED  0x80040209u
#define VFW_E_NOT_FOUND      0x80040216u
#define VFW_E_WRONG_STATE    0x80040227u
#define EC_COMPLETE          1u
#define UNITS                10000000.0   // REFERENCE_TIME units (100 ns) per second

static const WGUID CLSID_FilterGraph_   = {0xe436ebb3, 0x524f, 0x11ce, {0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID CLSID_SampleGrabber_ = {0xc1f400a0, 0x3f08, 0x11d3, {0x9f, 0x0b, 0x00, 0x60, 0x08, 0x03, 0x9e, 0x37}};
static const WGUID IID_IGraphBuilder_   = {0x56a868a9, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_IFilterGraph_    = {0x56a8689f, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_IMediaControl_   = {0x56a868b1, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_IMediaEvent_     = {0x56a868b6, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_IMediaEventEx_   = {0x56a868c0, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_IMediaSeeking_   = {0x36b73880, 0xc2c8, 0x11cf, {0x8b, 0x46, 0x00, 0x80, 0x5f, 0x6c, 0xef, 0x60}};
static const WGUID IID_IBasicVideo_     = {0x56a868b5, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_IBasicAudio_     = {0x56a868b3, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_IBaseFilter_     = {0x56a86895, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID IID_ISampleGrabber_  = {0x6b652fff, 0x11fe, 0x4fce, {0x92, 0xad, 0x02, 0x66, 0xb5, 0xd7, 0xc7, 0x8f}};
static const WGUID MEDIATYPE_Video_     = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const WGUID MEDIASUBTYPE_RGB32_  = {0xe436eb7e, 0x524f, 0x11ce, {0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const WGUID FORMAT_VideoInfo_    = {0x05589f80, 0xc356, 0x11ce, {0xbf, 0x01, 0x00, 0xaa, 0x00, 0x55, 0x59, 0x5a}};

typedef struct __attribute__((packed)) {
    WGUID majortype, subtype; u32 bFixedSizeSamples, bTemporalCompression, lSampleSize; WGUID formattype;
    u32 pUnk, cbFormat, pbFormat;
} AM_MEDIA_TYPE_;
typedef struct __attribute__((packed)) {
    i32 rcSource[4], rcTarget[4]; u32 dwBitRate, dwBitErrorRate; i64 AvgTimePerFrame;
    u32 biSize; i32 biWidth, biHeight; u16 biPlanes, biBitCount; u32 biCompression, biSizeImage;
    i32 biXPelsPerMeter, biYPelsPerMeter; u32 biClrUsed, biClrImportant;
} VIDEOINFOHEADER_;
_Static_assert(sizeof(AM_MEDIA_TYPE_) == 72, "AM_MEDIA_TYPE");
_Static_assert(sizeof(VIDEOINFOHEADER_) == 88, "VIDEOINFOHEADER");

// ---- host state ------------------------------------------------------------------------------------------
enum { K_GRAPH, K_CONTROL, K_EVENT, K_SEEK, K_VIDEO, K_AUDIO, K_N,   // interfaces of a graph
       K_FILTER = 0, K_GRAB, K_GN };                                  // interfaces of a grabber
typedef struct { u32 vtbl, refs, host; } dso;       // guest object for one interface; refs is not used (the owner counts)
typedef struct {
    int used, refs;
    movie *m;
    u32 obj[K_N];
    int grabber;              // grabber added with AddFilter (the graph holds a reference), -1 = none
    u32 ev_handle;            // manual-reset event, signalled while evq is not empty (both under k32_mtx)
    u32 evq[8]; int evn;
    u32 notify_hwnd, notify_msg, notify_data;   // SetNotifyWindow: a message is posted for every event
    i32 volume;
} graph;
typedef struct { int used, refs, graph; u32 obj[K_GN]; } grabber;
#define MAX_GRAPHS 8
static graph graphs[MAX_GRAPHS];
static grabber grabbers[MAX_GRAPHS];

extern const hle_entry graph_vt[], control_vt[], event_vt[], seek_vt[], bvideo_vt[], baudio_vt[], filter_vt[], sgrab_vt[];
extern const int graph_vt_n, control_vt_n, event_vt_n, seek_vt_n, bvideo_vt_n, baudio_vt_n, filter_vt_n, sgrab_vt_n;

static graph *GR(u32 *a) { return &graphs[((dso *)G(a[0]))->host]; }
static grabber *SG(u32 *a) { return &grabbers[((dso *)G(a[0]))->host]; }
static u32 make_obj(const hle_entry *vt, int n, int host) { dso *o = com_new_(vt, n, sizeof(dso)); o->host = host; return GA(o); }
static u32 graph_obj(int gi, int kind) {
    static const struct { const hle_entry *vt; const int *n; } t[K_N] = {
        {graph_vt, &graph_vt_n}, {control_vt, &control_vt_n}, {event_vt, &event_vt_n}, {seek_vt, &seek_vt_n},
        {bvideo_vt, &bvideo_vt_n}, {baudio_vt, &baudio_vt_n}};
    if (!graphs[gi].obj[kind]) graphs[gi].obj[kind] = make_obj(t[kind].vt, *t[kind].n, gi);
    return graphs[gi].obj[kind];
}
static u32 grabber_obj(int si, int kind) {
    if (!grabbers[si].obj[kind]) grabbers[si].obj[kind] = make_obj(kind == K_GRAB ? sgrab_vt : filter_vt, kind == K_GRAB ? sgrab_vt_n : filter_vt_n, si);
    return grabbers[si].obj[kind];
}

static void grabber_unref(int si) {
    grabber *s = &grabbers[si];
    if (--s->refs) return;
    for (int k = 0; k < K_GN; k++) if (s->obj[k]) gfree(G(s->obj[k]));
    memset(s, 0, sizeof *s);
}
static void graph_event(void *user) {   // from the movie's decode thread
    graph *g = &graphs[(intptr_t)user];
    pthread_mutex_lock(&k32_mtx);
    if (g->evn < 8) g->evq[g->evn++] = EC_COMPLETE;
    kobj *o = h_get(g->ev_handle, HT_EVENT);
    if (o) o->signaled = 1;
    k32_signal_changed();
    u32 hwnd = g->notify_hwnd, msg = g->notify_msg, data = g->notify_data;
    pthread_mutex_unlock(&k32_mtx);
    if (hwnd) plat_post_message(hwnd, msg, 0, data);
}

// ---- IUnknown, shared by every interface of a graph -----------------------------------------------------------
static u32 graph_QueryInterface(u32 *a) {
    static const struct { const WGUID *iid; int kind; } map[] = {
        {&IID_IUnknown_, K_GRAPH}, {&IID_IGraphBuilder_, K_GRAPH}, {&IID_IFilterGraph_, K_GRAPH},
        {&IID_IMediaControl_, K_CONTROL}, {&IID_IMediaEvent_, K_EVENT}, {&IID_IMediaEventEx_, K_EVENT},
        {&IID_IMediaSeeking_, K_SEEK}, {&IID_IBasicVideo_, K_VIDEO}, {&IID_IBasicAudio_, K_AUDIO}};
    int gi = ((dso *)G(a[0]))->host;
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (guid_eq(a[1], map[i].iid)) { graphs[gi].refs++; GU32(a[2]) = graph_obj(gi, map[i].kind); return S_OK; }
    // IVideoWindow lands here on purpose: without it the game skips its window setup and only uses the grabber
    char s[40]; if (hle_trace) LOG("dshow: graph QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], s));
    GU32(a[2]) = 0; return E_NOINTERFACE;
}
static u32 graph_AddRef(u32 *a) { return ++GR(a)->refs; }
static u32 graph_Release(u32 *a) {
    graph *g = GR(a);
    if (--g->refs) return g->refs;
    if (g->m) movie_close(g->m);   // joins the decode thread: no graph_event after this
    if (g->grabber >= 0) { grabbers[g->grabber].graph = -1; grabber_unref(g->grabber); }
    for (int k = 0; k < K_N; k++) if (g->obj[k]) gfree(G(g->obj[k]));
    h_close(g->ev_handle);
    memset(g, 0, sizeof *g);
    return 0;
}

// ---- IGraphBuilder ---------------------------------------------------------------------------------------------
#define IGraphBuilder_QueryInterface graph_QueryInterface
#define IGraphBuilder_AddRef graph_AddRef
#define IGraphBuilder_Release graph_Release
static u32 IGraphBuilder_AddFilter(u32 *a) {   // (pFilter, pName)
    graph *g = GR(a);
    if (!a[1]) return E_POINTER;
    dso *f = G(a[1]);
    if (f->vtbl != hle_make_vtable(filter_vt, filter_vt_n) || f->host >= MAX_GRAPHS) DIE("dshow: AddFilter of a filter that is not the sample grabber");
    if (g->grabber >= 0) DIE("dshow: second filter added to a graph");
    g->grabber = f->host; grabbers[f->host].refs++; grabbers[f->host].graph = (int)(g - graphs);
    return S_OK;
}
static u32 IGraphBuilder_RemoveFilter(u32 *a) {   // (pFilter)
    graph *g = GR(a);
    if (a[1] && g->grabber == (int)((dso *)G(a[1]))->host) { grabbers[g->grabber].graph = -1; grabber_unref(g->grabber); g->grabber = -1; }
    return S_OK;
}
static u32 IGraphBuilder_RenderFile(u32 *a) {   // (lpcwstrFile, lpcwstrPlayList)
    graph *g = GR(a);
    char win[512], host[1024];
    wstr_to_utf8(G(a[1]), win, sizeof win);
    if (g->m) DIE("dshow: RenderFile(%s) on a graph that already has a movie", win);
    if (!win_path(win, host, sizeof host)) { LOG("dshow: RenderFile(%s): no such file", win); return VFW_E_NOT_FOUND; }
    g->m = movie_open(host);
    if (!g->m) { LOG("dshow: RenderFile(%s): not an MPEG-1 movie", win); return E_FAIL; }
    movie_on_end(g->m, graph_event, (void *)(intptr_t)(g - graphs));
    movie_set_volume(g->m, g->volume);
    return S_OK;
}

// ---- IMediaControl ---------------------------------------------------------------------------------------------
#define IMediaControl_QueryInterface graph_QueryInterface
#define IMediaControl_AddRef graph_AddRef
#define IMediaControl_Release graph_Release
static u32 set_state(u32 *a, int st) { graph *g = GR(a); if (!g->m) return E_FAIL; movie_set_state(g->m, st); return S_OK; }
static u32 IMediaControl_Run(u32 *a) { return set_state(a, MOVIE_RUNNING); }
static u32 IMediaControl_Pause(u32 *a) { return set_state(a, MOVIE_PAUSED); }
static u32 IMediaControl_Stop(u32 *a) { return set_state(a, MOVIE_STOPPED); }
static u32 IMediaControl_StopWhenReady(u32 *a) { return set_state(a, MOVIE_STOPPED); }
static u32 IMediaControl_GetState(u32 *a) {   // (msTimeout, pfs)
    graph *g = GR(a);
    if (!a[2]) return E_POINTER;
    GU32(a[2]) = g->m ? (u32)movie_state(g->m) : MOVIE_STOPPED;
    return S_OK;
}

// ---- IMediaEventEx ---------------------------------------------------------------------------------------------
#define IMediaEventEx_QueryInterface graph_QueryInterface
#define IMediaEventEx_AddRef graph_AddRef
#define IMediaEventEx_Release graph_Release
static u32 IMediaEventEx_GetEventHandle(u32 *a) { if (!a[1]) return E_POINTER; GU32(a[1]) = GR(a)->ev_handle; return S_OK; }
static u32 IMediaEventEx_GetEvent(u32 *a) {   // (lEventCode, lParam1, lParam2, msTimeout)
    graph *g = GR(a);
    for (u32 waited = 0;; waited++) {
        pthread_mutex_lock(&k32_mtx);
        if (g->evn) {
            u32 code = g->evq[0];
            memmove(g->evq, g->evq + 1, --g->evn * sizeof g->evq[0]);
            kobj *o = h_get(g->ev_handle, HT_EVENT);
            if (o && !g->evn) o->signaled = 0;
            pthread_mutex_unlock(&k32_mtx);
            if (a[1]) GU32(a[1]) = code;
            if (a[2]) GU32(a[2]) = 0;
            if (a[3]) GU32(a[3]) = 0;
            return S_OK;
        }
        pthread_mutex_unlock(&k32_mtx);
        if (waited >= a[4]) return E_ABORT;
        usleep(1000);
    }
}
static u32 IMediaEventEx_FreeEventParams(u32 *a) { return S_OK; }
static u32 IMediaEventEx_SetNotifyWindow(u32 *a) {   // (hwnd, lMsg, lInstanceData)
    graph *g = GR(a);
    pthread_mutex_lock(&k32_mtx); g->notify_hwnd = a[1]; g->notify_msg = a[2]; g->notify_data = a[3]; pthread_mutex_unlock(&k32_mtx);
    return S_OK;
}
static u32 IMediaEventEx_SetNotifyFlags(u32 *a) { return S_OK; }

// ---- IMediaSeeking ---------------------------------------------------------------------------------------------
#define IMediaSeeking_QueryInterface graph_QueryInterface
#define IMediaSeeking_AddRef graph_AddRef
#define IMediaSeeking_Release graph_Release
static void put_i64(u32 ga, double seconds) { i64 v = (i64)(seconds * UNITS + 0.5); memcpy(G(ga), &v, 8); }
static u32 IMediaSeeking_GetDuration(u32 *a) { graph *g = GR(a); if (!g->m || !a[1]) return E_FAIL; put_i64(a[1], movie_duration(g->m)); return S_OK; }
static u32 IMediaSeeking_GetStopPosition(u32 *a) { return IMediaSeeking_GetDuration(a); }
static u32 IMediaSeeking_GetCurrentPosition(u32 *a) { graph *g = GR(a); if (!g->m || !a[1]) return E_FAIL; put_i64(a[1], movie_position(g->m)); return S_OK; }
static u32 IMediaSeeking_GetPositions(u32 *a) {   // (pCurrent, pStop)
    graph *g = GR(a); if (!g->m) return E_FAIL;
    if (a[1]) put_i64(a[1], movie_position(g->m));
    if (a[2]) put_i64(a[2], movie_duration(g->m));
    return S_OK;
}
static u32 IMediaSeeking_SetPositions(u32 *a) {   // (pCurrent, dwCurrentFlags, pStop, dwStopFlags)
    graph *g = GR(a); if (!g->m) return E_FAIL;
    u32 mode = a[2] & 3;   // 0 no change, 1 absolute, 2 relative to the current position
    if (mode && a[1]) {
        i64 v; memcpy(&v, G(a[1]), 8);
        movie_seek(g->m, (mode == 1 ? 0 : movie_position(g->m)) + v / UNITS);
    }
    if (a[4] & 3) { static int once; if (!once++) LOG("dshow: SetPositions with a stop position (flags %x) is ignored", a[4]); }
    return S_OK;
}
static u32 IMediaSeeking_SetTimeFormat(u32 *a) { return S_OK; }   // only TIME_FORMAT_MEDIA_TIME is ever asked for
static u32 IMediaSeeking_SetRate(u32 *a) { return S_OK; }

// ---- IBasicVideo / IBasicAudio ------------------------------------------------------------------------------------
#define IBasicVideo_QueryInterface graph_QueryInterface
#define IBasicVideo_AddRef graph_AddRef
#define IBasicVideo_Release graph_Release
static u32 IBasicVideo_get_VideoWidth(u32 *a) { graph *g = GR(a); if (!g->m || !a[1]) return E_FAIL; GU32(a[1]) = (u32)movie_width(g->m); return S_OK; }
static u32 IBasicVideo_get_VideoHeight(u32 *a) { graph *g = GR(a); if (!g->m || !a[1]) return E_FAIL; GU32(a[1]) = (u32)movie_height(g->m); return S_OK; }
static u32 IBasicVideo_GetVideoSize(u32 *a) {
    graph *g = GR(a); if (!g->m) return E_FAIL;
    if (a[1]) GU32(a[1]) = (u32)movie_width(g->m);
    if (a[2]) GU32(a[2]) = (u32)movie_height(g->m);
    return S_OK;
}
static u32 IBasicVideo_get_AvgTimePerFrame(u32 *a) { graph *g = GR(a); if (!g->m || !a[1]) return E_FAIL; double d = 1.0 / movie_fps(g->m); memcpy(G(a[1]), &d, 8); return S_OK; }

#define IBasicAudio_QueryInterface graph_QueryInterface
#define IBasicAudio_AddRef graph_AddRef
#define IBasicAudio_Release graph_Release
static u32 IBasicAudio_put_Volume(u32 *a) { graph *g = GR(a); g->volume = (i32)a[1]; if (g->m) movie_set_volume(g->m, g->volume); return S_OK; }
static u32 IBasicAudio_get_Volume(u32 *a) { if (!a[1]) return E_POINTER; GU32(a[1]) = (u32)GR(a)->volume; return S_OK; }
static u32 IBasicAudio_put_Balance(u32 *a) { return S_OK; }
static u32 IBasicAudio_get_Balance(u32 *a) { if (!a[1]) return E_POINTER; GU32(a[1]) = 0; return S_OK; }

// ---- sample grabber: IBaseFilter + ISampleGrabber -------------------------------------------------------------------
static u32 grabber_QueryInterface(u32 *a) {
    int si = ((dso *)G(a[0]))->host;
    int kind = guid_eq(a[1], &IID_ISampleGrabber_) ? K_GRAB : guid_eq(a[1], &IID_IBaseFilter_) || guid_eq(a[1], &IID_IUnknown_) ? K_FILTER : -1;
    if (kind < 0) { char s[40]; if (hle_trace) LOG("dshow: grabber QueryInterface(%s) -> E_NOINTERFACE", guid_str(a[1], s)); GU32(a[2]) = 0; return E_NOINTERFACE; }
    grabbers[si].refs++; GU32(a[2]) = grabber_obj(si, kind); return S_OK;
}
static u32 grabber_AddRef(u32 *a) { return ++SG(a)->refs; }
static u32 grabber_Release(u32 *a) { int si = ((dso *)G(a[0]))->host; u32 left = grabbers[si].refs - 1; grabber_unref(si); return left; }
#define IBaseFilter_QueryInterface grabber_QueryInterface
#define IBaseFilter_AddRef grabber_AddRef
#define IBaseFilter_Release grabber_Release
#define ISampleGrabber_QueryInterface grabber_QueryInterface
#define ISampleGrabber_AddRef grabber_AddRef
#define ISampleGrabber_Release grabber_Release

static movie *grabber_movie(u32 *a) { grabber *s = SG(a); return s->graph >= 0 ? graphs[s->graph].m : NULL; }
static u32 ISampleGrabber_SetOneShot(u32 *a) { return S_OK; }
static u32 ISampleGrabber_SetBufferSamples(u32 *a) { return S_OK; }   // the current picture is always kept
// The game asks for RGB24 and, when the grabber is not connected yet (always, at that point), for RGB32. The
// connected type is RGB32 whatever was asked for; the game reads the format back from it.
static u32 ISampleGrabber_SetMediaType(u32 *a) { return S_OK; }
static u32 ISampleGrabber_GetConnectedMediaType(u32 *a) {   // (AM_MEDIA_TYPE *pType)
    movie *m = grabber_movie(a);
    if (!m) return VFW_E_NOT_CONNECTED;
    if (!a[1]) return E_POINTER;
    int w = movie_width(m), h = movie_height(m);
    VIDEOINFOHEADER_ *vi = galloc(sizeof *vi);   // the game frees it with CoTaskMemFree
    vi->rcSource[2] = vi->rcTarget[2] = w; vi->rcSource[3] = vi->rcTarget[3] = h;
    vi->AvgTimePerFrame = (i64)(UNITS / movie_fps(m) + 0.5);
    vi->biSize = 40; vi->biWidth = w; vi->biHeight = h;   // positive height: rows are stored bottom-up
    vi->biPlanes = 1; vi->biBitCount = 32; vi->biSizeImage = (u32)(w * h * 4);
    AM_MEDIA_TYPE_ *mt = G(a[1]);
    memset(mt, 0, sizeof *mt);
    mt->majortype = MEDIATYPE_Video_; mt->subtype = MEDIASUBTYPE_RGB32_; mt->formattype = FORMAT_VideoInfo_;
    mt->bFixedSizeSamples = 1; mt->lSampleSize = vi->biSizeImage;
    mt->cbFormat = sizeof *vi; mt->pbFormat = GA(vi);
    return S_OK;
}
static u32 ISampleGrabber_GetCurrentBuffer(u32 *a) {   // (long *pBufferSize, long *pBuffer)
    movie *m = grabber_movie(a);
    if (!m) return VFW_E_NOT_CONNECTED;
    if (!a[1]) return E_POINTER;
    u32 w = (u32)movie_width(m), h = (u32)movie_height(m), need = w * h * 4;
    if (!a[2]) { GU32(a[1]) = need; return S_OK; }
    if (GU32(a[1]) < need) return E_OUTOFMEMORY;
    if (!movie_frame(m, (u8 *)G(a[2]) + (size_t)(h - 1) * w * 4, -(int)(w * 4))) return VFW_E_WRONG_STATE;   // nothing decoded yet
    GU32(a[1]) = need;
    return S_OK;
}

// ---- creation (called by ole32!CoCreateInstance) ------------------------------------------------------------------------
static int movies_off(void) {
    static int off = -1;
    if (off < 0) {
        char p[1024];
        off = getenv("MBAA_NOMOVIE") != NULL || win_path(".\\nomovie.txt", p, sizeof p);
        if (off) LOG("dshow: movies are switched off (MBAA_NOMOVIE or nomovie.txt)");
    }
    return off;
}
u32 dshow_create(u32 clsid, u32 iid, u32 out) {
    if (guid_eq(clsid, &CLSID_FilterGraph_) && !movies_off()) {
        for (int i = 0; i < MAX_GRAPHS; i++) if (!graphs[i].used) {
            graph *g = &graphs[i];
            memset(g, 0, sizeof *g);
            g->used = 1; g->refs = 1; g->grabber = -1;
            kobj *o = calloc(1, sizeof *o); o->type = HT_EVENT; o->manual = 1;
            g->ev_handle = h_alloc(o);
            GU32(out) = graph_obj(i, K_GRAPH);
            return S_OK;
        }
        DIE("dshow: more than %d filter graphs open", MAX_GRAPHS);
    }
    if (guid_eq(clsid, &CLSID_SampleGrabber_) && !movies_off()) {
        for (int i = 0; i < MAX_GRAPHS; i++) if (!grabbers[i].used) {
            grabber *s = &grabbers[i];
            memset(s, 0, sizeof *s);
            s->used = 1; s->refs = 1; s->graph = -1;
            GU32(out) = grabber_obj(i, guid_eq(iid, &IID_ISampleGrabber_) ? K_GRAB : K_FILTER);
            return S_OK;
        }
        DIE("dshow: more than %d sample grabbers open", MAX_GRAPHS);
    }
    return REGDB_E_CLASSNOTREG;
}

// ---- vtables (checked by tools/com_vtables.py) --------------------------------------------------------------------------
const hle_entry graph_vt[] = {   // vtable: IGraphBuilder
    IMPL(IGraphBuilder, QueryInterface, 3), IMPL(IGraphBuilder, AddRef, 1), IMPL(IGraphBuilder, Release, 1),
    IMPL(IGraphBuilder, AddFilter, 3), IMPL(IGraphBuilder, RemoveFilter, 2), METHOD_TODO(IGraphBuilder, EnumFilters, 2),
    METHOD_TODO(IGraphBuilder, FindFilterByName, 3), METHOD_TODO(IGraphBuilder, ConnectDirect, 4),
    METHOD_TODO(IGraphBuilder, Reconnect, 2), METHOD_TODO(IGraphBuilder, Disconnect, 2),
    METHOD_TODO(IGraphBuilder, SetDefaultSyncSource, 1), METHOD_TODO(IGraphBuilder, Connect, 3),
    METHOD_TODO(IGraphBuilder, Render, 2), IMPL(IGraphBuilder, RenderFile, 3),
    METHOD_TODO(IGraphBuilder, AddSourceFilter, 4), METHOD_TODO(IGraphBuilder, SetLogFile, 2),
    METHOD_TODO(IGraphBuilder, Abort, 1), METHOD_TODO(IGraphBuilder, ShouldOperationContinue, 1),
};
const int graph_vt_n = sizeof(graph_vt) / sizeof(graph_vt[0]);

const hle_entry control_vt[] = {   // vtable: IMediaControl
    IMPL(IMediaControl, QueryInterface, 3), IMPL(IMediaControl, AddRef, 1), IMPL(IMediaControl, Release, 1),
    METHOD_TODO(IMediaControl, GetTypeInfoCount, 2), METHOD_TODO(IMediaControl, GetTypeInfo, 4),
    METHOD_TODO(IMediaControl, GetIDsOfNames, 6), METHOD_TODO(IMediaControl, Invoke, 9),
    IMPL(IMediaControl, Run, 1), IMPL(IMediaControl, Pause, 1), IMPL(IMediaControl, Stop, 1),
    IMPL(IMediaControl, GetState, 3), METHOD_TODO(IMediaControl, RenderFile, 2),
    METHOD_TODO(IMediaControl, AddSourceFilter, 3), METHOD_TODO(IMediaControl, get_FilterCollection, 2),
    METHOD_TODO(IMediaControl, get_RegFilterCollection, 2), IMPL(IMediaControl, StopWhenReady, 1),
};
const int control_vt_n = sizeof(control_vt) / sizeof(control_vt[0]);

const hle_entry event_vt[] = {   // vtable: IMediaEventEx
    IMPL(IMediaEventEx, QueryInterface, 3), IMPL(IMediaEventEx, AddRef, 1), IMPL(IMediaEventEx, Release, 1),
    METHOD_TODO(IMediaEventEx, GetTypeInfoCount, 2), METHOD_TODO(IMediaEventEx, GetTypeInfo, 4),
    METHOD_TODO(IMediaEventEx, GetIDsOfNames, 6), METHOD_TODO(IMediaEventEx, Invoke, 9),
    IMPL(IMediaEventEx, GetEventHandle, 2), IMPL(IMediaEventEx, GetEvent, 5),
    METHOD_TODO(IMediaEventEx, WaitForCompletion, 3), METHOD_TODO(IMediaEventEx, CancelDefaultHandling, 2),
    METHOD_TODO(IMediaEventEx, RestoreDefaultHandling, 2), IMPL(IMediaEventEx, FreeEventParams, 4),
    IMPL(IMediaEventEx, SetNotifyWindow, 4), IMPL(IMediaEventEx, SetNotifyFlags, 2),
    METHOD_TODO(IMediaEventEx, GetNotifyFlags, 2),
};
const int event_vt_n = sizeof(event_vt) / sizeof(event_vt[0]);

const hle_entry seek_vt[] = {   // vtable: IMediaSeeking
    IMPL(IMediaSeeking, QueryInterface, 3), IMPL(IMediaSeeking, AddRef, 1), IMPL(IMediaSeeking, Release, 1),
    METHOD_TODO(IMediaSeeking, GetCapabilities, 2), METHOD_TODO(IMediaSeeking, CheckCapabilities, 2),
    METHOD_TODO(IMediaSeeking, IsFormatSupported, 2), METHOD_TODO(IMediaSeeking, QueryPreferredFormat, 2),
    METHOD_TODO(IMediaSeeking, GetTimeFormat, 2), METHOD_TODO(IMediaSeeking, IsUsingTimeFormat, 2),
    IMPL(IMediaSeeking, SetTimeFormat, 2), IMPL(IMediaSeeking, GetDuration, 2),
    IMPL(IMediaSeeking, GetStopPosition, 2), IMPL(IMediaSeeking, GetCurrentPosition, 2),
    METHOD_TODO(IMediaSeeking, ConvertTimeFormat, 6), IMPL(IMediaSeeking, SetPositions, 5),
    IMPL(IMediaSeeking, GetPositions, 3), METHOD_TODO(IMediaSeeking, GetAvailable, 3),
    IMPL(IMediaSeeking, SetRate, 3), METHOD_TODO(IMediaSeeking, GetRate, 2), METHOD_TODO(IMediaSeeking, GetPreroll, 2),
};
const int seek_vt_n = sizeof(seek_vt) / sizeof(seek_vt[0]);

const hle_entry bvideo_vt[] = {   // vtable: IBasicVideo
    IMPL(IBasicVideo, QueryInterface, 3), IMPL(IBasicVideo, AddRef, 1), IMPL(IBasicVideo, Release, 1),
    METHOD_TODO(IBasicVideo, GetTypeInfoCount, 2), METHOD_TODO(IBasicVideo, GetTypeInfo, 4),
    METHOD_TODO(IBasicVideo, GetIDsOfNames, 6), METHOD_TODO(IBasicVideo, Invoke, 9),
    IMPL(IBasicVideo, get_AvgTimePerFrame, 2), METHOD_TODO(IBasicVideo, get_BitRate, 2),
    METHOD_TODO(IBasicVideo, get_BitErrorRate, 2), IMPL(IBasicVideo, get_VideoWidth, 2),
    IMPL(IBasicVideo, get_VideoHeight, 2), METHOD_TODO(IBasicVideo, put_SourceLeft, 2),
    METHOD_TODO(IBasicVideo, get_SourceLeft, 2), METHOD_TODO(IBasicVideo, put_SourceWidth, 2),
    METHOD_TODO(IBasicVideo, get_SourceWidth, 2), METHOD_TODO(IBasicVideo, put_SourceTop, 2),
    METHOD_TODO(IBasicVideo, get_SourceTop, 2), METHOD_TODO(IBasicVideo, put_SourceHeight, 2),
    METHOD_TODO(IBasicVideo, get_SourceHeight, 2), METHOD_TODO(IBasicVideo, put_DestinationLeft, 2),
    METHOD_TODO(IBasicVideo, get_DestinationLeft, 2), METHOD_TODO(IBasicVideo, put_DestinationWidth, 2),
    METHOD_TODO(IBasicVideo, get_DestinationWidth, 2), METHOD_TODO(IBasicVideo, put_DestinationTop, 2),
    METHOD_TODO(IBasicVideo, get_DestinationTop, 2), METHOD_TODO(IBasicVideo, put_DestinationHeight, 2),
    METHOD_TODO(IBasicVideo, get_DestinationHeight, 2), METHOD_TODO(IBasicVideo, SetSourcePosition, 5),
    METHOD_TODO(IBasicVideo, GetSourcePosition, 5), METHOD_TODO(IBasicVideo, SetDefaultSourcePosition, 1),
    METHOD_TODO(IBasicVideo, SetDestinationPosition, 5), METHOD_TODO(IBasicVideo, GetDestinationPosition, 5),
    METHOD_TODO(IBasicVideo, SetDefaultDestinationPosition, 1), IMPL(IBasicVideo, GetVideoSize, 3),
    METHOD_TODO(IBasicVideo, GetVideoPaletteEntries, 5), METHOD_TODO(IBasicVideo, GetCurrentImage, 3),
    METHOD_TODO(IBasicVideo, IsUsingDefaultSource, 1), METHOD_TODO(IBasicVideo, IsUsingDefaultDestination, 1),
};
const int bvideo_vt_n = sizeof(bvideo_vt) / sizeof(bvideo_vt[0]);

const hle_entry baudio_vt[] = {   // vtable: IBasicAudio
    IMPL(IBasicAudio, QueryInterface, 3), IMPL(IBasicAudio, AddRef, 1), IMPL(IBasicAudio, Release, 1),
    METHOD_TODO(IBasicAudio, GetTypeInfoCount, 2), METHOD_TODO(IBasicAudio, GetTypeInfo, 4),
    METHOD_TODO(IBasicAudio, GetIDsOfNames, 6), METHOD_TODO(IBasicAudio, Invoke, 9),
    IMPL(IBasicAudio, put_Volume, 2), IMPL(IBasicAudio, get_Volume, 2),
    IMPL(IBasicAudio, put_Balance, 2), IMPL(IBasicAudio, get_Balance, 2),
};
const int baudio_vt_n = sizeof(baudio_vt) / sizeof(baudio_vt[0]);

const hle_entry filter_vt[] = {   // vtable: IBaseFilter
    IMPL(IBaseFilter, QueryInterface, 3), IMPL(IBaseFilter, AddRef, 1), IMPL(IBaseFilter, Release, 1),
    METHOD_TODO(IBaseFilter, GetClassID, 2), METHOD_TODO(IBaseFilter, Stop, 1), METHOD_TODO(IBaseFilter, Pause, 1),
    METHOD_TODO(IBaseFilter, Run, 3), METHOD_TODO(IBaseFilter, GetState, 3), METHOD_TODO(IBaseFilter, SetSyncSource, 2),
    METHOD_TODO(IBaseFilter, GetSyncSource, 2), METHOD_TODO(IBaseFilter, EnumPins, 2),
    METHOD_TODO(IBaseFilter, FindPin, 3), METHOD_TODO(IBaseFilter, QueryFilterInfo, 2),
    METHOD_TODO(IBaseFilter, JoinFilterGraph, 3), METHOD_TODO(IBaseFilter, QueryVendorInfo, 2),
};
const int filter_vt_n = sizeof(filter_vt) / sizeof(filter_vt[0]);

const hle_entry sgrab_vt[] = {   // vtable: ISampleGrabber
    IMPL(ISampleGrabber, QueryInterface, 3), IMPL(ISampleGrabber, AddRef, 1), IMPL(ISampleGrabber, Release, 1),
    IMPL(ISampleGrabber, SetOneShot, 2), IMPL(ISampleGrabber, SetMediaType, 2),
    IMPL(ISampleGrabber, GetConnectedMediaType, 2), IMPL(ISampleGrabber, SetBufferSamples, 2),
    IMPL(ISampleGrabber, GetCurrentBuffer, 3), METHOD_TODO(ISampleGrabber, GetCurrentSample, 2),
    METHOD_TODO(ISampleGrabber, SetCallback, 3),
};
const int sgrab_vt_n = sizeof(sgrab_vt) / sizeof(sgrab_vt[0]);
