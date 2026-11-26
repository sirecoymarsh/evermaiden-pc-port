// hwopus: nn::codec's hardware Opus decoder (EVERMAIDEN's voices and music are Opus), decoded with FFmpeg's Opus decoder.
//
// Input buffers hold packets as the system's decoder takes them: an 8-byte header (big-endian size, big-endian final
// range) and the raw Opus packet. Output is interleaved s16 at the decoder's sample rate (FFmpeg decodes at 48 kHz;
// lower rates are averaged down).
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../ipc.h"

typedef struct {
    AVCodecContext *ctx;
    AVPacket *pkt;
    AVFrame *frame;
    uint32_t rate, channels;
    uint32_t streams, coupled;  // multistream (0 streams: a single stream)
} OpusDec;

static OpusDec *opus_open(uint32_t rate, uint32_t channels, uint32_t streams, uint32_t coupled, const uint8_t *map) {
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
    if (!codec) return NULL;
    OpusDec *d = calloc(1, sizeof *d);
    d->rate = rate, d->channels = channels, d->streams = streams, d->coupled = coupled;
    d->ctx = avcodec_alloc_context3(codec);
    d->ctx->sample_rate = 48000;
    av_channel_layout_default(&d->ctx->ch_layout, (int)channels);
    // OpusHead (RFC 7845): no pre-skip, family 0 for one stream (1 or 2 channels), family 1 with the stream map
    int family = streams ? 1 : 0, size = family ? 21 + (int)channels : 19;
    uint8_t *h = av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(h, "OpusHead", 8);
    h[8] = 1, h[9] = (uint8_t)channels;
    h[12] = 0x80, h[13] = 0xBB;  // 48000 (little-endian)
    h[18] = (uint8_t)family;
    if (family) {
        h[19] = (uint8_t)streams, h[20] = (uint8_t)coupled;
        for (uint32_t i = 0; i < channels; i++) h[21 + i] = map ? map[i] : (uint8_t)i;
    }
    d->ctx->extradata = h;
    d->ctx->extradata_size = size;
    if (avcodec_open2(d->ctx, codec, NULL) < 0) {
        LOG("[hwopus] cannot open the Opus decoder (%u Hz, %u channels)\n", rate, channels);
        avcodec_free_context(&d->ctx);
        free(d);
        return NULL;
    }
    d->pkt = av_packet_alloc();
    d->frame = av_frame_alloc();
    return d;
}

static float sample_at(const AVFrame *f, int ch, int i, int nch) {
    switch (f->format) {
    case AV_SAMPLE_FMT_FLTP: return ((const float *)f->extended_data[ch])[i];
    case AV_SAMPLE_FMT_FLT: return ((const float *)f->data[0])[i * nch + ch];
    case AV_SAMPLE_FMT_S16P: return ((const int16_t *)f->extended_data[ch])[i] / 32768.0f;
    case AV_SAMPLE_FMT_S16: return ((const int16_t *)f->data[0])[i * nch + ch] / 32768.0f;
    default: return 0;
    }
}

// Decodes the packets in [in, in + n) into out (room for cap samples per channel). Returns samples per channel, sets
// *used to the bytes taken; -1 on a malformed packet.
static int opus_decode(OpusDec *d, const uint8_t *in, uint64_t n, int16_t *out, uint64_t cap, uint32_t *used) {
    uint64_t off = 0, total = 0;
    int step = d->rate && d->rate < 48000 ? (int)(48000 / d->rate) : 1;
    int nch = (int)d->channels;
    while (off + 8 <= n) {
        uint32_t size = (uint32_t)in[off] << 24 | (uint32_t)in[off + 1] << 16 | (uint32_t)in[off + 2] << 8 | in[off + 3];
        if (off + 8 + size > n) return -1;
        d->pkt->data = (uint8_t *)in + off + 8;
        d->pkt->size = (int)size;
        if (avcodec_send_packet(d->ctx, d->pkt) < 0) return -1;
        while (avcodec_receive_frame(d->ctx, d->frame) == 0) {
            int ns = d->frame->nb_samples;
            for (int i = 0; i + step <= ns && total < cap; i += step, total++)
                for (int ch = 0; ch < nch; ch++) {
                    float v = 0;
                    for (int k = 0; k < step; k++) v += sample_at(d->frame, ch, i + k, nch);
                    v /= (float)step;
                    int s = (int)(v * 32767.0f);
                    out[total * nch + ch] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
                }
            av_frame_unref(d->frame);
        }
        off += 8 + size;
        break;  // (one packet per call, as the system decoder)
    }
    *used = (uint32_t)off;
    return (int)total;
}

