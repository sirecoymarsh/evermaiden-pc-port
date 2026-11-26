/* Reuses the ISLAND movie-room player and Vulkan upload path for the five native MP4s. */
#include "evermaiden_movie.h"
#include "hle.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif

static const char *const files[] = {"movie0002.mp4","movie0001.mp4","movie0011.mp4","movie0012.mp4","movie0021.mp4"};
#define MOVIES (sizeof files / sizeof files[0])

static pthread_mutex_t player_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t record_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic bool active, stop_requested;
static _Atomic uint64_t started_ns;
static uint8_t *latest;
static size_t latest_capacity;
static int latest_width, latest_height;
static uint64_t latest_sequence;
static unsigned seen;
static bool seen_loaded;

int em_movie_index(const char *path) {
    if (!path) return -1;
    const char *base = strrchr(path, '/');
    const char *name = base ? base + 1 : path;
    for (int i = 0; i < (int)MOVIES; ++i)
        if (!strcasecmp(name, files[i])) return i;
    return -1;
}

static void load_seen(void) {
    if (seen_loaded) return;
    seen_loaded = true;
    FILE *f = fopen("evermaiden-movies.ini","r");
    unsigned value = 0;
    if (f) {
        if (fscanf(f,"seen = %x",&value) == 1) seen = value & ((1u << MOVIES) - 1u);
        fclose(f);
    }
}

unsigned em_movies_seen(void) {
    pthread_mutex_lock(&record_lock);
    load_seen();
    unsigned result = seen;
    pthread_mutex_unlock(&record_lock);
    return result;
}

