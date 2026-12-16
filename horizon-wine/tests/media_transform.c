/* Host regression: demux a 1 s 160x96 24 fps H.264 + stereo 48 kHz AAC MP4.
 * Invoke through the same Unix call table as Wine's Media Foundation DLL. */
#include <assert.h>
#include <libavformat/avformat.h>
#include "../source/media_unix.c"

void wine_nx_runtime_trace(const char *msg) { puts(msg); }

static void run(const char *file, int video, unsigned format)
{
    AVFormatContext *fmt = NULL;
    AVPacket *pkt = av_packet_alloc();
    struct wg_transform_create_params create = {0};
    MFVIDEOFORMAT vo = {0};
    WAVEFORMATEX ao = {0};
    int resize = video == 2, scale = video == 3, changed = 0;
    unsigned capacity = scale ? 1920 * 1080 * 3 / 2 : resize ? 2560 * 1440 * 3 / 2 : 160 * 96 * 2;
    unsigned char *data = malloc(capacity + 64);
    assert(data);
    memset(data + capacity, 0x5a, 64);
    int frames = 0, nonzero = 0;
#ifdef MEDIA_HW_TEST
    extern int mock_fail;
    AVPacket *loop[2] = {NULL, NULL};
    unsigned saved = 0;
#endif
    int64_t last = INT64_MIN;
    assert(pkt && !avformat_open_input(&fmt, file, NULL, NULL));
    assert(avformat_find_stream_info(fmt, NULL) >= 0);
    int index = av_find_best_stream(fmt, video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    assert(index >= 0);
    AVCodecParameters *par = fmt->streams[index]->codecpar;
    size_t hdr = video ? sizeof(MFVIDEOFORMAT) : sizeof(HEAACWAVEINFO);
    create.input_type.format_size = hdr + par->extradata_size;
    BYTE *blob = calloc(1, create.input_type.format_size);
    if (par->extradata_size) memcpy(blob + hdr, par->extradata, par->extradata_size);
    create.input_type.u.format = blob;
    if (video)
    {
        create.input_type.major.Data1 = FCC('v','i','d','s');
        create.input_type.u.video->guidFormat.Data1 = FCC('H','2','6','4');
        create.attrs.allow_format_change = TRUE;
        vo.videoInfo.dwWidth = resize || scale ? 1920 : 160;
        vo.videoInfo.dwHeight = resize ? 1088 : scale ? 1080 : 96;
        vo.guidFormat.Data1 = format;
        create.output_type.u.video = &vo;
        create.output_type.format_size = sizeof(vo);
    }
    else
    {
        create.input_type.major.Data1 = FCC('a','u','d','s');
        WAVEFORMATEX *wave = create.input_type.u.audio;
        wave->wFormatTag = WAVE_FORMAT_MPEG_HEAAC;
        wave->nChannels = ao.nChannels = 2;
        wave->nSamplesPerSec = ao.nSamplesPerSec = 48000;
        ao.wFormatTag = format;
        ao.wBitsPerSample = format == WAVE_FORMAT_PCM ? 16 : 32;
        ao.nBlockAlign = ao.nChannels * ao.wBitsPerSample / 8;
        create.output_type.u.audio = &ao;
        create.output_type.format_size = sizeof(ao);
    }
    create.output_type.major = create.input_type.major;
    assert(!wine_nx_media_unix_funcs[unix_wg_transform_create](&create));
    free(blob);
    for (;;)
    {
        int eof = av_read_frame(fmt, pkt) < 0;
        if (eof) assert(!wine_nx_media_unix_funcs[unix_wg_transform_drain](&create.transform));
        else
        {
            if (pkt->stream_index != index) { av_packet_unref(pkt); continue; }
#ifdef MEDIA_HW_TEST
            if (scale && wine_nx_hw_video && !mock_fail && saved < 2)
            {
                loop[saved] = av_packet_clone(pkt);
                assert(loop[saved]);
                ++saved;
            }
#endif
            struct wg_sample input = {.data=(uintptr_t)pkt->data, .size=pkt->size, .max_size=pkt->size,
                .pts=av_rescale_q(pkt->pts, fmt->streams[index]->time_base, (AVRational){1,CLOCK_HZ}),
                .flags=WG_SAMPLE_FLAG_HAS_PTS};
            struct wg_transform_push_data_params push = {create.transform, &input, E_FAIL};
            assert(!wine_nx_media_unix_funcs[unix_wg_transform_push_data](&push) && push.result == S_OK);
            av_packet_unref(pkt);
        }
        for (;;)
        {
            struct wg_sample out = {.data=(uintptr_t)data, .max_size=video ? capacity : 512};
            if (resize && !changed)
            {
                out.max_size = 1920 * 1088 * 3 / 2;
                memset(data, 0x5a, capacity);
            }
            struct wg_transform_read_data_params read = {create.transform, &out, E_FAIL};
            assert(!wine_nx_media_unix_funcs[unix_wg_transform_read_data](&read));
            if (read.result == MF_E_TRANSFORM_NEED_MORE_INPUT) break;
            if (read.result == MF_E_TRANSFORM_STREAM_CHANGE)
            {
                assert(resize && !changed && !frames && !out.size);
                for (unsigned i=0; i<capacity; ++i) assert(data[i] == 0x5a);
                struct wg_transform_get_output_type_params get = {.transform=create.transform};
                assert(wine_nx_media_unix_funcs[unix_wg_transform_get_output_type](&get) == STATUS_BUFFER_TOO_SMALL);
                assert(get.media_type.format_size == sizeof(vo));
                get.media_type.u.video = &vo;
                assert(!wine_nx_media_unix_funcs[unix_wg_transform_get_output_type](&get));
                assert(vo.dwSize == sizeof(vo) && vo.guidFormat.Data1 == NV12);
                assert(vo.videoInfo.dwWidth == 2560 && vo.videoInfo.dwHeight == 1440);
                struct wg_transform_set_output_type_params set = {create.transform, get.media_type};
                assert(!wine_nx_media_unix_funcs[unix_wg_transform_set_output_type](&set));
                changed = 1;
                continue;
            }
            assert(read.result == S_OK && out.size && out.size <= out.max_size);
            assert((out.flags & WG_SAMPLE_FLAG_HAS_PTS) && out.pts > last);
            last = out.pts;
            for (unsigned i=0; i<out.size; ++i) nonzero |= data[i];
            for (unsigned i=0; i<64; ++i) assert(data[capacity+i] == 0x5a);
            if (scale)
            {
                assert(!changed && out.size == capacity);
                assert(data[0] > 70 && data[0] < 95 && data[1920*1080+1] > 200);
            }
            else if (resize) assert(changed && out.size == capacity);
            else if (video) assert(out.size == (format == YUY2 ? 30720 : 23040));
            else assert(out.duration > 0);
            frames += video ? 1 : out.size / ao.nBlockAlign;
        }
        if (eof) break;
    }
    assert(nonzero && (video ? frames == (resize || scale ? 3 : 24) : frames >= 48000));
    assert(!wine_nx_media_unix_funcs[unix_wg_transform_flush](&create.transform));
#ifdef MEDIA_HW_TEST
    if (saved)
    {
        extern void mock_recycle_image(void);
        assert(saved == 2);
        mock_recycle_image();
        struct wg_sample input = {.data=(uintptr_t)loop[0]->data, .size=loop[0]->size,
            .max_size=loop[0]->size, .pts=90000000, .duration=416667,
            .flags=WG_SAMPLE_FLAG_HAS_PTS | WG_SAMPLE_FLAG_HAS_DURATION};
        struct wg_transform_push_data_params push = {create.transform, &input, E_FAIL};
        struct wg_sample out = {.data=(uintptr_t)data, .max_size=capacity-1};
        struct wg_transform_read_data_params read = {create.transform, &out, E_FAIL};
        memset(data,0,capacity);
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_push_data](&push) && push.result == S_OK);
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_read_data](&read));
        assert(read.result == MF_E_BUFFERTOOSMALL && !out.size);
        out.max_size = capacity;
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_read_data](&read));
        assert(read.result == S_OK && out.size == capacity && out.pts == input.pts && out.duration == input.duration);
        assert(data[0] > 70 && data[0] < 95 && data[1920*1080+1] > 200);
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_drain](&create.transform));
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_read_data](&read));
        assert(read.result == MF_E_TRANSFORM_NEED_MORE_INPUT && !out.size);
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_flush](&create.transform));
        input.data = (uintptr_t)loop[1]->data;
        input.size = input.max_size = loop[1]->size;
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_push_data](&push) && push.result == S_OK);
        assert(!wine_nx_media_unix_funcs[unix_wg_transform_read_data](&read));
        assert(read.result == MF_E_TRANSFORM_NEED_MORE_INPUT && !out.size);
        av_packet_free(&loop[0]);
        av_packet_free(&loop[1]);
        puts("Loop replay: retained NV12, new timestamps, short-buffer retry, drain, duplicate suppression and seek passed");
    }
