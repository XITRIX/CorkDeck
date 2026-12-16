/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Native FFmpeg transforms for Wine's 64-bit winegstreamer PE interface. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <pthread.h>
#if defined(__SWITCH2__) || defined(MEDIA_HW_TEST)
#define USE_MEDIA_HW
#include "media_hw.h"
#ifdef __aarch64__
#include "media_nv12.h"
#endif
#endif
#include "ntstatus.h"
#define WIN32_NO_STATUS
#define NO_DSHOW_STRSAFE
#include "../../dlls/winegstreamer/unixlib.h"
#include "mferror.h"

#define FCC(a,b,c,d) ((unsigned)(a) | (b)<<8 | (c)<<16 | (d)<<24)
#define NV12 FCC('N','V','1','2')
#define I420 FCC('I','4','2','0')
#define IYUV FCC('I','Y','U','V')
#define YV12 FCC('Y','V','1','2')
#define YUY2 FCC('Y','U','Y','2')
#define CLOCK_HZ 10000000
extern void wine_nx_runtime_trace(const char *);

struct media_decoder
{
    struct media_decoder *next;
    UINT64 id;
    pthread_mutex_t lock;
    struct SwsContext *scale;
    AVFrame *scaled;
    int first_packet;
#ifdef USE_MEDIA_HW
    struct media_hw *hw;
    int wait_key;
    unsigned measured;
    int64_t send_us, receive_us, copy_us;
#endif
    AVCodecContext *ctx;
    AVFrame *frame;
    SwrContext *swr;
    int video, drain, blocked, have_frame, logged, error_logged;
    unsigned width, height, fourcc;
    BOOL allow_change, change_pending;
    GUID video_major, video_subtype;
    enum AVSampleFormat pcm_format;
    int rate, channels, block;
    uint8_t *pcm;
    unsigned capacity, offset, length;
    int64_t pts, duration;
};

static NTSTATUS media_ok(void *arg) { (void)arg; return 0; }
static NTSTATUS media_unsupported(void *arg) { (void)arg; return STATUS_NOT_SUPPORTED; }

static void media_free(struct media_decoder *d)
{
#ifdef USE_MEDIA_HW
    media_hw_close(d->hw);
#endif
    sws_freeContext(d->scale);
    av_frame_free(&d->scaled);
    avcodec_free_context(&d->ctx);
    av_frame_free(&d->frame);
    swr_free(&d->swr);
    av_free(d->pcm);
    free(d);
}

/* MF workers can flush or destroy a transform while another worker is
 * decoding. Look up opaque IDs under the registry lock and take the
 * per-transform lock before dropping it. No operation takes these in reverse. */
static pthread_mutex_t registry_lock = PTHREAD_MUTEX_INITIALIZER;
static struct media_decoder *decoders;
static UINT64 next_id;

static struct media_decoder *media_acquire(UINT64 id, int remove_entry)
{
    struct media_decoder **link, *d;
    pthread_mutex_lock(&registry_lock);
    for (link = &decoders; *link && (*link)->id != id; link = &(*link)->next) {}
    if ((d = *link))
    {
        if (remove_entry) *link = d->next;
        pthread_mutex_lock(&d->lock);
    }
    pthread_mutex_unlock(&registry_lock);
    return d;
}

static NTSTATUS media_destroy(void *arg)
{
    struct media_decoder *d = media_acquire(*(UINT64 *)arg, 1);
    if (!d) return STATUS_INVALID_HANDLE;
    pthread_mutex_unlock(&d->lock);
    pthread_mutex_destroy(&d->lock);
    wine_nx_runtime_trace(d->video ? "[CODEC] closing H264" : "[CODEC] closing AAC");
    media_free(d);
    return 0;
}

static unsigned audio_tag(const struct wg_media_type *type)
{
    WAVEFORMATEX *w = type->u.audio;
    if (!w || type->format_size < sizeof(*w)) return 0;
    if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE && type->format_size >= sizeof(WAVEFORMATEXTENSIBLE))
        return ((WAVEFORMATEXTENSIBLE *)w)->SubFormat.Data1;
    return w->wFormatTag;
}