void em_movie_watched(int id) {
    if (id < 0 || id >= (int)MOVIES) return;
    extern int vn_qa_mode(void);
    if (vn_qa_mode() != 0) return;
    pthread_mutex_lock(&record_lock);
    load_seen();
    unsigned bit = 1u << id;
    if (!(seen & bit)) {
        unsigned mask = seen | bit;
        FILE *f = fopen("evermaiden-movies.ini.tmp","w");
        if (f) {
            bool ok = fprintf(f,"seen = %02x\n",mask) > 0;
            if (fclose(f) != 0) ok = false;
#ifdef _WIN32
            if (ok) ok = MoveFileExW(L"evermaiden-movies.ini.tmp",L"evermaiden-movies.ini",
                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
            if (ok) ok = rename("evermaiden-movies.ini.tmp","evermaiden-movies.ini") == 0;
#endif
            if (ok) seen = mask;
            else remove("evermaiden-movies.ini.tmp");
        }
    }
    pthread_mutex_unlock(&record_lock);
}

bool em_movie_playing(void) { return atomic_load(&active); }
void em_movie_stop(void) { atomic_store(&stop_requested,true); }
float em_movie_game_gain(void) {
    if (!atomic_load(&active)) return 1.0f;
    double seconds = (SDL_GetTicksNS() - atomic_load(&started_ns)) / 1e9;
    return seconds < 1.0 ? (float)(1.0 - seconds) : 0.0f;
}

bool em_movie_frame(uint8_t **pixels, size_t *capacity, int *w, int *h, uint64_t *sequence) {
    bool copied = false;
    pthread_mutex_lock(&player_lock);
    size_t bytes = (size_t)latest_width * latest_height * 4u;
    if (bytes && latest && *sequence != latest_sequence) {
        if (*capacity < bytes) {
            uint8_t *b = realloc(*pixels,bytes);
            if (b) { *pixels = b; *capacity = bytes; }
        }
        if (*capacity >= bytes) {
            memcpy(*pixels,latest,bytes);
            *w = latest_width; *h = latest_height; *sequence = latest_sequence;
            copied = true;
        }
    }
    pthread_mutex_unlock(&player_lock);
    return copied;
}

static AVCodecContext *open_codec(AVFormatContext *format, int stream) {
    if (stream < 0) return NULL;
    AVCodecParameters *par = format->streams[stream]->codecpar;
    const AVCodec *decoder = avcodec_find_decoder(par->codec_id);
    AVCodecContext *ctx = decoder ? avcodec_alloc_context3(decoder) : NULL;
    if (ctx && (avcodec_parameters_to_context(ctx,par) < 0 || avcodec_open2(ctx,decoder,NULL) < 0))
        avcodec_free_context(&ctx);
    return ctx;
}

typedef struct {
    AVFormatContext *format;
    AVCodecContext *video, *audio;
    AVFrame *frame;
    SDL_AudioStream *sound;
    struct SwsContext *scale;
    SwrContext *resample;
    uint8_t *rgba, *pcm;
    size_t rgba_bytes;
    unsigned pcm_bytes;
    uint64_t clock_start;
    double first_pts;
    int video_stream, audio_stream, pictures;
} Playback;

static bool publish_video(Playback *p) {
    AVFrame *f = p->frame;
    if (f->width <= 0 || f->height <= 0 || f->width > 4096 || f->height > 4096) return false;
    AVRational time_base = p->format->streams[p->video_stream]->time_base;
    double pts = f->best_effort_timestamp == AV_NOPTS_VALUE ? p->first_pts + p->pictures / 24.0
                                                            : f->best_effort_timestamp * av_q2d(time_base);
    if (!p->clock_start) { p->first_pts = pts; p->clock_start = SDL_GetTicksNS(); }
    while (!atomic_load(&stop_requested)) {
        double wait = pts - p->first_pts - (SDL_GetTicksNS() - p->clock_start) / 1e9;
        if (wait <= 0) break;
        SDL_Delay(wait > 0.015 ? 15 : (Uint32)(wait * 1000) + 1);
    }
    if (atomic_load(&stop_requested)) return true;
    size_t bytes = (size_t)f->width * f->height * 4u;
    if (bytes > p->rgba_bytes) {
        uint8_t *b = realloc(p->rgba,bytes);
        if (!b) return false;
        p->rgba = b; p->rgba_bytes = bytes;
    }
    p->scale = sws_getCachedContext(p->scale,f->width,f->height,f->format,f->width,f->height,AV_PIX_FMT_RGBA,
                                    SWS_BILINEAR,NULL,NULL,NULL);
    if (!p->scale) return false;
    uint8_t *dest[4] = {p->rgba};
    int pitch[4] = {4*f->width};
    if (sws_scale(p->scale,(const uint8_t *const *)f->data,f->linesize,0,f->height,dest,pitch) != f->height) return false;
    pthread_mutex_lock(&player_lock);
    bool ok = true;
    if (latest_capacity < bytes) {
        uint8_t *b = realloc(latest,bytes);
        if (b) { latest = b; latest_capacity = bytes; }
        else ok = false;
    }
    if (ok) {
        memcpy(latest,p->rgba,bytes);
        latest_width=f->width; latest_height=f->height; ++latest_sequence; ++p->pictures;
    }
    pthread_mutex_unlock(&player_lock);
    return ok;
}

static bool play_audio(Playback *p) {
    if (!p->sound || !p->audio) return true;
    AVFrame *f=p->frame;
    if (!p->resample) {
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (swr_alloc_set_opts2(&p->resample,&stereo,AV_SAMPLE_FMT_FLT,48000,
                                &f->ch_layout,(enum AVSampleFormat)f->format,f->sample_rate,0,NULL) < 0 ||
            swr_init(p->resample) < 0) return false;
    }
    int count=swr_get_out_samples(p->resample,f->nb_samples);
    if (count < 0) return false;
    av_fast_malloc(&p->pcm,&p->pcm_bytes,(size_t)count * 2u * sizeof(float));
    if (!p->pcm) return false;
    int got=swr_convert(p->resample,&p->pcm,count,(const uint8_t **)f->extended_data,f->nb_samples);
    return got >= 0 && (got == 0 || SDL_PutAudioStreamData(p->sound,p->pcm,got * 2 * (int)sizeof(float)));
}

static bool receive_frames(Playback *p, AVCodecContext *ctx) {
    while (!atomic_load(&stop_requested)) {
        int rc=avcodec_receive_frame(ctx,p->frame);
        if (rc==AVERROR(EAGAIN) || rc==AVERROR_EOF) return true;
        if (rc<0) return false;
        bool ok=ctx==p->video ? publish_video(p) : play_audio(p);
        av_frame_unref(p->frame);
        if (!ok) return false;
    }
    return true;
}

static bool submit(Playback *p, AVCodecContext *ctx, AVPacket *pkt) {
    if (!ctx) return true;
    int rc=avcodec_send_packet(ctx,pkt);
    if (rc==AVERROR(EAGAIN)) {
        if (!receive_frames(p,ctx)) return false;
        rc=avcodec_send_packet(ctx,pkt);
    }
    return (rc>=0 || rc==AVERROR_EOF) && receive_frames(p,ctx);
}

static void *player(void *opaque) {
    int id=(int)(intptr_t)opaque;
    Playback p={0};
    AVPacket *packet=av_packet_alloc();
    char path[1100],relative[96],alt[1100];
    snprintf(relative,sizeof relative,"Movie/%s",files[id]);
    snprintf(path,sizeof path,"%s/%s",g_romfs_dir ? g_romfs_dir : "extracted/romfs",relative);
    extern bool rando_romfs_override(const char *,char *,size_t);
    if (rando_romfs_override(relative,alt,sizeof alt)) snprintf(path,sizeof path,"%s",alt);
    p.frame=av_frame_alloc();
    bool ok=packet && p.frame && avformat_open_input(&p.format,path,NULL,NULL)>=0 && avformat_find_stream_info(p.format,NULL)>=0;
    if (ok) {
        p.video_stream=av_find_best_stream(p.format,AVMEDIA_TYPE_VIDEO,-1,-1,NULL,0);
        p.audio_stream=av_find_best_stream(p.format,AVMEDIA_TYPE_AUDIO,-1,-1,NULL,0);
        p.video=open_codec(p.format,p.video_stream); p.audio=open_codec(p.format,p.audio_stream);
        ok=p.video!=NULL;
        if (p.audio && g_settings.movie_audio) {
            SDL_AudioSpec spec={SDL_AUDIO_F32,2,48000};
            p.sound=SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,NULL,NULL);
            if (p.sound) {
                const char *gain=getenv("LARECOMP_AUDIO_GAIN");
                SDL_SetAudioStreamGain(p.sound,(float)(gain ? atof(gain) : 1.0)*g_settings.volume);
                SDL_ResumeAudioStreamDevice(p.sound);
            }
        }
    }
    LOG("[movie room] begin item=%d audio=%d\n",id,p.sound!=NULL);
    while (ok && !atomic_load(&stop_requested)) {
        int rc=av_read_frame(p.format,packet);
        if (rc<0) { ok=rc==AVERROR_EOF && submit(&p,p.video,NULL) && submit(&p,p.audio,NULL); break; }
        if (packet->stream_index==p.video_stream) ok=submit(&p,p.video,packet);
        else if (packet->stream_index==p.audio_stream) ok=submit(&p,p.audio,packet);
        av_packet_unref(packet);
    }
    if (p.sound && ok && !atomic_load(&stop_requested)) {
        if (p.resample && p.pcm) {
            int got=swr_convert(p.resample,&p.pcm,(int)(p.pcm_bytes/(2*sizeof(float))),NULL,0);
            if (got>0) SDL_PutAudioStreamData(p.sound,p.pcm,got * 2 * (int)sizeof(float));
        }
        SDL_FlushAudioStream(p.sound);
        uint64_t limit=SDL_GetTicks()+2500;
        while (!atomic_load(&stop_requested) && SDL_GetAudioStreamQueued(p.sound)>0 && SDL_GetTicks()<limit) SDL_Delay(8);
    }
    LOG("[movie room] end item=%d frames=%d result=%s\n",id,p.pictures,
        atomic_load(&stop_requested) ? "stopped" : ok && p.pictures ? "complete" : "error");
    if (p.sound) SDL_DestroyAudioStream(p.sound);
    swr_free(&p.resample); sws_freeContext(p.scale); avcodec_free_context(&p.video); avcodec_free_context(&p.audio);
    avformat_close_input(&p.format); av_frame_free(&p.frame); av_packet_free(&packet); free(p.rgba); av_freep(&p.pcm);
    atomic_store(&active,false);
    return NULL;
}

bool em_movie_play(int id) {
    if (id<0 || id>=(int)MOVIES) return false;
    extern int vn_qa_mode(void);
    int mode=vn_qa_mode();
    if (mode!=1 && (mode==2 || !(em_movies_seen() & (1u<<id)))) return false;
    bool idle=false;
    if (!atomic_compare_exchange_strong(&active,&idle,true)) return false;
    pthread_mutex_lock(&player_lock);
    latest_width=latest_height=0;
    pthread_mutex_unlock(&player_lock);
    atomic_store(&stop_requested,false);
    atomic_store(&started_ns,SDL_GetTicksNS());
    pthread_t thread;
    if (pthread_create(&thread,NULL,player,(void *)(intptr_t)id)) { atomic_store(&active,false); return false; }
    pthread_detach(thread);
    return true;
}
