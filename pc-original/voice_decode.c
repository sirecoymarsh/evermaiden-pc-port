/* Decode an Ogg Opus stream from stdin to signed 16-bit 44.1 kHz PCM on stdout.
   Uses the same FFmpeg 7 libraries shipped in the Windows port kit. */
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>

typedef struct {
    SwrContext *resampler;
    AVChannelLayout layout;
    uint8_t *samples;
    unsigned int allocated;
} Output;

static int write_samples(Output *out, const uint8_t **source, int count) {
    int capacity = swr_get_out_samples(out->resampler, count);
    if (capacity <= 0) return capacity;
    int stride = out->layout.nb_channels * (int)sizeof(int16_t);
    av_fast_malloc(&out->samples, &out->allocated, (size_t)capacity * stride);
    if (!out->samples) return AVERROR(ENOMEM);
    int produced = swr_convert(out->resampler, &out->samples, capacity, source, count);
    if (produced > 0 && fwrite(out->samples, stride, produced, stdout) != (size_t)produced)
        return AVERROR(EIO);
    return produced;
}

static int decode_packet(AVCodecContext *codec, AVPacket *packet, AVFrame *frame, Output *out) {
    int status = avcodec_send_packet(codec, packet);
    if (status < 0) return status;
    while ((status = avcodec_receive_frame(codec, frame)) >= 0) {
        if (!out->resampler) {
            status = swr_alloc_set_opts2(&out->resampler, &out->layout, AV_SAMPLE_FMT_S16, 44100,
                                         &frame->ch_layout, frame->format, frame->sample_rate, 0, NULL);
            if (status >= 0) status = swr_init(out->resampler);
            if (status < 0) return status;
        }
        status = write_samples(out, (const uint8_t **)frame->extended_data, frame->nb_samples);
        av_frame_unref(frame);
        if (status < 0) return status;
    }
    return status == AVERROR(EAGAIN) || status == AVERROR_EOF ? 0 : status;
}

int main(int argc, char **argv) {
    if (argc != 2 || (strcmp(argv[1], "1") && strcmp(argv[1], "2"))) return 2;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    av_log_set_level(AV_LOG_ERROR);
    Output out = {0};
    av_channel_layout_default(&out.layout, argv[1][0] - '0');
    AVFormatContext *format = NULL;
    AVCodecContext *codec = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    const AVCodec *decoder = NULL;
    int status = AVERROR(ENOMEM);
    if (!frame || !packet) goto finish;
    status = avformat_open_input(&format, "pipe:0", av_find_input_format("ogg"), NULL);
    if (status < 0) goto finish;
    status = avformat_find_stream_info(format, NULL);
    if (status < 0) goto finish;
    int stream = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
    if (stream < 0) { status = stream; goto finish; }
    if (decoder->id != AV_CODEC_ID_OPUS) { status = AVERROR_INVALIDDATA; goto finish; }
    codec = avcodec_alloc_context3(decoder);
    if (!codec) { status = AVERROR(ENOMEM); goto finish; }
    status = avcodec_parameters_to_context(codec, format->streams[stream]->codecpar);
    if (status < 0) goto finish;
    codec->pkt_timebase = format->streams[stream]->time_base;
    status = avcodec_open2(codec, decoder, NULL);
    if (status < 0) goto finish;
    while ((status = av_read_frame(format, packet)) >= 0) {
        if (packet->stream_index == stream) status = decode_packet(codec, packet, frame, &out);
        av_packet_unref(packet);
        if (status < 0) goto finish;
    }
    if (status != AVERROR_EOF) goto finish;
    status = decode_packet(codec, NULL, frame, &out);
    if (status < 0) goto finish;
    if (!out.resampler) { status = AVERROR_INVALIDDATA; goto finish; }
    do {
        status = write_samples(&out, NULL, 0);
    } while (status > 0);
    if (fflush(stdout)) status = AVERROR(EIO);
finish:
    if (status < 0) fprintf(stderr, "%s\n", av_err2str(status));
    av_freep(&out.samples);
    av_channel_layout_uninit(&out.layout);
    swr_free(&out.resampler);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&codec);
    avformat_close_input(&format);
    return status < 0;
}