#endif
    free(data);
    assert(!wine_nx_media_unix_funcs[unix_wg_transform_destroy](&create.transform));
    assert(wine_nx_media_unix_funcs[unix_wg_transform_flush](&create.transform) == STATUS_INVALID_HANDLE);
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
}

int main(int argc, char **argv)
{
    const unsigned formats[] = {NV12, I420, YV12, IYUV, YUY2};
    assert(argc == 3);
#ifdef MEDIA_HW_TEST
    extern int mock_opened, mock_sent, mock_released, mock_eos, mock_closed, mock_fail;
    wine_nx_hw_video = 1;
    run(argv[2], 3, NV12);
    assert(mock_opened == 1 && mock_sent == 4 && mock_released == 4 && mock_eos == 2 && mock_closed == 1);
    mock_fail = 1;
    run(argv[2], 3, NV12);
    assert(mock_opened == 1 && mock_sent == 4);
    wine_nx_hw_video = 0;
    extern void mock_check_reordering(void);
    mock_check_reordering();
    extern void mock_check_loops(void);
    mock_check_loops();
#endif
    run(argv[2], 2, NV12);
    run(argv[2], 3, NV12);
    for (unsigned i=0; i<5; ++i) run(argv[1], 1, formats[i]);
    run(argv[1], 0, WAVE_FORMAT_PCM);
    run(argv[1], 0, WAVE_FORMAT_IEEE_FLOAT);
    puts("Media transforms: H.264, AAC, timestamps, short buffers and drain passed");
}