static NTSTATUS set_output(struct media_decoder *d, const struct wg_media_type *type)
{
    if (d->video)
    {
        MFVIDEOFORMAT *v = type->u.video;
        if (!v || type->format_size < sizeof(*v) || type->major.Data1 != FCC('v','i','d','s'))
            return STATUS_INVALID_PARAMETER;
        switch (v->guidFormat.Data1)
        {
        case NV12: case I420: case IYUV: case YV12: case YUY2: break;
        default: return STATUS_NOT_SUPPORTED;
        }
        d->video_major = type->major;
        d->video_subtype = v->guidFormat;
        d->change_pending = FALSE;
        d->fourcc = v->guidFormat.Data1;
        d->width = v->videoInfo.dwWidth;
        d->height = v->videoInfo.dwHeight;
    }
    else
    {
        WAVEFORMATEX *w = type->u.audio;
        unsigned tag = audio_tag(type);
        if (!tag || type->major.Data1 != FCC('a','u','d','s') || !w->nChannels || w->nChannels > 8 ||
            !w->nSamplesPerSec || w->nSamplesPerSec > 192000) return STATUS_INVALID_PARAMETER;
        if (tag == WAVE_FORMAT_IEEE_FLOAT && w->wBitsPerSample == 32) d->pcm_format = AV_SAMPLE_FMT_FLT;
        else if (tag == WAVE_FORMAT_PCM && w->wBitsPerSample == 16) d->pcm_format = AV_SAMPLE_FMT_S16;
        else return STATUS_NOT_SUPPORTED;
        d->channels = w->nChannels;
        d->rate = w->nSamplesPerSec;
        d->block = d->channels * av_get_bytes_per_sample(d->pcm_format);
        swr_free(&d->swr);
        d->offset = d->length = 0;
    }
    return 0;
}

/* Wine asks for the size first, then supplies a CoTaskMem buffer.
 * Describe the retained frame, not the provisional 1920x1080 media type. */
static NTSTATUS do_get(struct media_decoder *d, void *arg)
{
    struct wg_transform_get_output_type_params *p = arg;
    MFVIDEOFORMAT *v = p->media_type.u.video;
    UINT32 capacity = p->media_type.format_size;

    if (!d->video) return STATUS_NOT_SUPPORTED;
    p->media_type.major = d->video_major;
    p->media_type.format_size = sizeof(*v);
    if (!v || capacity < sizeof(*v)) return STATUS_BUFFER_TOO_SMALL;
    memset(v, 0, sizeof(*v));
    v->dwSize = sizeof(*v);
    v->guidFormat = d->video_subtype;
    v->videoInfo.dwWidth = d->have_frame ? (unsigned)d->frame->width : d->width;
    v->videoInfo.dwHeight = d->have_frame ? (unsigned)d->frame->height : d->height;
    v->videoInfo.PixelAspectRatio.Numerator = v->videoInfo.PixelAspectRatio.Denominator = 1;
    v->videoInfo.InterlaceMode = MFVideoInterlace_Progressive;
    return 0;
}

static NTSTATUS do_set(struct media_decoder *d, void *arg)
{
    struct wg_transform_set_output_type_params *p = arg;
    return set_output(d, &p->media_type);
}

