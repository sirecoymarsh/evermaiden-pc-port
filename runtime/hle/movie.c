// movie:: (nnMedia) implemented with FFmpeg: an Android MediaExtractor/MediaCodec-style API.
// The game owns the objects (vtable at +0); we keep host state at +8.
//
// Extractor slots: 4 GetTrackCount(int*), 5 GetTrackConfiguration(int, MediaData*), 6 SelectTrack(int),
//   9 GetSampleTrackIndex(size_t*), 10 Read(Buffer*), 11 Advance(), 12 GetSampleTime(int64*),
//   15 SetDataSource(DataSource*, const char* path).
// Decoder slots: 2 Configure(MediaData*), 3 RegisterClientEvents(EventType*[4]), 4 GetOutputFormat(MediaData*),
//   5 Start, 6 Stop, 8 Flush, 9 AcquireInputBufferIndex(int*, int*), 10 GetInputBuffer(int, Buffer*),
//   11 SendInputBufferForDecode(int, int off, int size, int64 time, uint32 flags),
//   12 AcquireOutputBufferIndex(int*, int64*, uint32*, int*), 13 GetOutputBuffer(int, Buffer*),
//   15 ReleaseOutputBufferIndex(int), 18 GetOutputBufferFormat(int, MediaData*).
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/time.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../hle.h"
#include "../settings.h"
#include "../evermaiden_movie.h"

#define MOVIE_EOS 4u

// ------------------------------------------------------------------ MediaData (8-byte handle)
typedef struct { char *key; char *sval; int64_t ival; bool is_str; } MdEntry;
typedef struct { MdEntry e[32]; int n; void *codecpar; int lyric_shift; } MediaData;

static MediaData *md(uint64_t guest) {
    MediaData **p = (MediaData **)(uintptr_t)guest;
    if (!*p) *p = calloc(1, sizeof(MediaData));
    return *p;
}
static void md_clear(MediaData *m) {
    for (int i = 0; i < m->n; i++) { free(m->e[i].key); free(m->e[i].sval); }
    m->n = 0;
    m->codecpar = NULL; m->lyric_shift=0;
}
static MdEntry *md_slot(MediaData *m, const char *k) {
    for (int i = 0; i < m->n; i++) if (!strcmp(m->e[i].key, k)) return &m->e[i];
    if (m->n == 32) return NULL;
    MdEntry *e = &m->e[m->n++];
    memset(e, 0, sizeof *e);
    e->key = strdup(k);
    return e;
}
static void md_set_int(MediaData *m, const char *k, int64_t v) { MdEntry *e = md_slot(m, k); if (e) { e->ival = v; e->is_str = false; } }
static void md_set_str(MediaData *m, const char *k, const char *v) {
    MdEntry *e = md_slot(m, k);
    if (e) { free(e->sval); e->sval = strdup(v); e->is_str = true; }
}

HLE_FUNC("_ZN5movie9MediaDataC1Ev", md_ctor) { *(uint64_t *)(uintptr_t)c->x[0] = (uint64_t)(uintptr_t)calloc(1, sizeof(MediaData)); }
HLE_FUNC("_ZN5movie9MediaDataC1ERKS0_", md_copy) {
    MediaData *src = md(c->x[1]), *dst = calloc(1, sizeof(MediaData));
    for (int i = 0; i < src->n; i++) {
        dst->e[i].key = strdup(src->e[i].key);
        dst->e[i].sval = src->e[i].sval ? strdup(src->e[i].sval) : NULL;
        dst->e[i].ival = src->e[i].ival;
        dst->e[i].is_str = src->e[i].is_str;
    }
    dst->n = src->n;
    dst->codecpar = src->codecpar; dst->lyric_shift=src->lyric_shift;
    *(uint64_t *)(uintptr_t)c->x[0] = (uint64_t)(uintptr_t)dst;
}
HLE_FUNC("_ZN5movie9MediaDataD1Ev", md_dtor) {
    MediaData *m = *(MediaData **)(uintptr_t)c->x[0];
    if (m) { md_clear(m); free(m); }
    *(uint64_t *)(uintptr_t)c->x[0] = 0;
}
HLE_FUNC("_ZN5movie9MediaData5ClearEv", md_clear_hle) { md_clear(md(c->x[0])); }
HLE_FUNC("_ZNK5movie9MediaData9FindInt32EPKcPi", md_find_int32) {
    MediaData *m = md(c->x[0]);
    const char *k = (const char *)(uintptr_t)c->x[1];
    for (int i = 0; i < m->n; i++)
        if (!m->e[i].is_str && !strcmp(m->e[i].key, k)) {
            if (getenv("EVERMAIDEN_MOVIE_TRACE")) LOG("[movie-md] %s = %lld\n", k, (long long)m->e[i].ival);
            *(int32_t *)(uintptr_t)c->x[2] = (int32_t)m->e[i].ival; c->x[0] = 1; return;
        }
    if (getenv("EVERMAIDEN_MOVIE_TRACE")) LOG("[movie-md] missing %s\n", k);
    c->x[0] = 0;
}
// (EVERMAIDEN) the 64-bit lookup (durationUs): left to the SDK's own it read our MediaData as its NnMediaData and crashed
HLE_FUNC("_ZNK5movie9MediaData9FindInt64EPKcPl", md_find_int64) {
    MediaData *m = md(c->x[0]);
    const char *k = (const char *)(uintptr_t)c->x[1];
    for (int i = 0; i < m->n; i++)
        if (!m->e[i].is_str && !strcmp(m->e[i].key, k)) { *(int64_t *)(uintptr_t)c->x[2] = m->e[i].ival; c->x[0] = 1; return; }
    c->x[0] = 0;
}
HLE_FUNC("_ZNK5movie9MediaData10FindStringEPKcPS2_", md_find_string) {
    MediaData *m = md(c->x[0]);
    const char *k = (const char *)(uintptr_t)c->x[1];
    for (int i = 0; i < m->n; i++)
        if (m->e[i].is_str && !strcmp(m->e[i].key, k)) { *(uint64_t *)(uintptr_t)c->x[2] = (uint64_t)(uintptr_t)m->e[i].sval; c->x[0] = 1; return; }
    c->x[0] = 0;
}

// ------------------------------------------------------------------ Buffer (opaque, <= 0x40 bytes)
typedef struct {
    uint64_t base, capacity;
    int32_t offset, size;
    int64_t i64;
    uint32_t u32;
    int32_t i32;
} MBuffer;
_Static_assert(sizeof(MBuffer) <= 0x40, "movie::Buffer size");
#define BUF(x) ((MBuffer *)(uintptr_t)(x))

