/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include <arm_neon.h>

/* The 720p display uses exactly 2:1 or 3:2 reduction for the game movies.
 * Filter in NV12 without an intermediate 4:2:0 allocation. U and V are
 * interleaved pairs: deinterleave pairs as 16-bit lanes, average as bytes. */
static inline uint8x16_t nx_near(uint8x16_t a, uint8x16_t b)
{
    return vrhaddq_u8(a, vhaddq_u8(a, b));
}

static inline uint8x16_t nx_half_row(const uint8_t *p, int uv)
{
    if (uv)
    {
        uint16x8x2_t v = vld2q_u16((const uint16_t *)p);
        return vrhaddq_u8(vreinterpretq_u8_u16(v.val[0]), vreinterpretq_u8_u16(v.val[1]));
    }
    uint8x16x2_t v = vld2q_u8(p);
    return vrhaddq_u8(v.val[0], v.val[1]);
}

static inline uint8x16x2_t nx_three_row(const uint8_t *p, int uv)
{
    uint8x16x2_t result;
    if (uv)
    {
        uint16x8x3_t v = vld3q_u16((const uint16_t *)p);
        uint8x16_t middle = vreinterpretq_u8_u16(v.val[1]);
        uint16x8_t a = vreinterpretq_u16_u8(nx_near(vreinterpretq_u8_u16(v.val[0]), middle));
        uint16x8_t b = vreinterpretq_u16_u8(nx_near(vreinterpretq_u8_u16(v.val[2]), middle));
        result.val[0] = vreinterpretq_u8_u16(vzip1q_u16(a, b));
        result.val[1] = vreinterpretq_u8_u16(vzip2q_u16(a, b));
    }
    else
    {
        uint8x16x3_t v = vld3q_u8(p);
        uint8x16_t a = nx_near(v.val[0], v.val[1]), b = nx_near(v.val[2], v.val[1]);
        result.val[0] = vzip1q_u8(a, b);
        result.val[1] = vzip2q_u8(a, b);
    }
    return result;
}

static void nx_nv12_720_plane(uint8_t *dst, unsigned pitch, const uint8_t *src,
                              unsigned src_pitch, unsigned width, int uv)
{
    unsigned rows = uv ? 360 : 720;
    if (width == 2560)
    {
        for (unsigned y = 0; y < rows; ++y)
        {
            for (unsigned x = 0; x < 1280; x += 16)
                vst1q_u8(dst + x, vrhaddq_u8(nx_half_row(src + 2*x, uv),
                                             nx_half_row(src + src_pitch + 2*x, uv)));
            src += 2 * src_pitch;
            dst += pitch;
        }
    }
    else
    {
        for (unsigned y = 0; y < rows; y += 2)
        {
            for (unsigned x = 0; x < 1280; x += 32)
            {
                const uint8_t *p = src + x*3/2;
                uint8x16x2_t a = nx_three_row(p, uv), b = nx_three_row(p + src_pitch, uv);
                uint8x16x2_t c = nx_three_row(p + 2*src_pitch, uv);
                for (unsigned k = 0; k < 2; ++k)
                {
                    vst1q_u8(dst + x + k*16, nx_near(a.val[k], b.val[k]));
                    vst1q_u8(dst + pitch + x + k*16, nx_near(c.val[k], b.val[k]));
                }
            }
            src += 3 * src_pitch;
            dst += 2 * pitch;
        }
    }
}

/* Reduce 1080p or 1440p to 360p without staging a full 720p image.
 * Use a 1:2:1 filter for triples and a box filter for groups of four. */
static inline uint8x16_t nx_filter3(uint8x16_t a, uint8x16_t b, uint8x16_t c)
{
    return vrhaddq_u8(vhaddq_u8(a, c), b);
}

static inline uint8x16_t nx_filter4(uint8x16_t a, uint8x16_t b, uint8x16_t c, uint8x16_t d)
{
    return vrhaddq_u8(vhaddq_u8(a, b), vrhaddq_u8(c, d));
}

static inline uint8x16_t nx_reduce_row(const uint8_t *p, int uv, unsigned ratio)
{
    if (ratio == 3)
    {
        if (uv)
        {
            uint16x8x3_t v = vld3q_u16((const uint16_t *)p);
            return nx_filter3(vreinterpretq_u8_u16(v.val[0]), vreinterpretq_u8_u16(v.val[1]),
                              vreinterpretq_u8_u16(v.val[2]));
        }
        uint8x16x3_t v = vld3q_u8(p);
        return nx_filter3(v.val[0], v.val[1], v.val[2]);
    }
    if (uv)
    {
        uint16x8x4_t v = vld4q_u16((const uint16_t *)p);
        return nx_filter4(vreinterpretq_u8_u16(v.val[0]), vreinterpretq_u8_u16(v.val[1]),
                          vreinterpretq_u8_u16(v.val[2]), vreinterpretq_u8_u16(v.val[3]));
    }
    uint8x16x4_t v = vld4q_u8(p);
    return nx_filter4(v.val[0], v.val[1], v.val[2], v.val[3]);
}

static void nx_nv12_360_plane(uint8_t *dst, unsigned pitch, const uint8_t *src,
                              unsigned src_pitch, unsigned width, int uv)
{
    unsigned ratio = width == 1920 ? 3 : 4;
    for (unsigned y = 0; y < (uv ? 180u : 360u); ++y)
    {
        for (unsigned x = 0; x < 640; x += 16)
        {
            const uint8_t *p = src + ratio*x;
            uint8x16_t a = nx_reduce_row(p, uv, ratio);
            uint8x16_t b = nx_reduce_row(p + src_pitch, uv, ratio);
            uint8x16_t c = nx_reduce_row(p + 2*src_pitch, uv, ratio);
            vst1q_u8(dst + x, ratio == 3 ? nx_filter3(a, b, c) :
                     nx_filter4(a, b, c, nx_reduce_row(p + 3*src_pitch, uv, ratio)));
        }
        if (y + 1 < (uv ? 180u : 360u)) src += ratio * src_pitch;
        dst += pitch;
    }
}