static NTSTATUS media_create(void *arg)
{
    struct wg_transform_create_params *p = arg;
    struct wg_media_type *in = &p->input_type;
    unsigned skip;
    int video = in->major.Data1 == FCC('v','i','d','s');
    struct media_decoder *d;
    const AVCodec *codec;
    NTSTATUS status;
    if (!in->u.format) return STATUS_INVALID_PARAMETER;
    if (video)
    {
        skip = sizeof(MFVIDEOFORMAT);
        if (in->format_size < skip || in->u.video->guidFormat.Data1 != FCC('H','2','6','4'))
            return STATUS_NOT_SUPPORTED;
    }
    else
    {
        unsigned tag = audio_tag(in);
        if (in->major.Data1 != FCC('a','u','d','s') || (tag != WAVE_FORMAT_MPEG_HEAAC &&
            tag != WAVE_FORMAT_RAW_AAC1 && tag != WAVE_FORMAT_MPEG_ADTS_AAC)) return STATUS_NOT_SUPPORTED;
        skip = in->u.audio->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? sizeof(WAVEFORMATEXTENSIBLE)
                                                                  : sizeof(WAVEFORMATEX);
        /* MF_MT_USER_DATA normally starts with the HE-AAC fields, but
         * some sources supply only AudioSpecificConfig. */
        if (tag == WAVE_FORMAT_MPEG_HEAAC && in->format_size - skip >= sizeof(HEAACWAVEINFO) - sizeof(WAVEFORMATEX))
        {
            WORD payload;
            memcpy(&payload, (BYTE *)in->u.format + skip, sizeof(payload));
            if (payload > 1) return STATUS_NOT_SUPPORTED;
            skip += sizeof(HEAACWAVEINFO) - sizeof(WAVEFORMATEX);
        }
    }
    codec = avcodec_find_decoder(video ? AV_CODEC_ID_H264 : AV_CODEC_ID_AAC);
    if (!codec) return STATUS_NOT_SUPPORTED;
    if (!(d = calloc(1, sizeof(*d)))) return STATUS_NO_MEMORY;
    d->video = video;
    d->allow_change = p->attrs.allow_format_change;
    if ((status = set_output(d, &p->output_type))) goto failed;
    status = STATUS_NO_MEMORY;
    if (!(d->ctx = avcodec_alloc_context3(codec)) || !(d->frame = av_frame_alloc())) goto failed;
    d->ctx->thread_count = 1;
    d->ctx->pkt_timebase = (AVRational){1, CLOCK_HZ};
    if (!video)
    {
        d->ctx->sample_rate = in->u.audio->nSamplesPerSec;
        av_channel_layout_default(&d->ctx->ch_layout, in->u.audio->nChannels);
    }
    if (in->format_size > skip)
    {
        unsigned len = in->format_size - skip;
        if (len > 1024 * 1024 || !(d->ctx->extradata = av_mallocz(len + AV_INPUT_BUFFER_PADDING_SIZE))) goto failed;
        memcpy(d->ctx->extradata, (BYTE *)in->u.format + skip, len);
        d->ctx->extradata_size = len;
    }
    if (avcodec_open2(d->ctx, codec, NULL) < 0) { status = STATUS_NOT_SUPPORTED; goto failed; }
    {
        char line[128];
        snprintf(line, sizeof(line), "[CODEC] opened %s extra=%d output=%ux%u format=%x rate=%d channels=%d",
                video ? "H264" : "AAC", d->ctx->extradata_size, d->width, d->height, d->fourcc, d->rate, d->channels);
        wine_nx_runtime_trace(line);
    }
    if (pthread_mutex_init(&d->lock, NULL)) { status = STATUS_NO_MEMORY; goto failed; }
    pthread_mutex_lock(&registry_lock);
    p->transform = d->id = ++next_id;
    d->next = decoders;
    decoders = d;
    pthread_mutex_unlock(&registry_lock);
    return 0;
failed:
    media_free(d);
    return status;
}

static void media_error(struct media_decoder *d, const char *op, int error)
{
    char line[160];
    if (d->error_logged) return;
    d->error_logged = 1;
    snprintf(line, sizeof(line), "[CODEC] %s %s failed code=%d frame=%dx%d output=%ux%u",
            d->video ? "H264" : "AAC", op, error, d->frame->width, d->frame->height, d->width, d->height);
    wine_nx_runtime_trace(line);
}