HLE_FUNC("_ZN5movie6BufferC1Ev", buf_ctor) { memset(BUF(c->x[0]), 0, sizeof(MBuffer)); }
HLE_FUNC("_ZN5movie6BufferC1EPvm", buf_ctor_ext) {
    MBuffer *b = BUF(c->x[0]);
    memset(b, 0, sizeof *b);
    b->base = c->x[1];
    b->capacity = c->x[2];
    b->size = (int32_t)c->x[2];
}
HLE_FUNC("_ZN5movie6BufferC1Em", buf_ctor_alloc) {
    MBuffer *b = BUF(c->x[0]);
    memset(b, 0, sizeof *b);
    b->base = (uint64_t)(uintptr_t)calloc(1, c->x[1] + 64);
    b->capacity = c->x[1];
    b->size = (int32_t)c->x[1];
}
HLE_FUNC("_ZN5movie6BufferC1ERKS0_", buf_copy) { *BUF(c->x[0]) = *BUF(c->x[1]); }
HLE_FUNC("_ZN5movie6BufferaSERKS0_", buf_assign) { *BUF(c->x[0]) = *BUF(c->x[1]); }
HLE_FUNC("_ZN5movie6BufferD1Ev", buf_dtor) { (void)c; }
HLE_FUNC("_ZNK5movie6Buffer4BaseEv", buf_base) { c->x[0] = BUF(c->x[0])->base; }
HLE_FUNC("_ZNK5movie6Buffer4SizeEv", buf_size) { c->x[0] = (uint32_t)BUF(c->x[0])->size; }
HLE_FUNC("_ZNK5movie6Buffer6OffsetEv", buf_offset) { c->x[0] = (uint32_t)BUF(c->x[0])->offset; }
HLE_FUNC("_ZNK5movie6Buffer8CapacityEv", buf_capacity) { c->x[0] = BUF(c->x[0])->capacity; }
HLE_FUNC("_ZN5movie6Buffer8SetRangeEii", buf_set_range) { BUF(c->x[0])->offset = (int32_t)c->x[1]; BUF(c->x[0])->size = (int32_t)c->x[2]; }
HLE_FUNC("_ZN5movie6Buffer18SetDataAndCapacityEPvm", buf_set_data) {
    MBuffer *b = BUF(c->x[0]);
    b->base = c->x[1];
    b->capacity = c->x[2];
}
HLE_FUNC("_ZN5movie6Buffer12SetInt64DataEl", buf_set_i64) { BUF(c->x[0])->i64 = (int64_t)c->x[1]; }
HLE_FUNC("_ZNK5movie6Buffer12GetInt64DataEv", buf_get_i64) { c->x[0] = (uint64_t)BUF(c->x[0])->i64; }
HLE_FUNC("_ZN5movie6Buffer13SetUint32DataEj", buf_set_u32) { BUF(c->x[0])->u32 = (uint32_t)c->x[1]; }
HLE_FUNC("_ZNK5movie6Buffer13GetUint32DataEv", buf_get_u32) { c->x[0] = BUF(c->x[0])->u32; }
HLE_FUNC("_ZN5movie6Buffer12SetInt32DataEi", buf_set_i32) { BUF(c->x[0])->i32 = (int32_t)c->x[1]; }

HLE_FUNC("_ZN5movie12SetAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", movie_set_allocator) { (void)c; }
HLE_FUNC("_ZN5movie17SetThreadPriorityEi", movie_set_thread_priority) { (void)c; }
HLE_FUNC("_ZN5movie17GetThreadPriorityEv", movie_get_thread_priority) { c->x[0] = 16; }

// ------------------------------------------------------------------ helpers
static uint64_t make_vtable(HostFn *fns, int n, const char *prefix) {
    uint64_t *t = hle_alloc(64 * 8);
    char name[96];
    for (int i = 0; i < 64; i++) {
        snprintf(name, sizeof name, "<%s slot %d>", prefix, i);
        t[i] = hle_register(name, i < n ? fns[i] : NULL);
    }
    return (uint64_t)(uintptr_t)t;
}

// The game reads the audio and video tracks from different threads; FFmpeg's demuxer is not thread-safe.
static pthread_mutex_t ex_lock = PTHREAD_MUTEX_INITIALIZER;

static void *self_state(Cpu *c) { return (void *)(uintptr_t)((uint64_t *)(uintptr_t)c->x[0])[1]; }

static void signal_guest_event(Cpu *c, uint64_t event) {
    if (!event) return;
    uint64_t saved[8];
    memcpy(saved, c->x, sizeof saved);
    c->x[0] = event;
    guest_call(c, guest_sym("_ZN2nn2os11SignalEventEPNS0_9EventTypeE"));
    memcpy(c->x, saved, sizeof saved);
}

static void ok(Cpu *c) { c->x[0] = 0; }

// ------------------------------------------------------------------ Extractor
typedef struct {
    AVFormatContext *fmt;
    int map[16], ntracks;  // exposed track -> stream
    uint64_t selected;  // bitmask of streams
    AVPacket *pkt;
    bool have_pkt, eof;
    int lyric_shift;
    int watched_index;  // movie-room listing: native intro packets or ending EOF
    bool skippable;  // the launch opening (forced on the first launch, no save yet): A / B / + ends it
    // (EVERMAIDEN) SetDataSource(const void*, int): a movie the game holds in its own memory, read through avio
    AVIOContext *avio;
    const uint8_t *mem;
    int64_t mem_size, mem_pos;
} Extractor;

// A replaced or destroyed source: its last packet, the demuxer and (memory sources) the reader go.
static void ex_close_source(Extractor *e) {
    if (e->pkt) av_packet_free(&e->pkt);
    if (e->fmt) avformat_close_input(&e->fmt);
    if (e->avio) { av_freep(&e->avio->buffer); avio_context_free(&e->avio); }
    e->mem = NULL; e->lyric_shift=0;
    e->watched_index = -1;
}

static int mem_read(void *opaque, uint8_t *buf, int n) {
    Extractor *e = opaque;
    int64_t left = e->mem_size - e->mem_pos;
    if (left <= 0) return AVERROR_EOF;
    if (n > left) n = (int)left;
    memcpy(buf, e->mem + e->mem_pos, (size_t)n);
    e->mem_pos += n;
    return n;
}

static int64_t mem_seek(void *opaque, int64_t off, int whence) {
    Extractor *e = opaque;
    if (whence == AVSEEK_SIZE) return e->mem_size;
    whence &= ~AVSEEK_FORCE;
    int64_t p = whence == SEEK_SET ? off : whence == SEEK_CUR ? e->mem_pos + off : e->mem_size + off;
    if (p < 0 || p > e->mem_size) return -1;
    return e->mem_pos = p;
}

static bool g_skip_held;           // ex_fill: A / B held at the last look
static int g_pkt_tens[16];         // (EVERMAIDEN, timing log) per stream: the last 10 s mark logged
static double g_skip_pressed_at;    // when they were pressed (0 = not yet)

static void ex_fill(Extractor *e) {
    if (!e->fmt || !e->pkt) { e->eof = true; return; }
    if (e->skippable && !e->eof) {
        // the game skips the opening with Plus (once a save exists); A and B do too (we press Plus for it)
        extern uint64_t input_buttons_now(void);
        extern volatile int g_inject_plus;
        bool held = g_skip_held;
        double pressed_at = g_skip_pressed_at;
        uint64_t b = input_buttons_now();
        bool now = (b & ((1u << 0) | (1u << 1) | (1u << 10))) != 0;  // A / B / Plus
        if (now && !held) {
            LOG("[movie] opening: A/B/+ -> Plus (skip)\n");
            if (b & 3) g_inject_plus = 1;
            if (!pressed_at) pressed_at = av_gettime_relative() / 1e6;
        }
        held = now;
        // With no save file yet the game ignores Plus (first viewing can't be skipped): if the movie still plays
        // half a second after the press, jump to its last half second so it ends the normal way (ending the
        // stream outright makes the game restart it).
        if (pressed_at && av_gettime_relative() / 1e6 - pressed_at > 0.5 && e->fmt->duration > 1000000) {
            pressed_at = 0;
            int64_t to = e->fmt->duration - 500000;
            if (av_seek_frame(e->fmt, -1, to, AVSEEK_FLAG_BACKWARD) >= 0) {
                if (e->have_pkt) { av_packet_unref(e->pkt); e->have_pkt = false; }
                LOG("[movie] opening: still playing -> seek to the end\n");
            }
            e->skippable = false;  // (done: later presses on the title / file select are the menus' own)
        }
        g_skip_held = held, g_skip_pressed_at = pressed_at;
    }
    while (!e->have_pkt && !e->eof) {
        int read_status = av_read_frame(e->fmt, e->pkt);
        if (read_status < 0) {
            e->eof = true;
            if (read_status == AVERROR_EOF && e->watched_index >= 2) em_movie_watched(e->watched_index);
            e->watched_index = -1;
            LOG("[movie] extractor: end of the file\n");
            break;
        }
        {   // (EVERMAIDEN, timing log) each stream's packet time every 10 s of movie
            AVStream *st = e->fmt->streams[e->pkt->stream_index];
            int si = e->pkt->stream_index & 15;
            double t = e->pkt->pts != AV_NOPTS_VALUE ? e->pkt->pts * av_q2d(st->time_base) : -1;
            if (t >= 0 && (int)(t / 10) > g_pkt_tens[si]) {
                g_pkt_tens[si] = (int)(t / 10);
                LOG("[movie] stream %d (%s) packet at %.0f s%s\n", si, st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO ?
                    "video" : "audio", t, e->selected & (1ull << e->pkt->stream_index) ? "" : " (not selected)");
            }
        }
        if (e->selected & (1ull << e->pkt->stream_index)) e->have_pkt = true;
        else av_packet_unref(e->pkt);
        { extern _Atomic uint64_t g_vn_movie_ns; extern uint64_t plat_now_ns(void); g_vn_movie_ns = plat_now_ns(); }  // (EVERMAIDEN autoplay)
    }
}

