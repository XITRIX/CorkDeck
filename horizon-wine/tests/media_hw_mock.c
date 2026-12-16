/* Exercise the native session lifecycle without a console. Fake only the
 * SDK calls: input packets, bitstream filtering and MF output are real. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef unsigned Result;
#define R_FAILED(rc) ((rc) != 0)
#define R_VALUE(rc) (rc)
#define KERNELRESULT(code) 1
#define VIDEO_DECODER_MAX_FRAME_RATE 60
#define VIDDEC_MAX_IMAGES 8
#define ViddecCodec_H264 0
typedef struct { unsigned codec,width,height,frame_rate,image_count,max_sample_size,color_policy;
    const uint8_t *codec_config; size_t codec_config_size; } VideoDecoderConfig;
typedef struct { int held, ready, stale; int64_t stamp, old_stamp; } VideoDecoder;
typedef struct { unsigned width,height,pitches[2]; const uint8_t *planes[2]; int64_t timestamp_ns; } VideoFrame;
int mock_opened, mock_sent, mock_released, mock_eos, mock_closed, mock_fail;
static uint8_t image[2560*1440*3/2];
void mock_recycle_image(void) { memset(image, 0, sizeof(image)); }
static Result videoDecoderCreate(VideoDecoder *d, const VideoDecoderConfig *cfg)
{
    (void)d;
    assert(cfg->width == 2560 && cfg->height == 1440);
    assert(cfg->codec_config_size > 8 && !memcmp(cfg->codec_config,"\0\0\0\1",4));
    assert((cfg->codec_config[4]&31) == 7);
    if (mock_fail) return 17;
    memset(image,81,2560*1440);
    for (unsigned i=2560*1440;i<sizeof(image);i+=2) { image[i]=90; image[i+1]=240; }
    ++mock_opened;
    return 0;
}
static Result videoDecoderSubmit(VideoDecoder *d, const uint8_t *p, size_t n, int64_t stamp, int last, uint64_t timeout)
{
    assert(n>4 && (!memcmp(p,"\0\0\1",3) || !memcmp(p,"\0\0\0\1",4)));
    assert(timeout && !d->ready && !d->held);
    ++mock_sent;
    mock_eos += last;
    /* The console echoes whole microseconds even though the API uses ns. */
    d->stamp = stamp / 1000 * 1000;
    d->ready=1;
    return 0;
}
static Result videoDecoderGetFrame(VideoDecoder *d, VideoFrame *out, uint64_t timeout)
{
    (void)timeout;
    if (!d->ready) return 1;
    if (d->stale)
    {
        static const uint8_t stale_y[2560*1440] = {255};
        --d->stale;
        d->held=1;
        *out=(VideoFrame){2560,1440,{2560,2560},{stale_y,image+2560*1440},d->old_stamp};
        return 0;
    }
    d->ready=0;
    d->held=1;
    *out=(VideoFrame){2560,1440,{2560,2560},{image,image+2560*1440},d->stamp};
    return 0;
}
static void videoDecoderReleaseFrame(VideoDecoder *d, VideoFrame *frame)
{
    (void)frame;
    assert(d->held);
    d->held=0;
    ++mock_released;
}
static Result videoDecoderFlush(VideoDecoder *d) { assert(!d->held); d->ready=0; return 0; }
static void videoDecoderClose(VideoDecoder *d) { assert(!d->held); ++mock_closed; }
#include "../source/media_hw.c"

/* B-frame output order need not match packet submission order. */
void mock_check_reordering(void)
{
    struct media_hw hw = {0};
    AVFrame *frame = av_frame_alloc();
    assert(frame);
    hw.submitted = 2;
    hw.timing[0] = (struct media_timing){20000, 200, 300, 1};
    hw.timing[1] = (struct media_timing){10000, 100, 100, 1};
    hw.decoder.ready = 1;
    hw.decoder.stamp = 10000;
    assert(!media_hw_receive(&hw, frame, 0) && frame->pts == 100 && frame->duration == 100);
    media_hw_release(&hw);
    hw.decoder.ready = 1;
    hw.decoder.stamp = 20000;
    assert(!media_hw_receive(&hw, frame, 0) && frame->pts == 200 && frame->duration == 300);
    media_hw_release(&hw);
    assert(!hw.timing[0].valid && !hw.timing[1].valid);
    av_frame_free(&frame);
}

/* Queue old pictures before and inside the next pass. Check pixel identity
 * as well as counts: assigning the previous tail a fresh PTS must fail. */
void mock_check_loops(void)
{
    struct media_hw hw = {0};
    AVFrame *frame = av_frame_alloc();
    hw.first_image = av_frame_alloc();
    hw.pending = av_packet_alloc();
    assert(!av_bsf_get_null_filter(&hw.filter) && !av_bsf_init(hw.filter));
    assert(frame && hw.first_image && hw.pending);
    hw.first_image->format = AV_PIX_FMT_NV12;
    hw.first_image->width = 16;
    hw.first_image->height = 16;
    assert(!av_frame_get_buffer(hw.first_image, 32));
    int64_t previous = 0;
    for (unsigned pass = 0; pass < 8; ++pass)
    {
        const int fps = pass < 4 ? 24 : 30;
        hw.preview = 1;
        hw.preview_pts = 0;
        hw.preview_duration = 10000000 / fps;
        assert(!media_hw_receive(&hw, frame, 0) && frame->pts == 0);
        unsigned delivered = 1;
        assert(media_hw_receive(&hw, frame, 0) == AVERROR(EAGAIN));
        for (int i = 0; i < fps; ++i)
        {
            int64_t pts = i * 10000000LL / fps;
            assert(!av_new_packet(hw.pending, 5));
            memcpy(hw.pending->data, "\0\0\0\1\x65", 5);
            hw.pending->pts = pts;
            hw.pending->duration = 10000000 / fps;
            assert(!submit(&hw, i == fps - 1));
            if (pass && (!i || i == 10))
            {
                hw.decoder.stale = pass;
                hw.decoder.old_stamp = previous;
            }
            if (i == fps - 1) previous = hw.decoder.stamp;
            image[0] = i;
            int rc = media_hw_receive(&hw, frame, 0);
            if (!i) { assert(rc == AVERROR(EAGAIN) && !hw.held && !hw.decoder.ready); continue; }
            assert(!rc && frame->pts == pts && frame->duration == 10000000 / fps);
            assert(!hw.decoder.ready && !hw.decoder.stale && frame->data[0][0] == i);
            ++delivered;
            media_hw_release(&hw);
        }
        assert(hw.stale == 2 * pass);
        assert(delivered == (unsigned)fps && hw.received == fps && !hw.skip_first);
        assert(media_hw_receive(&hw, frame, 1) == AVERROR_EOF);
        assert(!media_hw_flush(&hw));
    }
    av_frame_free(&frame);
    av_frame_free(&hw.first_image);
    av_packet_free(&hw.pending);
    av_bsf_free(&hw.filter);
}