static NTSTATUS do_push(struct media_decoder *d, void *arg)
{
    struct wg_transform_push_data_params *p = arg;
    struct wg_sample *s = p->sample;
    AVPacket *pkt;
    int rc;
    if (d->drain) { p->result = MF_E_NOTACCEPTING; return 0; }
    if (!s->size || !s->data || s->size > s->max_size || s->size > INT_MAX) return STATUS_INVALID_PARAMETER;
    if (!(pkt = av_packet_alloc())) return STATUS_NO_MEMORY;
    if (av_new_packet(pkt, s->size) < 0) { av_packet_free(&pkt); return STATUS_NO_MEMORY; }
    /* MF unlocks the input after the call. FFmpeg needs owned, padded storage. */
    memcpy(pkt->data, (void *)(uintptr_t)s->data, s->size);
    if (s->flags & WG_SAMPLE_FLAG_HAS_PTS) pkt->pts = s->pts;
    if (s->flags & WG_SAMPLE_FLAG_HAS_DURATION) pkt->duration = s->duration;
    if (s->flags & WG_SAMPLE_FLAG_SYNC_POINT) pkt->flags |= AV_PKT_FLAG_KEY;
    if (d->video && !d->first_packet) wine_nx_runtime_trace("[CODEC] H264 submitting first packet");
#ifdef USE_MEDIA_HW
    if (d->hw)
    {
        int64_t begin = av_gettime_relative();
        int submitted = media_hw_send(d->hw, pkt);
        d->send_us += av_gettime_relative() - begin;
        if (!submitted)
        {
            av_packet_free(&pkt);
            p->result = S_OK;
            return 0;
        }
        media_hw_close(d->hw);
        d->hw = NULL;
        avcodec_flush_buffers(d->ctx);
        d->wait_key = 1;
    }
    /* Some sources omit CleanPoint. Let FFmpeg inspect the stream
     * itself if no marked keyframe arrives within one second at 30 Hz. */
    if (d->wait_key && d->wait_key++ <= 30 && !(pkt->flags & AV_PKT_FLAG_KEY))
    {
        av_packet_free(&pkt);
        p->result = S_OK;
        return 0;
    }
    d->wait_key = 0;
#endif
    rc = avcodec_send_packet(d->ctx, pkt);
#ifdef USE_MEDIA_HW
    /* Use libavcodec's SPS parsing for the actual stream size. Wine's
     * initial output type is often only a provisional 1920x1080. */
    if (!rc && !d->first_packet && wine_nx_hw_video && d->video && d->fourcc == NV12)
    {
        d->hw = media_hw_create(d->ctx);
        if (d->hw && media_hw_send(d->hw, pkt) < 0)
        {
            media_hw_close(d->hw);
            d->hw = NULL;
        }
        if (d->hw) avcodec_flush_buffers(d->ctx);
        else wine_nx_runtime_trace("[CODEC] using software H264");
    }
#endif
    d->first_packet = 1;
    av_packet_free(&pkt);
    d->blocked = rc == AVERROR(EAGAIN);
    if (rc < 0 && !d->blocked) media_error(d, "send", rc);
    p->result = d->blocked ? MF_E_NOTACCEPTING : rc < 0 ? E_FAIL : S_OK;
    return 0;
}

/* Keep Wine's initial type for larger movies of the same aspect ratio.
 * Scale into owned, aligned planes so SIMD padding never crosses MF buffers. */
static int scale_to_output(const struct media_decoder *d)
{
    return d->width && d->height && !(d->width & 1) && !(d->height & 1) &&
           d->width < (unsigned)d->frame->width && d->height < (unsigned)d->frame->height &&
           (uint64_t)d->width * d->frame->height == (uint64_t)d->height * d->frame->width;
}