// The original files use two edits of the same vocal track. Unknown replacement
// videos (including the independently subtitled opening) keep their own timing.
static int song_edit(const uint8_t *head,int64_t size) {
    if (size!=46443063 && size!=45131739 && size!=45119507 && size!=44829118) return 0;
    uint32_t tag=2166136261u;
    for (int i=0;i<4096;i++) tag=(tag^head[i])*16777619u;
    if (size==46443063 && tag==0x657ebd58u) return 280;
    return ((size==45131739 && tag==0x82d29c1cu) || (size==45119507 && tag==0xbcc7bb60u) ||
            (size==44829118 && tag==0xdd09b7a2u)) ? -1720 : 0;
}
static void ex_set_data_source(Cpu *c) {
    Extractor *e = self_state(c);
    const char *path = (const char *)(uintptr_t)c->x[2];
    memset(g_pkt_tens, 0, sizeof g_pkt_tens);
    // Replacing a source also drops its last packet and track selection, including after a failed open.
    ex_close_source(e);
    e->selected = 0;
    e->ntracks = 0;
    e->have_pkt = e->eof = e->skippable = false;
    if (!path || !*path) { c->x[0] = 1; return; }
    // "rom:/region_common/movie/title.webm" -> extracted/romfs/region_common/movie/title.webm
    const char *rel = path && strstr(path, ":/") ? strstr(path, ":/") + 2 : path;
    char host[1024];
    snprintf(host, sizeof host, "%s/%s", g_romfs_dir, rel ? rel : "");
    {   // a replacement file stands in for the movie as for the romfs's other files (services/fs.c reads them in place)
        extern bool rando_romfs_override(const char *path, char *out, size_t cap);
        char alt[1024];
        struct stat sb;
        if (rel && rando_romfs_override(rel, alt, sizeof alt) && !stat(alt, &sb)) snprintf(host, sizeof host, "%s", alt);
    }
    LOG("[movie] open %s -> %s\n", path ? path : "(null)", host);
    { extern void pace_hitch(const char *why);  // nvn/pace.c
      pace_hitch("a movie"); }
    if (avformat_open_input(&e->fmt, host, NULL, NULL) < 0 || avformat_find_stream_info(e->fmt, NULL) < 0) {
        LOG("[movie] cannot open %s\n", host);
        if (e->fmt) avformat_close_input(&e->fmt);
        c->x[0] = 1;
        return;
    }
    e->pkt = av_packet_alloc();
    if (!e->pkt) { avformat_close_input(&e->fmt); c->x[0] = 1; return; }
    // the opening at launch can always be skipped, vanilla and randomizer (with no save yet the game forces it)
    e->watched_index = em_movie_index(rel);
    if (e->watched_index>=1 && e->fmt->pb) {
        // The probe uses an independent read so it cannot move the demuxer's cursor.
        FILE *source=fopen(host,"rb");
        if (source) {
            uint8_t first[4096];
            if (fread(first,1,sizeof first,source)==sizeof first)
                e->lyric_shift=song_edit(first,avio_size(e->fmt->pb));
            fclose(source);
        }
    }
    e->skippable = rel && strstr(rel, "movie/opening.webm");
    if (e->skippable) g_skip_pressed_at = 0;  // (a press that ended the title's attract replay isn't for this one)
    if (rel && strstr(rel, "movie/ending.webm")) { extern void run_timer_ending_movie(void); run_timer_ending_movie(); }  // (the run's end)
    if (rel && strstr(rel, "movie/title.webm")) { extern void run_timer_title(void); run_timer_title(); }  // (a new attempt next)
    for (unsigned i = 0; i < e->fmt->nb_streams && e->ntracks < 16; i++)
        if (e->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO ||
            (e->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && g_settings.movie_audio && !getenv("LARECOMP_NO_MOVIE_AUDIO")))
            e->map[e->ntracks++] = (int)i;
    c->x[0] = 0;
}

static void ex_get_track_count(Cpu *c) {
    Extractor *e = self_state(c);
    *(int32_t *)(uintptr_t)c->x[1] = e->fmt ? e->ntracks : 0;
    c->x[0] = 0;
}

static void ex_get_track_config(Cpu *c) {
    Extractor *e = self_state(c);
    int i = (int)c->x[1];
    MediaData *m = md(c->x[2]);
    md_clear(m);
    if (!e->fmt || i >= e->ntracks) { c->x[0] = 1; return; }
    AVStream *s = e->fmt->streams[e->map[i]];
    AVCodecParameters *p = s->codecpar;
    m->codecpar = p; m->lyric_shift=e->lyric_shift;
    if (p->codec_type == AVMEDIA_TYPE_VIDEO) {
        md_set_str(m, "mime", p->codec_id == AV_CODEC_ID_VP9 ? "video/x-vnd.on2.vp9" :
                              p->codec_id == AV_CODEC_ID_VP8 ? "video/x-vnd.on2.vp8" : "video/avc");
        md_set_int(m, "width", p->width);
        md_set_int(m, "height", p->height);
        // (EVERMAIDEN) The game's player shows a frame every 2 game frames for 29 / 30, every 4 for 14 / 15, every frame for
        // 59 / 60 - any other rate on its own timer, 1000 / rate ms apart (it reads it from the decoder's output format,
        // which repeats this one: dec_output_format). The rate the stream declares (av_guess_frame_rate), rounded:
        // 29.97 -> 30.
        AVRational fr = av_guess_frame_rate(e->fmt, s, NULL);
        int fps = fr.den > 0 && fr.num > 0 ? (int)(av_q2d(fr) + 0.5) : 30;
        static int logged;
        if (logged++ < 8)
            LOG("[movie] video track: frame rate %d (average %d/%d, declared %d/%d)\n", fps, s->avg_frame_rate.num,
                s->avg_frame_rate.den, s->r_frame_rate.num, s->r_frame_rate.den);
        md_set_int(m, "frame-rate", fps > 0 && fps <= 120 ? fps : 30);
    } else {
        md_set_str(m, "mime", p->codec_id == AV_CODEC_ID_VORBIS ? "audio/vorbis" : "audio/mp4a-latm");
        md_set_int(m, "sample-rate", p->sample_rate);
        md_set_int(m, "channel-count", p->ch_layout.nb_channels);
    }
    if (e->fmt->duration > 0) md_set_int(m, "durationUs", e->fmt->duration);
    c->x[0] = 0;
}

