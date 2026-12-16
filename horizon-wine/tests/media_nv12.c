/* Compare the native NV12 reductions against scalar sampling,
 * including independent U and V lanes and non-contiguous pitches. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../source/media_nv12.h"

static unsigned mix(unsigned a, unsigned b, int half)
{
    return half ? (a + b + 1) / 2 : (a + (a + b) / 2 + 1) / 2;
}

static void test(unsigned width, unsigned uv)
{
    unsigned pitch = width + 32, rows = uv ? 360 : 720, out_pitch = 1344;
    unsigned src_rows = rows * width / 1280, step = uv + 1;
    unsigned char *src = malloc(src_rows * pitch), *dst = malloc(rows * out_pitch);
    int half = width == 2560;
    assert(src && dst);
    for (unsigned i=0; i<src_rows*pitch; ++i) src[i] = rand() & 255;
    memset(dst, 0x7d, rows*out_pitch);
    nx_nv12_720_plane(dst, out_pitch, src, pitch, width, uv);
    for (unsigned y=0; y<rows; ++y)
    {
        unsigned row = half ? y*2 : (y/2)*3 + (y%2)*2;
        unsigned next = half ? row+1 : (y/2)*3+1;
        for (unsigned x=0; x<1280; ++x)
        {
            unsigned pixel = x/step;
            unsigned a = half ? 2*pixel : (pixel/2)*3 + (pixel%2)*2;
            unsigned b = half ? a+1 : (pixel/2)*3+1;
            a = a*step + x%step;
            b = b*step + x%step;
            unsigned top = mix(src[row*pitch+a], src[row*pitch+b], half);
            unsigned bottom = mix(src[next*pitch+a], src[next*pitch+b], half);
            assert(dst[y*out_pitch+x] == mix(top,bottom,half));
        }
        for (unsigned x=1280; x<out_pitch; ++x) assert(dst[y*out_pitch+x] == 0x7d);
    }
    free(src);
    free(dst);
}
static unsigned filter(const unsigned char *p, unsigned step, unsigned ratio)
{
    if (ratio == 3) return ((p[0] + p[2*step]) / 2 + p[step] + 1) / 2;
    return ((p[0] + p[step]) / 2 + (p[2*step] + p[3*step] + 1) / 2 + 1) / 2;
}

static void test360(unsigned ratio, unsigned uv)
{
    unsigned width = 640*ratio, pitch = width+32, rows = uv ? 180 : 360, step = uv+1;
    unsigned char *src = malloc(rows*ratio*pitch), *dst = malloc(rows*672);
    assert(src && dst);
    for (unsigned i=0; i<rows*ratio*pitch; ++i) src[i] = rand() & 255;
    memset(dst, 0x7d, rows*672);
    nx_nv12_360_plane(dst, 672, src, pitch, width, uv);
    for (unsigned y=0; y<rows; ++y)
    {
        for (unsigned x=0; x<640; ++x)
        {
            unsigned char samples[4];
            unsigned offset = y*ratio*pitch + (x/step)*step*ratio + x%step;
            for (unsigned k=0; k<ratio; ++k)
                samples[k] = filter(src + offset + k*pitch, step, ratio);
            assert(dst[y*672+x] == filter(samples, 1, ratio));
        }
        for (unsigned x=640; x<672; ++x) assert(dst[y*672+x] == 0x7d);
    }
    free(src);
    free(dst);
}
int main(void)
{
    test(1920,0); test(1920,1); test(2560,0); test(2560,1);
    test360(3,0); test360(3,1); test360(4,0); test360(4,1);
    puts("360p and 720p NV12 reduction: both ratios, chroma order and padding passed");
}