static HRESULT scale_frame(struct media_decoder *d)
{
    AVFrame *f = d->frame;
    if (!d->scaled || d->scaled->width != (int)d->width || d->scaled->height != (int)d->height)
    {
        av_frame_free(&d->scaled);
        if (!(d->scaled = av_frame_alloc())) return E_OUTOFMEMORY;
        d->scaled->format = AV_PIX_FMT_YUV420P;
        d->scaled->width = d->width;
        d->scaled->height = d->height;
        if (av_frame_get_buffer(d->scaled, 32) < 0)
        {
            av_frame_free(&d->scaled);
            return E_OUTOFMEMORY;
        }
    }
    d->scale = sws_getCachedContext(d->scale, f->width, f->height, f->format,
            d->width, d->height, AV_PIX_FMT_YUV420P, SWS_FAST_BILINEAR, NULL, NULL, NULL);
    if (!d->scale) return E_FAIL;
    if (sws_scale(d->scale, (const uint8_t *const *)f->data, f->linesize, 0, f->height,
                  d->scaled->data, d->scaled->linesize) != (int)d->height) return E_FAIL;
    return S_OK;
}

/* MF buffers may have an aligned stride and padded bottom rows. */
static HRESULT copy_video(struct media_decoder *d, struct wg_sample *s)
{
    AVFrame *f = d->frame;
#if defined(USE_MEDIA_HW) && defined(__aarch64__)
    if (f->format == AV_PIX_FMT_NV12 && d->fourcc == NV12 &&
        ((d->width == 1280 && d->height == 720) || (d->width == 640 && d->height == 360)) &&
        ((f->width == 2560 && f->height == 1440) || (f->width == 1920 && f->height == 1080)))
    {
        unsigned pitch = s->stride > 0 ? (unsigned)s->stride : d->width;
        unsigned rows = d->height * 3 / 2;
        void (*reduce)(uint8_t *, unsigned, const uint8_t *, unsigned, unsigned, int) =
                d->height == 360 ? nx_nv12_360_plane : nx_nv12_720_plane;
        if (s->stride < 0 || pitch < d->width || (pitch & 1)) return MF_E_INVALIDMEDIATYPE;
        if (pitch > s->max_size / rows) return MF_E_BUFFERTOOSMALL;
        uint8_t *dst = (void *)(uintptr_t)s->data;
        for (unsigned i=0; i<2; ++i)
            reduce(dst + i*d->height*pitch, pitch, f->data[i], f->linesize[i], f->width, i);
        s->size = pitch * rows;
        return S_OK;
    }
#endif
    if (scale_to_output(d))
    {
        HRESULT hr = scale_frame(d);
        if (FAILED(hr)) return hr;
        f = d->scaled;
    }
    unsigned w = f->width, h = f->height, y, x;
    unsigned width = d->width ? d->width : w, height = d->height ? d->height : h;
    int packed = d->fourcc == YUY2;
    unsigned stride = s->stride > 0 ? (unsigned)s->stride : width * (packed ? 2 : 1);
    uint8_t *dst = (void *)(uintptr_t)s->data;
    if (f->format == AV_PIX_FMT_NV12 && d->fourcc == NV12 && width == w && height == h)
    {
        if (s->stride < 0 || stride < w || ((w | h) & 1)) return MF_E_INVALIDMEDIATYPE;
        size_t bytes = (size_t)stride * h * 3 / 2;
        if (bytes > s->max_size) return MF_E_BUFFERTOOSMALL;
        for (int i = 0; i < 2; ++i)
        {
            unsigned rows = i ? h/2 : h;
            if (stride == w && f->linesize[i] == (int)w)
                memcpy(dst, f->data[i], (size_t)rows * w);
            else for (y=0; y<rows; ++y)
                memcpy(dst + (size_t)y * stride, f->data[i] + (size_t)y * f->linesize[i], w);
            dst += (size_t)stride * rows;
        }
        s->size = bytes;
        return S_OK;
    }
    if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) ||
        ((w | h | width | height | stride) & 1) || w > width || h > height ||
        width > 16384 || height > 16384 || stride < width * (packed ? 2 : 1) || s->stride < 0)
        return MF_E_INVALIDMEDIATYPE;
    size_t plane = (size_t)stride * height;
    size_t bytes = packed ? plane : plane + plane / 2;
    if (bytes > s->max_size) return MF_E_BUFFERTOOSMALL;
    if (stride != w * (packed ? 2 : 1) || height != h)
    {
        memset(dst, 0, plane);
        if (!packed) memset(dst + plane, 128, plane / 2);
    }
    for (y = 0; y < h; ++y)
    {
        const uint8_t *luma = f->data[0] + (ptrdiff_t)y * f->linesize[0];
        const uint8_t *u = f->data[1] + (ptrdiff_t)(y/2) * f->linesize[1];
        const uint8_t *v = f->data[2] + (ptrdiff_t)(y/2) * f->linesize[2];
        uint8_t *row = dst + (size_t)y * stride;
        if (packed)
        {
            for (x = 0; x < w; x += 2)
            {
                row[2*x] = luma[x]; row[2*x+1] = u[x/2];
                row[2*x+2] = luma[x+1]; row[2*x+3] = v[x/2];
            }
            continue;
        }
        memcpy(row, luma, w);
        if (y & 1) continue;
        if (d->fourcc == NV12)
        {
            row = dst + plane + (size_t)(y/2) * stride;
            for (x = 0; x < w/2; ++x) { row[2*x] = u[x]; row[2*x+1] = v[x]; }
        }
        else
        {
            row = dst + plane + (size_t)(y/2) * (stride/2);
            memcpy(row, d->fourcc == YV12 ? v : u, w/2);
            memcpy(row + plane/4, d->fourcc == YV12 ? u : v, w/2);
        }
    }
    s->size = bytes;
    return S_OK;
}