static void ex_select_track(Cpu *c) {
    Extractor *e = self_state(c);
    int i = (int)c->x[1];
    if (i >= 0 && i < e->ntracks) e->selected |= 1ull << e->map[i];
    c->x[0] = 0;
}

// (EVERMAIDEN) No sample to give: at the end of the file that is movie::Status 0x2000 - what the real library's
// NnMediaCommon::AndroidErrorToNnError makes of Android's ERROR_END_OF_STREAM (-1011). EVERMAIDEN's player waits for exactly
// that before it sends the decoders their end of stream: 1 (any other error) left it waiting on a black screen after
// the opening movie. (0x1000: the library's general error.)
static uint64_t ex_no_sample(const Extractor *e) { return e->fmt && e->eof ? 0x2000 : 0x1000; }

static void ex_get_sample_track(Cpu *c) {
    Extractor *e = self_state(c);
    ex_fill(e);
    if (!e->have_pkt) { c->x[0] = ex_no_sample(e); return; }
    uint64_t t = 0;
    for (int i = 0; i < e->ntracks; i++) if (e->map[i] == e->pkt->stream_index) t = (uint64_t)i;
    *(uint64_t *)(uintptr_t)c->x[1] = t;
    c->x[0] = 0;
}

static void ex_read(Cpu *c) {
    Extractor *e = self_state(c);
    MBuffer *b = BUF(c->x[1]);
    ex_fill(e);
    if (!e->have_pkt) { c->x[0] = ex_no_sample(e); return; }
    uint32_t n = (uint32_t)e->pkt->size;
    if (getenv("EVERMAIDEN_MOVIE_TRACE")) {
        static unsigned reads;
        if (reads++ < 120) LOG("[movie-pkt] read stream %d pts %lld size %u\n", e->pkt->stream_index, (long long)e->pkt->pts, n);
    }
    if (n > b->capacity) { LOG("[movie] packet %u > buffer %llu\n", n, b->capacity); n = (uint32_t)b->capacity; }
    memcpy((void *)(uintptr_t)b->base, e->pkt->data, n);
    if (n && e->watched_index >= 0 && e->watched_index < 2 &&
        e->fmt->streams[e->pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
        em_movie_watched(e->watched_index);
        e->watched_index = -1;
    }
    b->offset = 0;
    b->size = (int32_t)n;
    c->x[0] = 0;
}

static void ex_advance(Cpu *c) {
    Extractor *e = self_state(c);
    if (e->have_pkt) { av_packet_unref(e->pkt); e->have_pkt = false; }
    c->x[0] = 0;
}

static void ex_get_sample_time(Cpu *c) {
    Extractor *e = self_state(c);
    ex_fill(e);
    if (!e->have_pkt) { c->x[0] = ex_no_sample(e); return; }
    AVStream *s = e->fmt->streams[e->pkt->stream_index];
    int64_t ts = e->pkt->pts != AV_NOPTS_VALUE ? e->pkt->pts : e->pkt->dts;
    *(int64_t *)(uintptr_t)c->x[1] = av_rescale_q(ts, s->time_base, (AVRational){1, 1000000});
    c->x[0] = 0;
}

// slot 8: SeekTo(int64 timeUs)
static void ex_seek(Cpu *c) {
    Extractor *e = self_state(c);
    if (!e->fmt) { c->x[0] = 1; return; }
    if (e->have_pkt) { av_packet_unref(e->pkt); e->have_pkt = false; }
    e->eof = false;
    av_seek_frame(e->fmt, -1, (int64_t)c->x[1], AVSEEK_FLAG_BACKWARD);
    c->x[0] = 0;
}

// slot 14: GetCachedDuration(out1, int64* durationUs) -- local files are fully cached
static void ex_cached_duration(Cpu *c) {
    Extractor *e = self_state(c);
    int64_t dur = e->fmt && e->fmt->duration > 0 ? e->fmt->duration : INT64_MAX / 4;
    if (c->x[1]) *(int64_t *)(uintptr_t)c->x[1] = 1;
    if (c->x[2]) *(int64_t *)(uintptr_t)c->x[2] = dur;
    c->x[0] = 0;
}

// Movie objects of this boot (host side; a reboot mid-movie closes them): vtables live in the HLE heap.
static uint64_t g_ex_vt, g_dec_vt;
#define MAX_MOVIE_OBJS 32
static void *g_movie_objs[2][MAX_MOVIE_OBJS];  // [0] Extractor, [1] Decoder
static pthread_mutex_t g_movie_lock = PTHREAD_MUTEX_INITIALIZER;
static void movie_track(int kind, void *p, bool add) {
    pthread_mutex_lock(&g_movie_lock);
    for (int i = 0; i < MAX_MOVIE_OBJS; i++)
        if (g_movie_objs[kind][i] == (add ? NULL : p)) { g_movie_objs[kind][i] = add ? p : NULL; break; }
    pthread_mutex_unlock(&g_movie_lock);
}

static void ex_dtor(Cpu *c) {
    Extractor *e = self_state(c);
    if (e) ex_close_source(e);
    if (e) movie_track(0, e, false);
    c->x[0] = 0;
}

// slot 2: SetDataSource(const char *path) - the same as slot 15's path without a stream reader
static void ex_set_data_source_path(Cpu *c) {
    c->x[2] = c->x[1];
    ex_set_data_source(c);
}

// (EVERMAIDEN) slot 3: SetDataSource(const void *data, int size) - a whole movie file in guest memory (the game's
// transition clips, read out of its PAK archives)
static void ex_set_data_source_mem(Cpu *c) {
    Extractor *e = self_state(c);
    ex_close_source(e);
    e->selected = 0;
    e->ntracks = 0;
    e->have_pkt = e->eof = e->skippable = false;
    const uint8_t *data = (const uint8_t *)(uintptr_t)c->x[1];
    int64_t size = (int32_t)c->x[2];
    if (!data || size <= 0) { c->x[0] = 1; return; }
    e->mem = data, e->mem_size = size, e->mem_pos = 0;
    if (size>=4096) e->lyric_shift=song_edit(data,size);
    uint8_t *buf = av_malloc(32768);
    e->avio = buf ? avio_alloc_context(buf, 32768, 0, e, mem_read, NULL, mem_seek) : NULL;
    e->fmt = avformat_alloc_context();
    if (!e->avio || !e->fmt) {
        if (!e->avio) av_free(buf);
        ex_close_source(e);
        c->x[0] = 1;
        return;
    }
    e->fmt->pb = e->avio;
    LOG("[movie] open memory %p (%lld bytes)\n", (const void *)data, (long long)size);
    if (avformat_open_input(&e->fmt, NULL, NULL, NULL) < 0 || avformat_find_stream_info(e->fmt, NULL) < 0) {
        LOG("[movie] cannot open the movie in memory\n");
        ex_close_source(e);
        c->x[0] = 1;
        return;
    }
    e->pkt = av_packet_alloc();
    if (!e->pkt) { ex_close_source(e); c->x[0] = 1; return; }
    for (unsigned i = 0; i < e->fmt->nb_streams && e->ntracks < 16; i++)
        if (e->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO ||
            (e->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && g_settings.movie_audio && !getenv("LARECOMP_NO_MOVIE_AUDIO")))
            e->map[e->ntracks++] = (int)i;
    c->x[0] = 0;
}

static void movie_log_slot(Cpu *c) {
    static int n;
    if (n++ < 20) LOG("[movie] unimplemented virtual (lr=%llx)\n", c->x[30]);
    c->x[0] = 0;
}

#define EX_LOCKED(fn) \
    static void fn##_l(Cpu *c) { pthread_mutex_lock(&ex_lock); fn(c); pthread_mutex_unlock(&ex_lock); }
EX_LOCKED(ex_dtor)
EX_LOCKED(ex_get_track_count)
EX_LOCKED(ex_get_track_config)
EX_LOCKED(ex_select_track)
EX_LOCKED(ex_seek)
EX_LOCKED(ex_get_sample_track)
EX_LOCKED(ex_read)
EX_LOCKED(ex_advance)
EX_LOCKED(ex_get_sample_time)
EX_LOCKED(ex_cached_duration)
EX_LOCKED(ex_set_data_source)
EX_LOCKED(ex_set_data_source_path)
EX_LOCKED(ex_set_data_source_mem)

HLE_FUNC("_ZN5movie9ExtractorC1ENS_13ContainerTypeE", movie_extractor_ctor) {
    uint64_t vt = g_ex_vt;
    if (!vt) {
        HostFn f[16] = {ex_dtor_l, ex_dtor_l, ex_set_data_source_path_l, ex_set_data_source_mem_l, ex_get_track_count_l,
                        ex_get_track_config_l, ex_select_track_l, movie_log_slot, ex_seek_l, ex_get_sample_track_l,
                        ex_read_l, ex_advance_l, ex_get_sample_time_l, movie_log_slot, ex_cached_duration_l,
                        ex_set_data_source_l};
        vt = g_ex_vt = make_vtable(f, 16, "Extractor");
    }
    uint64_t *self = (uint64_t *)(uintptr_t)c->x[0];
    self[0] = vt;
    Extractor *e = calloc(1, sizeof(Extractor));
    self[1] = (uint64_t)(uintptr_t)e;
    movie_track(0, e, true);
}

// ------------------------------------------------------------------ Decoder
#define NIN 4
// (EVERMAIDEN) The game reads the movie's packets in file order and holds decoded frames until their time: with 6 outputs
// the video decoder kept refusing input, which held up the audio packets behind it too (the sound broke up), and the
// player waited out 2 s for frames before every movie (it began 2 s behind its sound).
#define NOUT 16
#define NPENDING 16

typedef struct {
    int idx;
    int64_t time;
    uint32_t flags;
} OutReady;

typedef struct {
    AVCodecContext *ctx;
    AVFrame *frame;
    AVPacket *pkt;
    bool video;
    uint32_t output_format;  // DecoderOutputFormat, supplied to the constructor
    bool output_logged;
    uint64_t events[4];  // input available, output available, format changed, error
    bool format_signalled;  // (EVERMAIDEN) format changed told once, before the first output (MediaCodec order)
    uint64_t t_configure;    // (EVERMAIDEN, timing log) plat_now_ns at Configure
    uint32_t c_in_ok, c_in_refused, c_sent, c_acq_out, c_released, c_report;  // (EVERMAIDEN, timing log) first 3 s
    uint8_t *in_mem[NIN];
    uint32_t in_cap;
    bool in_busy[NIN];
    int nout;  // (outputs in use: NOUT, or LARECOMP_MOVIE_OUTS for a comparison)
    uint8_t *out_mem[NOUT];
    uint32_t out_cap, out_size[NOUT];
    int lyric_shift;
    int64_t lyric_time[NOUT];
    bool out_busy[NOUT];
    OutReady ready[NOUT];
    int nready;
    int width, height, stride, sample_rate, channels;
    int frame_rate;  // (EVERMAIDEN) the track's, from Configure's format: told back in the output format (see there)
    struct SwsContext *sws;
    uint8_t *rgba;
    AVFrame *pending[NPENDING];
    int64_t pending_time[NPENDING];
    int npending;
    bool input_eos;
    bool eos_pending;
    int64_t eos_time;
    bool stopped;  // Stop / destroyed: no more events (see dec_stop)
    pthread_mutex_t lock;
} Decoder;

// Input / output buffers live in the HLE heap, which only a reboot frees: buffers of destroyed decoders are kept
// for the next movie (the title's attract loop replays the opening, ~37 MB of buffers per showing).
static struct { uint8_t *mem; uint32_t size; } g_buf_pool[128];
static int g_nbuf_pool;
static pthread_mutex_t g_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *buf_get(uint32_t size) {
    pthread_mutex_lock(&g_pool_lock);
    for (int i = 0; i < g_nbuf_pool; i++)
        if (g_buf_pool[i].size == size) {
            uint8_t *m = g_buf_pool[i].mem;
            g_buf_pool[i] = g_buf_pool[--g_nbuf_pool];
            pthread_mutex_unlock(&g_pool_lock);
            return m;
        }
    pthread_mutex_unlock(&g_pool_lock);
    return hle_alloc(size);
}
static void buf_put(uint8_t *m, uint32_t size) {
    if (!m) return;
    pthread_mutex_lock(&g_pool_lock);
    if (g_nbuf_pool < 128) g_buf_pool[g_nbuf_pool++].mem = m, g_buf_pool[g_nbuf_pool - 1].size = size;
    pthread_mutex_unlock(&g_pool_lock);
}

// Signal one of the game's decoder events unless the decoder was stopped. Under the lock so a Stop on another
// thread can't slip between the check and the signal.
static void dec_signal(Cpu *c, Decoder *d, int i) {
    pthread_mutex_lock(&d->lock);
    if (!d->stopped) signal_guest_event(c, d->events[i]);
    pthread_mutex_unlock(&d->lock);
}

// (EVERMAIDEN) Output available: the first time, "output format changed" comes first, as a MediaCodec decoder reports it.
// EVERMAIDEN's player counts a stream as ready only on that event and otherwise waited out a 5 s timeout at every movie.
static void dec_signal_output(Cpu *c, Decoder *d) {
    if (!d->format_signalled) {
        d->format_signalled = true;
        LOG("[movie] %s decoder: first output %.0f ms after Configure\n", d->video ? "video" : "audio",
            (plat_now_ns() - d->t_configure) / 1e6);
        dec_signal(c, d, 2);
    }
    dec_signal(c, d, 1);
}

typedef struct NvnTexture NvnTexture;
void renderer_upload_rgba(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride);
bool renderer_upload_nv12(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off);

static void dec_configure(Cpu *c) {
    Decoder *d = self_state(c);
    MediaData *m = md(c->x[1]);
    AVCodecParameters *p = m->codecpar;
    if (!p) { LOG("[movie] Configure without codec parameters\n"); c->x[0] = 1; return; }
    const AVCodec *codec = avcodec_find_decoder(p->codec_id);
    d->ctx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(d->ctx, p);
    d->ctx->thread_count = 4;
    if (avcodec_open2(d->ctx, codec, NULL) < 0) { LOG("[movie] cannot open decoder\n"); c->x[0] = 1; return; }
    d->frame = av_frame_alloc();
    d->pkt = av_packet_alloc();
    d->video = p->codec_type == AVMEDIA_TYPE_VIDEO;
    d->lyric_shift=d->video ? m->lyric_shift : 0;
    d->width = p->width;
    d->height = p->height;
    d->stride = (p->width + 255) & ~255;
    d->sample_rate = p->sample_rate;
    d->frame_rate = 0;
    for (int i = 0; i < m->n; i++)
        if (!m->e[i].is_str && !strcmp(m->e[i].key, "frame-rate")) d->frame_rate = (int)m->e[i].ival;
    d->channels = p->ch_layout.nb_channels;
    d->in_cap = d->video ? 4 << 20 : 256 << 10;
    d->out_cap = d->video ? (uint32_t)(d->stride * ((d->height + 15) & ~15) * 3 / 2) : 64 << 10;
    for (int i = 0; i < NIN; i++) d->in_mem[i] = buf_get(d->in_cap);
    const char *outs = getenv("LARECOMP_MOVIE_OUTS");
    d->nout = outs && atoi(outs) >= 2 && atoi(outs) <= NOUT ? atoi(outs) : NOUT;
    for (int i = 0; i < d->nout; i++) d->out_mem[i] = buf_get(d->out_cap);
    d->t_configure = plat_now_ns();
    LOG("[movie] decoder %s configured: %dx%d %d Hz %d ch\n", codec->name, d->width, d->height, d->sample_rate, d->channels);
    c->x[0] = 0;
}

static void dec_register_events(Cpu *c) {
    Decoder *d = self_state(c);
    memcpy(d->events, (void *)(uintptr_t)c->x[1], sizeof d->events);
    c->x[0] = 0;
}

static void dec_output_format(Decoder *d, MediaData *m) {
    md_clear(m);
    if (d->video) {
        md_set_str(m, "mime", "video/raw");
        md_set_int(m, "width", d->width);
        md_set_int(m, "height", d->height);
        md_set_int(m, "nv12-y-stride", d->output_format == 4 ? d->width : d->stride);
        md_set_int(m, "nv12-y-offset", 0);
        md_set_int(m, "nv12-uv-offset", d->output_format == 4 ? d->width * d->height : d->stride * ((d->height + 15) & ~15));
        md_set_int(m, "nv12-colorspace", 0);
        // Preserve the inherited bridge's frame-rate metadata: clients may use
        // the decoder format, rather than the extractor, to pace presentation.
        md_set_int(m, "frame-rate", d->frame_rate > 0 ? d->frame_rate : 30);
    } else {
        md_set_str(m, "mime", "audio/raw");
        md_set_int(m, "sample-rate", d->sample_rate);
        md_set_int(m, "channel-count", d->channels);
    }
}

static void dec_get_output_format(Cpu *c) { if (getenv("EVERMAIDEN_MOVIE_TRACE")) LOG("[movie] GetOutputFormat lr=%llx player=%llx\n", c->x[30], c->x[19]); dec_output_format(self_state(c), md(c->x[1])); c->x[0] = 0; }
static void dec_get_output_buffer_format(Cpu *c) { dec_output_format(self_state(c), md(c->x[2])); c->x[0] = 0; }

static void dec_start(Cpu *c) {
    Decoder *d = self_state(c);
    pthread_mutex_lock(&d->lock);
    d->stopped = false;
    pthread_mutex_unlock(&d->lock);
    dec_signal(c, d, 0);  // all input buffers are free
    c->x[0] = 0;
}

// slot 6: Stop. Quiesce client events before decoder teardown; a queued event
// must not wake a guest worker after its owner has cleared the decoder pointer.
static void dec_stop(Cpu *c) {
    Decoder *d = self_state(c);
    static uint64_t clear_event;
    if (!clear_event) clear_event = guest_sym("_ZN2nn2os10ClearEventEPNS0_9EventTypeE");
    pthread_mutex_lock(&d->lock);
    if (!d->stopped) {
        d->stopped = true;
    if (d->lyric_shift) { extern void em_caption_movie_stop(const void *); em_caption_movie_stop(d); }
        LOG("[movie] decoder %s stopped\n", d->video ? "video" : "audio");
        uint64_t saved[8];
        memcpy(saved, c->x, sizeof saved);
        for (int i = 0; i < 4; i++)
            if (d->events[i]) { c->x[0] = d->events[i]; guest_call(c, clear_event); }
        memcpy(c->x, saved, sizeof saved);
    }
    pthread_mutex_unlock(&d->lock);
    c->x[0] = 0;
}

// A seek invalidates every issued input/output index, including buffers the guest has acquired.
// NeXAS clears its queues before Flush and calls Start to request fresh input events.
static void dec_flush(Cpu *c) {
    Decoder *d = self_state(c);
    dec_stop(c);  // quiesce events before returning the issued indices
    pthread_mutex_lock(&d->lock);
    if (d->ctx) avcodec_flush_buffers(d->ctx);
    if (d->pkt) av_packet_unref(d->pkt);
    if (d->frame) av_frame_unref(d->frame);
    for (int i = 0; i < d->npending; i++) av_frame_free(&d->pending[i]);
    d->npending = d->nready = 0;
    d->input_eos = d->eos_pending = false;
    d->eos_time = 0;
    memset(d->in_busy, 0, sizeof d->in_busy);
    memset(d->out_busy, 0, sizeof d->out_busy);
    memset(d->out_size, 0, sizeof d->out_size);
    pthread_mutex_unlock(&d->lock);
    LOG("[movie] decoder %s flushed (input/output indices reset)\n", d->video ? "video" : "audio");
    c->x[0] = 0;
}

static uint64_t n_acq_in, n_send, n_acq_out, n_get_out, n_rel_out, n_frames;
static void movie_stats(void) {
    static uint64_t last;
    uint64_t now = n_acq_in + n_send + n_acq_out + n_rel_out;
    if (now / 200 != last / 200)
        LOG("[movie] acq_in %llu send %llu frames %llu acq_out %llu get_out %llu rel_out %llu\n", n_acq_in, n_send,
            n_frames, n_acq_out, n_get_out, n_rel_out);
    last = now;
}

// (EVERMAIDEN, timing log) the decoder's traffic every 250 ms for its first 3 s
static void dec_report(Decoder *d) {
    uint64_t ms = (plat_now_ns() - d->t_configure) / 1000000;
    if (ms > 3000 || ms / 250 < d->c_report) return;
    d->c_report = (uint32_t)(ms / 250) + 1;
    int busy = 0;
    for (int i = 0; i < d->nout; i++) busy += d->out_busy[i];
    LOG("[movie] %s +%llums: in ok %u refused %u, sent %u, acq out %u, released %u, outputs held %d, ready %d, pending %d\n",
        d->video ? "video" : "audio", (unsigned long long)ms, d->c_in_ok, d->c_in_refused, d->c_sent, d->c_acq_out,
        d->c_released, busy, d->nready, d->npending);
}

static void dec_acquire_input(Cpu *c) {
    Decoder *d = self_state(c);
    n_acq_in++;
    movie_stats();
    pthread_mutex_lock(&d->lock);
    int out_free = 0;
    for (int i = 0; i < d->nout; i++) if (!d->out_busy[i]) out_free++;
    dec_report(d);
    if (d->stopped || d->input_eos || out_free < 2 || d->npending) { d->c_in_refused++; pthread_mutex_unlock(&d->lock); c->x[0] = 1; return; }  // backpressure
    int idx = -1, free_n = 0;
    for (int i = 0; i < NIN; i++)
        if (!d->in_busy[i]) { if (idx < 0) idx = i; else free_n++; }
    if (getenv("EVERMAIDEN_MOVIE_TRACE") && d->c_in_ok < 100)
        LOG("[movie-buf] %s input idx %d free %d out_free %d sent %u\n", d->video ? "video" : "audio", idx, free_n, out_free, d->c_sent);
    if (idx >= 0) d->in_busy[idx] = true, d->c_in_ok++;
    else d->c_in_refused++;
    pthread_mutex_unlock(&d->lock);
    if (idx < 0) { c->x[0] = 1; return; }
    *(int32_t *)(uintptr_t)c->x[1] = idx;
    if (c->x[2]) *(int32_t *)(uintptr_t)c->x[2] = free_n;
    c->x[0] = 0;
}

static void dec_get_input_buffer(Cpu *c) {
    Decoder *d = self_state(c);
    int i = (int)c->x[1];
    MBuffer *b = BUF(c->x[2]);
    if (getenv("EVERMAIDEN_MOVIE_TRACE") && d->c_sent < 100)
        LOG("[movie-buf] %s get input idx %d lr %llx\n", d->video ? "video" : "audio", i, c->x[30]);
    if (i < 0 || i >= NIN) { c->x[0] = 1; return; }
    memset(b, 0, sizeof *b);
    b->base = (uint64_t)(uintptr_t)d->in_mem[i];
    b->capacity = d->in_cap;
    c->x[0] = 0;
}

// Copy a decoded frame into an output slot; caller holds the lock.
static bool emit_frame(Decoder *d, AVFrame *f, int64_t time, uint32_t flags) {
    int slot = -1;
    for (int i = 0; i < d->nout; i++) if (!d->out_busy[i]) { slot = i; break; }
    if (slot < 0) return false;
    uint8_t *o = d->out_mem[slot];
    uint32_t size = 0;
    if (flags & MOVIE_EOS) {
        size = 0;
    } else if (d->video) {
        int h = d->height, w = d->width, uv_off = d->stride * ((h + 15) & ~15);
        for (int y = 0; y < h; y++) memcpy(o + y * d->stride, f->data[0] + y * f->linesize[0], w);
        for (int y = 0; y < h / 2; y++) {  // interleave U and V into NV12
            uint8_t *uv = o + uv_off + y * d->stride;
            const uint8_t *u = f->data[1] + y * f->linesize[1], *v = f->data[2] + y * f->linesize[2];
            for (int x = 0; x < w / 2; x++) { uv[2 * x] = u[x]; uv[2 * x + 1] = v[x]; }
        }
        size = (uint32_t)(uv_off + d->stride * (h / 2));
    } else {
        // planar float -> interleaved s16
        int ch = f->ch_layout.nb_channels, n = f->nb_samples;
        int16_t *out = (int16_t *)o;
        if ((uint32_t)(n * ch * 2) > d->out_cap) n = (int)(d->out_cap / (ch * 2));
        // FFmpeg reorders Vorbis 5.1 to FL FR FC LFE BL BR; the game expects Vorbis order (FL FC FR BL BR LFE)
        // and reorders itself.
        static const int vorbis51[6] = {0, 2, 1, 4, 5, 3};
        bool native = ch == 6 && d->ctx->codec_id == AV_CODEC_ID_VORBIS;
        for (int i = 0; i < n; i++)
            for (int k = 0; k < ch; k++) {
                int src = native ? vorbis51[k] : k;
                float s = f->format == AV_SAMPLE_FMT_FLTP ? ((const float *)f->data[src])[i] : 0.0f;
                if (s > 1.0f) s = 1.0f;
                if (s < -1.0f) s = -1.0f;
                out[i * ch + k] = (int16_t)(s * 32767.0f);
            }
        size = (uint32_t)(n * ch * 2);
    }
    d->out_busy[slot] = true;
    d->out_size[slot] = size;
    d->lyric_time[slot]=time;
    d->ready[d->nready++] = (OutReady){slot, time, flags};
    return true;
}

// Emit queued frames (and a pending end-of-stream marker) into free output slots.
static bool flush_pending(Decoder *d) {
    bool any = false;
    while (d->npending && emit_frame(d, d->pending[0], d->pending_time[0], 0)) {
        av_frame_free(&d->pending[0]);
        memmove(d->pending, d->pending + 1, (d->npending - 1) * sizeof d->pending[0]);
        memmove(d->pending_time, d->pending_time + 1, (d->npending - 1) * sizeof d->pending_time[0]);
        d->npending--;
        any = true;
    }
    if (!d->npending && d->eos_pending && emit_frame(d, NULL, d->eos_time, MOVIE_EOS)) {
        d->eos_pending = false;
        any = true;
        LOG("[movie] decoder %s: end of stream out\n", d->video ? "video" : "audio");
    }
    return any;
}

static void dec_send_input(Cpu *c) {
    Decoder *d = self_state(c);
    n_send++;
    d->c_sent++;
    int idx = (int)c->x[1], off = (int)c->x[2], size = (int)c->x[3];
    int64_t time = (int64_t)c->x[4];
    uint32_t flags = (uint32_t)c->x[5];
    if (getenv("EVERMAIDEN_MOVIE_TRACE") && d->c_sent < 100)
        LOG("[movie-buf] %s send idx %d size %d pts %lld\n", d->video ? "video" : "audio", idx, size, (long long)time);
    pthread_mutex_lock(&d->lock);
    if (d->stopped || d->input_eos) {
        if (idx >= 0 && idx < NIN) d->in_busy[idx] = false;
        pthread_mutex_unlock(&d->lock);
        c->x[0] = 0;
        return;
    }
    if (size > 0 && idx >= 0 && idx < NIN) {
        av_packet_unref(d->pkt);
        d->pkt->data = d->in_mem[idx] + off;
        d->pkt->size = size;
        d->pkt->pts = time;
        avcodec_send_packet(d->ctx, d->pkt);
    }
    if (flags & MOVIE_EOS) {
        d->input_eos = true;
        avcodec_send_packet(d->ctx, NULL);
    }
    bool produced = false;
    while (avcodec_receive_frame(d->ctx, d->frame) == 0) {
        int64_t t = d->frame->pts != AV_NOPTS_VALUE ? d->frame->pts : time;
        // keep order: queue behind anything already pending
        if (d->npending || !emit_frame(d, d->frame, t, 0)) {
            if (d->npending < NPENDING) {
                d->pending[d->npending] = av_frame_clone(d->frame);
                d->pending_time[d->npending++] = t;
            } else {
                LOG("[movie] output queue full, dropping frame\n");
            }
        }
        n_frames++;
        produced = true;
    }
    if (flags & MOVIE_EOS) {
        d->eos_pending = true, d->eos_time = time;
        LOG("[movie] decoder %s: end of stream in (%d frames pending)\n", d->video ? "video" : "audio", d->npending);
    }
    produced |= flush_pending(d);
    if (idx >= 0 && idx < NIN) d->in_busy[idx] = false;
    bool more_input = !d->input_eos;
    pthread_mutex_unlock(&d->lock);
    if (more_input) dec_signal(c, d, 0);
    if (produced) dec_signal_output(c, d);
    c->x[0] = 0;
}

static void dec_acquire_output(Cpu *c) {
    Decoder *d = self_state(c);
    n_acq_out++;
    pthread_mutex_lock(&d->lock);
    if (d->stopped || !d->nready) { pthread_mutex_unlock(&d->lock); c->x[0] = 1; return; }
    OutReady r = d->ready[0];
    memmove(d->ready, d->ready + 1, --d->nready * sizeof *d->ready);
    d->c_acq_out++;
    {   // (EVERMAIDEN, timing log) outputs' movie time against the wall clock: the first ones, then every 5 s of movie
        static uint64_t t0[2];
        static int64_t next[2];
        int k = d->video ? 1 : 0;
        if (d->c_acq_out == 1) t0[k] = plat_now_ns(), next[k] = 5000000;
        if (d->c_acq_out <= 2 || r.time >= next[k]) {
            LOG("[movie] %s output %u: movie %.2f s at %.2f s after its first (%.0f ms after Configure)\n",
                d->video ? "video" : "audio", d->c_acq_out, r.time / 1e6, (plat_now_ns() - t0[k]) / 1e9,
                (plat_now_ns() - d->t_configure) / 1e6);
            if (r.time >= next[k]) next[k] = (r.time / 5000000 + 1) * 5000000;
        }
    }
    dec_report(d);
    int remaining = d->nready;
    pthread_mutex_unlock(&d->lock);
    *(int32_t *)(uintptr_t)c->x[1] = r.idx;
    if (c->x[2]) *(int64_t *)(uintptr_t)c->x[2] = r.time;
    if (c->x[3]) *(uint32_t *)(uintptr_t)c->x[3] = r.flags;
    if (c->x[4]) *(int32_t *)(uintptr_t)c->x[4] = remaining;
    c->x[0] = 0;
}

static void dec_get_output_buffer(Cpu *c) {
    Decoder *d = self_state(c);
    n_get_out++;
    int i = (int)c->x[1];
    MBuffer *b = BUF(c->x[2]);
    if (i < 0 || i >= d->nout) { c->x[0] = 1; return; }
    if (!d->output_logged) {
        LOG("[movie] output buffer video=%d format=%u capacity=%llu\n", d->video, d->output_format, b->capacity);
        d->output_logged = true;
    }
    if (d->lyric_shift && d->out_size[i] && b->base) {
        extern void em_caption_movie_frame(const void *,int64_t);
        em_caption_movie_frame(d,d->lyric_time[i]/1000+d->lyric_shift);
    }
    if (d->video && b->base && b->capacity == 8) {
        // texture output mode: the buffer points at the game's NVNtexture; write RGBA into it
        NvnTexture *t = *(NvnTexture **)(uintptr_t)b->base;
        int w = d->width, h = d->height;
        // the GPU converts it (renderer_upload_nv12); LARECOMP_MOVIE_CPU_CONVERT=1: swscale + an RGBA upload, as before
        static int gpu = -1;
        if (gpu < 0) gpu = !getenv("LARECOMP_MOVIE_CPU_CONVERT");
        if (gpu && renderer_upload_nv12(t, d->out_mem[i], (uint32_t)w, (uint32_t)h, (uint32_t)d->stride,
                                        (uint32_t)(d->stride * ((h + 15) & ~15)))) {
            c->x[0] = 0;
            return;
        }
        if (!d->sws)
            d->sws = sws_getContext(w, h, AV_PIX_FMT_NV12, w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
        if (!d->rgba) d->rgba = malloc((size_t)w * h * 4);
        const uint8_t *src[2] = {d->out_mem[i], d->out_mem[i] + d->stride * ((h + 15) & ~15)};
        int src_stride[2] = {d->stride, d->stride};
        uint8_t *dst[1] = {d->rgba};
        int dst_stride[1] = {w * 4};
        sws_scale(d->sws, src, src_stride, 0, h, dst, dst_stride);
        renderer_upload_rgba(t, d->rgba, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4);
        c->x[0] = 0;
        return;
    }
    // DecoderImpl::GetOutputBuffer copies into the caller's storage; it does not
    // replace Buffer::Base. NeXAS later reads its original allocation directly.
    // Output format 4 is packed NV12 (subsdk0 +0x11dc7c), unlike the padded
    // decoder surfaces kept internally for the NVN texture output path above.
    b->offset = b->size = 0;
    if (!d->out_size[i]) { c->x[0] = 0; return; }  // EOS has no payload
    uint32_t size = d->video ? (uint32_t)(d->width * d->height * 3 / 2) : d->out_size[i];
    if (!b->base || b->capacity < size || (d->video && d->output_format != 4)) {
        LOG("[movie] invalid output destination: format=%u capacity=%llu required=%u\n", d->output_format, b->capacity, size);
        c->x[0] = 1;
        return;
    }
    uint8_t *dst = (uint8_t *)(uintptr_t)b->base;
    if (d->video) {
        int w = d->width, h = d->height;
        const uint8_t *src = d->out_mem[i];
        for (int y = 0; y < h; y++) memcpy(dst + y * w, src + y * d->stride, w);
        src += d->stride * ((h + 15) & ~15);
        dst += w * h;
        for (int y = 0; y < h / 2; y++) memcpy(dst + y * w, src + y * d->stride, w);
    } else {
        memcpy(dst, d->out_mem[i], size);
    }
    b->size = (int32_t)size;
    c->x[0] = 0;
}

static void dec_release_output(Cpu *c) {
    Decoder *d = self_state(c);
    n_rel_out++;
    d->c_released++;
    int i = (int)c->x[1];
    pthread_mutex_lock(&d->lock);
    if (i >= 0 && i < d->nout) d->out_busy[i] = false;
    bool produced = flush_pending(d);
    pthread_mutex_unlock(&d->lock);
    dec_signal(c, d, 0);  // publish the freed slot before waking the input consumer
    if (produced) dec_signal_output(c, d);
    c->x[0] = 0;
}

// Both destruction and a reboot release the host allocations. The HLE input/output buffers are separate:
// destruction returns them to the pool; a reboot discards the whole HLE heap after guest threads have stopped.
static void dec_free(Decoder *d) {
    if (d->ctx) avcodec_free_context(&d->ctx);
    for (int i = 0; i < d->npending; i++) av_frame_free(&d->pending[i]);
    d->npending = d->nready = 0;
    av_frame_free(&d->frame);
    av_packet_free(&d->pkt);
    if (d->sws) sws_freeContext(d->sws), d->sws = NULL;
    free(d->rgba), d->rgba = NULL;
}

static void dec_dtor(Cpu *c) {
    Decoder *d = self_state(c);
    if (!d) { c->x[0] = 0; return; }
    dec_stop(c);
    pthread_mutex_lock(&d->lock);
    dec_free(d);
    for (int i = 0; i < NIN; i++) buf_put(d->in_mem[i], d->in_cap), d->in_mem[i] = NULL;
    for (int i = 0; i < d->nout; i++) buf_put(d->out_mem[i], d->out_cap), d->out_mem[i] = NULL;
    pthread_mutex_unlock(&d->lock);
    movie_track(1, d, false);  // (d itself stays: the game's object may still point at it)
    c->x[0] = 0;
}

// Reboot: close what a movie left open (decoder threads, the file), new vtables in the next boot's HLE heap.
RT_ON_RESET(movie_reset) {
    for (int i = 0; i < MAX_MOVIE_OBJS; i++) {
        Extractor *e = g_movie_objs[0][i];
        if (e && e->pkt) av_packet_free(&e->pkt);
        if (e && e->fmt) avformat_close_input(&e->fmt);
        Decoder *d = g_movie_objs[1][i];
        if (d) dec_free(d);
        g_movie_objs[0][i] = g_movie_objs[1][i] = NULL;
    }
    g_ex_vt = g_dec_vt = 0;
    g_nbuf_pool = 0;  // (the HLE heap starts over)
    g_skip_held = false, g_skip_pressed_at = 0;
}

static void dec_get_counts(Cpu *c) {  // slot 14: GetOutputBufferSize(int*, int*)
    if (getenv("EVERMAIDEN_MOVIE_TRACE")) LOG("[movie] GetOutputBufferSize lr=%llx\n", c->x[30]);
    if (c->x[1]) *(int32_t *)(uintptr_t)c->x[1] = 0;
    if (c->x[2]) *(int32_t *)(uintptr_t)c->x[2] = 0;
    c->x[0] = 0;
}

HLE_FUNC("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", movie_decoder_ctor) {
    uint64_t vt = g_dec_vt;
    if (!vt) {
        HostFn f[19] = {dec_dtor, dec_dtor, dec_configure, dec_register_events, dec_get_output_format,
                        dec_start, dec_stop, ok, dec_flush, dec_acquire_input, dec_get_input_buffer, dec_send_input,
                        dec_acquire_output, dec_get_output_buffer, dec_get_counts, dec_release_output, ok,
                        movie_log_slot, dec_get_output_buffer_format};
        vt = g_dec_vt = make_vtable(f, 19, "Decoder");
    }
    uint64_t *self = (uint64_t *)(uintptr_t)c->x[0];
    Decoder *d = calloc(1, sizeof *d);
    d->output_format = (uint32_t)c->x[2];
    LOG("[movie] decoder ctor type=%u output_format=%u mode=%u\n", (uint32_t)c->x[1], d->output_format, (uint32_t)c->x[3]);
    movie_track(1, d, true);
    pthread_mutex_init(&d->lock, NULL);
    self[0] = vt;
    self[1] = (uint64_t)(uintptr_t)d;
}
