/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Switch 2 H.264. The MF transform lock serializes all access to a session. */
#include "media_hw.h"
#include <libavcodec/bsf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef MEDIA_HW_TEST
#include <switch/arm/counter.h>
#include <switch/result.h>
#include <switch2/video/decoder.h>
#endif

#ifndef MEDIA_HW_TEST
unsigned long long wine_nx_video_ns;
#define TIME_VIDEO(call) do { uint64_t t0 = armGetSystemTick(); call; \
    __atomic_add_fetch(&wine_nx_video_ns, armTicksToNs(armGetSystemTick()-t0), __ATOMIC_RELAXED); } while (0)
#else
#define TIME_VIDEO(call) do { call; } while (0)
#endif
int wine_nx_hw_video;
extern void wine_nx_runtime_trace(const char *);

/* More than the decoder's twelve-frame receive threshold. Metadata
 * belongs to the access unit, not the most recently submitted packet. */
#define MEDIA_TIMINGS 32
struct media_timing { int64_t stamp, pts, duration; int valid; };

struct media_hw
{
    VideoDecoder decoder;
    VideoFrame image;
    AVBSFContext *filter;
    AVPacket *pending;
    int opened, held, submitted, received;
    struct media_timing timing[MEDIA_TIMINGS];
    AVPacket *first_idr;
    AVFrame *first_image;
    int preview, skip_first;
    unsigned delivered, stale;
    int64_t stamp_base, high_stamp;
    int64_t preview_pts, preview_duration;
    unsigned loops;
};

static int hw_error(const char *where, unsigned rc)
{
    char line[128];
    snprintf(line, sizeof(line), "[CODEC] HW %s rc=%#x, reverting to FFmpeg", where, rc);
    wine_nx_runtime_trace(line);
    return AVERROR_EXTERNAL;
}

void media_hw_release(struct media_hw *hw)
{
    if (!hw || !hw->held) return;
    TIME_VIDEO(videoDecoderReleaseFrame(&hw->decoder, &hw->image));
    hw->held = 0;
}

void media_hw_close(struct media_hw *hw)
{
    if (!hw) return;
    media_hw_release(hw);
    if (hw->opened) TIME_VIDEO(videoDecoderClose(&hw->decoder));
    av_packet_free(&hw->pending);
    av_packet_free(&hw->first_idr);
    av_frame_free(&hw->first_image);
    av_bsf_free(&hw->filter);
    free(hw);
}

/* Extract only parameter sets and normalize three-byte Annex B prefixes. */
static size_t parameter_sets(uint8_t *out, size_t cap, const uint8_t *data, size_t n)
{
    size_t i = 0, used = 0;
    unsigned found = 0;
    while (i + 3 < n)
    {
        if (data[i] || data[i+1] || data[i+2] != 1) { ++i; continue; }
        size_t start = i += 3;
        unsigned type = data[start] & 31;
        while (i + 2 < n && (data[i] || data[i+1] || data[i+2] != 1)) ++i;
        size_t end = i + 2 >= n ? n : i;
        while (end > start && !data[end-1]) --end;
        if (type != 7 && type != 8) continue;
        if (end - start + 4 > cap - used) return 0;
        memcpy(out + used, "\0\0\0\1", 4);
        memcpy(out + used + 4, data + start, end - start);
        used += 4 + end - start;
        found |= 1u << (type - 7);
    }
    return found == 3 ? used : 0;
}

struct media_hw *media_hw_create(const AVCodecContext *ctx)
{
    const AVBitStreamFilter *filter = av_bsf_get_by_name("h264_mp4toannexb");
    struct media_hw *hw;
    uint8_t config[4096];
    char line[144];
    if (!filter || ctx->width <= 0 || ctx->height <= 0 || ctx->width > 3840 || ctx->height > 2160 ||
        ctx->pix_fmt != AV_PIX_FMT_YUV420P || !ctx->extradata_size) return NULL;
    if (!(hw = calloc(1, sizeof(*hw)))) return NULL;
    if (!(hw->pending = av_packet_alloc()) || av_bsf_alloc(filter, &hw->filter) < 0 ||
        avcodec_parameters_from_context(hw->filter->par_in, ctx) < 0) goto fail;
    hw->filter->time_base_in = ctx->pkt_timebase;
    if (av_bsf_init(hw->filter) < 0) goto fail;
    AVCodecParameters *par = hw->filter->par_out;
    size_t n = parameter_sets(config, sizeof(config), par->extradata, par->extradata_size);
    if (!n) goto fail;
    VideoDecoderConfig cfg = { .codec = ViddecCodec_H264, .width = ctx->width, .height = ctx->height,
        .frame_rate = 30, .image_count = VIDDEC_MAX_IMAGES, .max_sample_size = 4*1024*1024,
        .color_policy = 3, .codec_config = config, .codec_config_size = n };
    if (ctx->framerate.num > 0 && ctx->framerate.den > 0)
    {
        unsigned fps = (unsigned)(av_q2d(ctx->framerate) + 0.999);
        if (fps && fps <= VIDEO_DECODER_MAX_FRAME_RATE) cfg.frame_rate = fps;
    }
    Result rc; TIME_VIDEO(rc = videoDecoderCreate(&hw->decoder, &cfg));
    if (R_FAILED(rc)) { hw_error("create", rc); goto fail; }
    hw->opened = 1;
    snprintf(line, sizeof(line), "[CODEC] HW H264 opened %ux%u fps=%u config=%zu", cfg.width, cfg.height, cfg.frame_rate, n);
    wine_nx_runtime_trace(line);
    return hw;
fail:
    media_hw_close(hw);
    return NULL;
}