static int convert_audio(struct media_decoder *d, AVFrame *f)
{
    int rc;
    if (!d->swr)
    {
        AVChannelLayout out;
        if (!f) return 0;
        av_channel_layout_default(&out, d->channels);
        rc = swr_alloc_set_opts2(&d->swr, &out, d->pcm_format, d->rate,
                                 &f->ch_layout, f->format, f->sample_rate, 0, NULL);
        av_channel_layout_uninit(&out);
        if (rc < 0 || (rc = swr_init(d->swr)) < 0) { swr_free(&d->swr); return rc; }
    }
    int samples = swr_get_out_samples(d->swr, f ? f->nb_samples : 0);
    if (samples <= 0) return samples;
    if (samples > INT_MAX / d->block) return AVERROR(EINVAL);
    av_fast_malloc(&d->pcm, &d->capacity, samples * d->block);
    if (!d->pcm) return AVERROR(ENOMEM);
    rc = swr_convert(d->swr, &d->pcm, samples, f ? (const uint8_t **)f->extended_data : NULL,
                     f ? f->nb_samples : 0);
    if (rc > 0)
    {
        d->offset = 0;
        d->length = rc * d->block;
    }
    return rc;
}

static NTSTATUS do_read(struct media_decoder *d, void *arg)
{
    struct wg_transform_read_data_params *p = arg;
    struct wg_sample *s = p->sample;
    int rc;
    if (!s->data) return STATUS_INVALID_PARAMETER;
    s->flags = s->size = 0;
    p->result = MF_E_TRANSFORM_NEED_MORE_INPUT;
    while (!d->have_frame && d->offset == d->length)
    {
#ifdef USE_MEDIA_HW
        if (d->hw)
        {
            int64_t begin = av_gettime_relative();
            rc = media_hw_receive(d->hw, d->frame, d->drain);
            d->receive_us += av_gettime_relative() - begin;
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return 0;
            if (rc < 0)
            {
                media_hw_close(d->hw);
                d->hw = NULL;
                avcodec_flush_buffers(d->ctx);
                d->wait_key = 1;
                return 0;
            }
        }
        else
#endif
            rc = avcodec_receive_frame(d->ctx, d->frame);
        d->blocked = 0;
        if (rc == AVERROR(EAGAIN) && d->drain == 1)
        {
            rc = avcodec_send_packet(d->ctx, NULL);
            if (!rc) { d->drain = 2; continue; }
        }
        if (rc == AVERROR(EAGAIN)) return 0;
        if (rc == AVERROR_EOF)
        {
            if (d->video || (rc = convert_audio(d, NULL)) == 0) return 0;
            if (rc > 0) break;
        }
        if (rc < 0) { media_error(d, "receive", rc); p->result = E_FAIL; return 0; }
        d->pts = d->frame->pts;
        d->duration = d->frame->duration;
        if (d->video) { d->have_frame = 1; break; }
        rc = convert_audio(d, d->frame);
        av_frame_unref(d->frame);
        if (rc < 0) { media_error(d, "convert", rc); p->result = E_FAIL; return 0; }
    }
    if (d->video)
    {
        /* Never touch a buffer sized for the previous type. ProcessOutput
         * retries this frame after GetOutputAvailableType/SetOutputType. */
        if (!d->logged && !d->change_pending && !d->error_logged)
        {
            char line[144];
            snprintf(line, sizeof(line), "[CODEC] H264 decoded %dx%d -> %ux%u stride=%d capacity=%u scale=%d",
                    d->frame->width, d->frame->height, d->width, d->height, s->stride, s->max_size, scale_to_output(d));
            wine_nx_runtime_trace(line);
        }
        if (d->allow_change && !scale_to_output(d) && ((unsigned)d->frame->width != d->width ||
                                (unsigned)d->frame->height != d->height))
        {
            if (!d->change_pending)
            {
                char line[128];
                snprintf(line, sizeof(line), "[CODEC] H264 stream change %ux%u -> %dx%d",
                         d->width, d->height, d->frame->width, d->frame->height);
                wine_nx_runtime_trace(line);
                d->change_pending = TRUE;
            }
            p->result = MF_E_TRANSFORM_STREAM_CHANGE;
            return 0;
        }
#ifdef USE_MEDIA_HW
        int64_t copy_begin = av_gettime_relative();
#endif
        p->result = copy_video(d, s);
        if (FAILED(p->result)) { media_error(d, "copy", p->result); return 0; }
        if (d->frame->flags & AV_FRAME_FLAG_KEY) s->flags |= WG_SAMPLE_FLAG_SYNC_POINT;
        d->have_frame = 0;
        av_frame_unref(d->frame);
#ifdef USE_MEDIA_HW
        media_hw_release(d->hw);
        if (d->hw)
        {
            d->copy_us += av_gettime_relative() - copy_begin;
            if (++d->measured == 30 || !(d->measured % 240))
            {
                char line[160];
                snprintf(line, sizeof(line), "[CODEC] HW frames=%u mean_us submit=%lld acquire=%lld scale_copy=%lld",
                        d->measured, (long long)(d->send_us / d->measured),
                        (long long)(d->receive_us / d->measured), (long long)(d->copy_us / d->measured));
                wine_nx_runtime_trace(line);
            }
        }
#endif
    }
    else
    {
        unsigned n = min(d->length - d->offset, s->max_size);
        n -= n % d->block;
        if (!n) { p->result = MF_E_BUFFERTOOSMALL; return 0; }
        memcpy((void *)(uintptr_t)s->data, d->pcm + d->offset, n);
        s->size = n;
        d->duration = av_rescale(d->offset / d->block + n / d->block, CLOCK_HZ, d->rate)
                    - av_rescale(d->offset / d->block, CLOCK_HZ, d->rate);
        d->offset += n;
        if (d->offset < d->length) s->flags |= WG_SAMPLE_FLAG_INCOMPLETE;
    }
    if (d->pts != AV_NOPTS_VALUE)
    {
        s->pts = d->pts;
        s->flags |= WG_SAMPLE_FLAG_HAS_PTS | WG_SAMPLE_FLAG_PRESERVE_TIMESTAMPS;
        if (!d->video) d->pts = av_sat_add64(d->pts, d->duration);
    }
    if (d->duration > 0)
    {
        s->duration = d->duration;
        s->flags |= WG_SAMPLE_FLAG_HAS_DURATION;
    }
    if (!d->logged)
    {
        char line[128];
        d->logged = 1;
        snprintf(line, sizeof(line), "[CODEC] %s first output bytes=%u video=%ux%u audio=%dHz/%d",
                d->video ? "H264" : "AAC", s->size, d->width, d->height, d->rate, d->channels);
        wine_nx_runtime_trace(line);
    }
    p->result = S_OK;
    return 0;
}