static void decoder(Service *s, IpcReq *req, IpcResp *resp) {
    OpusDec *d = s->state;
    switch (req->cmd) {
    case 0: case 2: case 4: case 5: case 6: case 7: case 8: case 9: {  // DecodeInterleaved* (Old/ForMultiStream/WithPerf)
        bool reset = (req->cmd >= 6) && req->data_size >= 1 && IN(uint8_t, 0);
        if (reset) avcodec_flush_buffers(d->ctx);
        IpcBuf *inb = in_buf(req, 0), *outb = out_buf(req, 0);
        if (!inb || !outb) { resp->result = MAKE_RESULT(111, 1); break; }
        {   // (EVERMAIDEN) a system voice's first frame: its subtitles start (runtime/evermaiden_sysvoice.c - played from the
            // game's cache too, where no file read shows it)
            extern void vn_sysvoice_opus(const uint8_t *in, uint32_t n, int channels);
            vn_sysvoice_opus((const uint8_t *)(uintptr_t)inb->addr, (uint32_t)inb->size, d->channels);
        }
        uint32_t used = 0;
        int ns = opus_decode(d, (const uint8_t *)(uintptr_t)inb->addr, inb->size, (int16_t *)(uintptr_t)outb->addr,
                             outb->size / (2 * d->channels), &used);
        if (ns < 0) { resp->result = MAKE_RESULT(111, 6); break; }  // (codec: invalid packet)
        {   // (EVERMAIDEN) mono decoding going on = a voice line (runtime/services/audio.c lowers the music under it);
            // LARECOMP_LOG_OPUS=1: the decoding per second, mono / stereo
            extern void vn_opus_decoded(int channels, int samples);
            vn_opus_decoded(d->channels, ns);
        }
        OUT(uint32_t, 0) = used;
        OUT(uint32_t, 4) = (uint32_t)ns;
        resp_size(resp, 8);
        if (req->cmd >= 4) { OUT(uint64_t, 8) = 0; resp_size(resp, 16); }  // perf time
        break;
    }
    case 1: case 3: break;  // SetContext*
    default: LOG("[hwopus] IHardwareOpusDecoder cmd %u (ok)\n", req->cmd);
    }
}

static void decoder_close(Service *s) {
    OpusDec *d = s->state;
    if (!d) return;
    av_packet_free(&d->pkt);
    av_frame_free(&d->frame);
    avcodec_free_context(&d->ctx);
    free(d);
    s->state = NULL;
}

static void open_decoder(IpcResp *resp, uint32_t rate, uint32_t channels, uint32_t streams, uint32_t coupled,
                         const uint8_t *map) {
    OpusDec *d = opus_open(rate, channels, streams, coupled, map);
    if (!d) { resp->result = MAKE_RESULT(111, 1); return; }
    Service *o = service_new("IHardwareOpusDecoder", decoder, d);
    o->on_close = decoder_close;
    ipc_return_object(resp, o);
    LOG("[hwopus] decoder %u Hz, %u channels%s\n", rate, channels, streams ? " (multistream)" : "");
}

// Work buffer: the guest allocates it; nothing here uses it. Sized like the system's (a few hundred KB at most).
static uint32_t work_size(uint32_t channels) { return 0x4000 + channels * 0x10000; }

SERVICE("hwopus", hwopus) {
    (void)s;
    switch (req->cmd) {
    case 0:  // OpenHardwareOpusDecoder(sample_rate, channels, work size; tmem)
        open_decoder(resp, IN(uint32_t, 0), IN(uint32_t, 4), 0, 0, NULL);
        break;
    case 1:  // GetWorkBufferSize(sample_rate, channels)
        OUT(uint32_t, 0) = work_size(IN(uint32_t, 4));
        resp_size(resp, 4);
        break;
    case 4:  // OpenHardwareOpusDecoderEx(params {rate, channels, flags, pad}, work size; tmem)
        open_decoder(resp, IN(uint32_t, 0), IN(uint32_t, 4), 0, 0, NULL);
        break;
    case 5:  // GetWorkBufferSizeEx(params)
        OUT(uint32_t, 0) = work_size(IN(uint32_t, 4));
        resp_size(resp, 4);
        break;
    case 2: case 6: {  // OpenHardwareOpusDecoderForMultiStream(Ex): X/A buffer with the multistream parameters
        IpcBuf *p = in_buf(req, 0);
        const uint32_t *w = p ? (const uint32_t *)(uintptr_t)p->addr : NULL;
        if (!w) { resp->result = MAKE_RESULT(111, 1); break; }
        open_decoder(resp, w[0], w[1], w[2], w[3], (const uint8_t *)(w + 4));
        break;
    }
    case 3: case 7: {  // GetWorkBufferSizeForMultiStream(Ex)
        IpcBuf *p = in_buf(req, 0);
        const uint32_t *w = p ? (const uint32_t *)(uintptr_t)p->addr : NULL;
        OUT(uint32_t, 0) = work_size(w ? w[1] : 2);
        resp_size(resp, 4);
        break;
    }
    default: LOG("[hwopus] cmd %u (ok)\n", req->cmd);
    }
}