static int submit(struct media_hw *hw, int last)
{
    AVPacket *pkt = hw->pending;
    if (!pkt->size) return 0;
    int64_t stamp = pkt->pts == AV_NOPTS_VALUE ? 0 : av_rescale(pkt->pts, 100, 1);
    /* The decoder echoes timestamps. Give each pass a separate range so a
     * late output cannot match the same PTS after a seek back to zero.
     * Preserve relative timestamps for reordered pictures. */
    stamp = av_sat_add64(stamp, hw->stamp_base);
    /* The service returns whole microseconds in its nanosecond field.
     * Align only the hardware tag, retaining the original 100 ns PTS and
     * duration in the timing table for Media Foundation. */
    stamp = stamp / 1000 * 1000;
    if (stamp > hw->high_stamp) hw->high_stamp = stamp;
    Result rc; TIME_VIDEO(rc = videoDecoderSubmit(&hw->decoder, pkt->data, pkt->size, stamp, last, 50000000));
    if (R_FAILED(rc)) return hw_error("submit", rc);
    hw->timing[hw->submitted % MEDIA_TIMINGS] =
        (struct media_timing){stamp, pkt->pts, pkt->duration, 1};
    ++hw->submitted;
    av_packet_unref(pkt);
    return 0;
}

/* Only reuse a self-contained picture in the same decoder session. A
 * seek into a GOP must never show a picture from the preceding loop. */
static int starts_with_idr(const AVPacket *pkt)
{
    for (int i = 0; i + 3 < pkt->size; ++i)
    {
        if (pkt->data[i] || pkt->data[i+1] || pkt->data[i+2] != 1) continue;
        unsigned type = pkt->data[i+3] & 31;
        if (type >= 1 && type <= 5) return type == 5;
    }
    return 0;
}

static void prepare_loop(struct media_hw *hw)
{
    const AVPacket *pkt = hw->pending;
    if (!hw->first_image) av_packet_free(&hw->first_idr);
    if (pkt->pts == AV_NOPTS_VALUE || !starts_with_idr(pkt)) return;
    if (hw->first_image && hw->first_idr && pkt->size == hw->first_idr->size &&
        !memcmp(pkt->data, hw->first_idr->data, pkt->size))
    {
        hw->preview_pts = pkt->pts;
        hw->preview_duration = pkt->duration;
        hw->preview = 1;
    }
    else
    {
        av_packet_free(&hw->first_idr);
        av_frame_free(&hw->first_image);
        hw->first_idr = av_packet_clone(pkt);
    }
}

/* Retain a single access unit so drain can mark the last real sample EOS. */
int media_hw_send(struct media_hw *hw, const AVPacket *pkt)
{
    if (submit(hw, 0) < 0) return AVERROR_EXTERNAL;
    if (av_packet_ref(hw->pending, pkt) < 0) return AVERROR(ENOMEM);
    if (av_bsf_send_packet(hw->filter, hw->pending) < 0 ||
        av_bsf_receive_packet(hw->filter, hw->pending) < 0) return hw_error("Annex B", 0);
    if (!hw->submitted) prepare_loop(hw);
    return 0;
}