static NTSTATUS do_status(struct media_decoder *d, void *arg)
{
    struct wg_transform_get_status_params *p = arg;
    p->accepts_input = !d->blocked && !d->drain && !d->change_pending;
    return 0;
}

static NTSTATUS do_drain(struct media_decoder *d, void *arg)
{
    (void)arg;
    if (!d->drain) d->drain = 1;
    return 0;
}

static NTSTATUS do_flush(struct media_decoder *d, void *arg)
{
    (void)arg;
#ifdef USE_MEDIA_HW
    if (d->hw && media_hw_flush(d->hw) < 0)
    {
        media_hw_close(d->hw);
        d->hw = NULL;
    }
    d->wait_key = 0;
#endif
    avcodec_flush_buffers(d->ctx);
    av_frame_unref(d->frame);
    swr_free(&d->swr);
    d->drain = d->blocked = d->have_frame = d->change_pending = 0;
    d->offset = d->length = 0;
    return 0;
}

/* All Wine transform operations start with the 64-bit transform ID. */
static NTSTATUS media_call(void *arg, NTSTATUS (*op)(struct media_decoder *, void *))
{
    UINT64 id;
    memcpy(&id, arg, sizeof(id));
    struct media_decoder *d = media_acquire(id, 0);
    if (!d) return STATUS_INVALID_HANDLE;
    NTSTATUS status = op(d, arg);
    pthread_mutex_unlock(&d->lock);
    return status;
}