static int acquire_image(struct media_hw *hw, AVFrame *out, int drain)
{
    if (drain && submit(hw, 1) < 0) return AVERROR_EXTERNAL;
    int queued = hw->submitted - hw->received;
    if (!queued) return drain ? AVERROR_EOF : AVERROR(EAGAIN);
    VideoFrame *f = &hw->image;
    struct media_timing *match = NULL;
    for (unsigned attempt = 0; !match; ++attempt)
    {
        if (attempt >= MEDIA_TIMINGS) return hw_error("stale output limit", 0);
        Result rc; TIME_VIDEO(rc = videoDecoderGetFrame(&hw->decoder, f, drain ? 100000000 : queued >= 5 ? 20000000 : 0));
        if (R_VALUE(rc) == KERNELRESULT(TimedOut) && !drain && queued < 12) return AVERROR(EAGAIN);
        if (R_FAILED(rc)) return hw_error("receive", rc);
        hw->held = 1;
        for (unsigned i = 0; i < MEDIA_TIMINGS; ++i)
        {
            struct media_timing *t = &hw->timing[(hw->received + i) % MEDIA_TIMINGS];
            if (t->valid && t->stamp == f->timestamp_ns) { match = t; break; }
        }
        if (!match)
        {
            /* Neither charge this surface to the current pass nor let it
             * consume the duplicate suppression for a cached IDR. */
            if (!hw->stale++)
            {
                char line[144];
                snprintf(line, sizeof(line), "[CODEC] H264 unmatched hw_ns=%lld base=%lld index=%d",
                         (long long)f->timestamp_ns, (long long)hw->stamp_base, hw->received);
                wine_nx_runtime_trace(line);
            }
            media_hw_release(hw);
        }
    }
    if (!f->planes[0] || !f->planes[1] || !f->width || !f->height ||
        f->pitches[0] < f->width || f->pitches[1] < f->width) return hw_error("layout", 0);
    av_frame_unref(out);
    out->format = AV_PIX_FMT_NV12;
    out->width = f->width;
    out->height = f->height;
    out->pts = match->pts;
    out->duration = match->duration;
    match->valid = 0;
    for (int i=0; i<2; ++i)
    {
        out->data[i] = (uint8_t *)f->planes[i];
        out->linesize[i] = f->pitches[i];
    }
    ++hw->received;
    if (hw->received == 1 && hw->first_idr && !hw->first_image && hw->first_idr->pts == out->pts)
    {
        /* Hardware planes expire at ReleaseFrame. Cloning a non-refcounted
         * AVFrame copies its planes into independently owned FFmpeg buffers. */
        hw->first_image = av_frame_clone(out);
    }
    return 0;
}

int media_hw_receive(struct media_hw *hw, AVFrame *out, int drain)
{
    if (hw->preview)
    {
        hw->preview = 0;
        av_frame_unref(out);
        if (!av_frame_ref(out, hw->first_image))
        {
            out->pts = hw->preview_pts;
            out->duration = hw->preview_duration;
            hw->skip_first = 1;
            ++hw->delivered;
            if (++hw->loops <= 3 || !(hw->loops % 16))
            {
                char line[128];
                snprintf(line, sizeof(line), "[CODEC] H264 loop first frame ready count=%u pts=%lld duration=%lld",
                         hw->loops, (long long)out->pts, (long long)out->duration);
                wine_nx_runtime_trace(line);
            }
            return 0;
        }
    }
    /* Still decode the IDR to populate the hardware reference pictures.
     * Consume its matching output exactly once, including during drain. */
    int rc = acquire_image(hw, out, drain);
    if (!rc && hw->skip_first && !hw->timing[0].valid)
    {
        hw->skip_first = 0;
        av_frame_unref(out);
        media_hw_release(hw);
        rc = acquire_image(hw, out, drain);
    }
    if (!rc) ++hw->delivered;
    return rc;
}

int media_hw_flush(struct media_hw *hw)
{
    media_hw_release(hw);
    if (hw->submitted)
    {
        char line[160];
        snprintf(line, sizeof(line), "[CODEC] H264 flush submitted=%d received=%d delivered=%u pending=%d cached=%d stale=%u",
                 hw->submitted, hw->received, hw->delivered, !!hw->pending->size, !!hw->first_image, hw->stale);
        wine_nx_runtime_trace(line);
    }
    if (hw->submitted)
        hw->stamp_base = av_sat_add64(hw->high_stamp, 1000000000LL);
    av_packet_unref(hw->pending);
    av_bsf_flush(hw->filter);
    hw->submitted = hw->received = hw->preview = hw->skip_first = 0;
    hw->delivered = hw->stale = 0;
    memset(hw->timing, 0, sizeof(hw->timing));
    Result rc; TIME_VIDEO(rc = videoDecoderFlush(&hw->decoder));
    return R_FAILED(rc) ? hw_error("flush", rc) : 0;
}