static NTSTATUS media_get(void *arg) { return media_call(arg, do_get); }
static NTSTATUS media_set(void *arg) { return media_call(arg, do_set); }
static NTSTATUS media_read(void *arg) { return media_call(arg, do_read); }
static NTSTATUS media_push(void *arg) { return media_call(arg, do_push); }
static NTSTATUS media_flush(void *arg) { return media_call(arg, do_flush); }
static NTSTATUS media_status(void *arg) { return media_call(arg, do_status); }
static NTSTATUS media_drain(void *arg) { return media_call(arg, do_drain); }

const unixlib_entry_t wine_nx_media_unix_funcs[unix_wg_funcs_count] =
{
    [unix_wg_init_gstreamer] = media_ok,
    [unix_wg_parser_create ... unix_wg_parser_stream_seek] = media_unsupported,
    [unix_wg_transform_create] = media_create,
    [unix_wg_transform_destroy] = media_destroy,
    [unix_wg_transform_get_output_type] = media_get,
    [unix_wg_transform_set_output_type] = media_set,
    [unix_wg_transform_push_data] = media_push,
    [unix_wg_transform_read_data] = media_read,
    [unix_wg_transform_get_status] = media_status,
    [unix_wg_transform_drain] = media_drain,
    [unix_wg_transform_flush] = media_flush,
    [unix_wg_transform_notify_qos] = media_ok,
    [unix_wg_muxer_create ... unix_wg_muxer_finalize] = media_unsupported,
};

#ifdef USE_MEDIA_HW
/* Manual exit bypasses MF destruction. Only called after Wine workers exit. */
void wine_nx_media_shutdown(void)
{
    while (decoders)
    {
        UINT64 id = decoders->id;
        media_destroy(&id);
    }
}
#endif
