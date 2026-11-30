/*
 * Copyright (C) 2026 libass contributors
 *
 * This file is part of libass.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * NEON kernels for 32-bit ARM: alignment 16, blur stripes of 8. Each must give
 * exactly what its C version in ../c gives.
 */

#include "config.h"
#include "ass_compat.h"

#include <arm_neon.h>
#include <stddef.h>
#include <stdint.h>

#include "ass_utils.h"
#include "ass_bitmap_engine.h"
#include "ass_rasterizer.h"

#define ALIGNMENT 16
#define ALWAYS_INLINE static inline __attribute__((always_inline))


/*
 * Blending
 */

void ass_add_bitmaps_neon(uint8_t *restrict dst, ptrdiff_t dst_stride,
                          const uint8_t *restrict src, ptrdiff_t src_stride,
                          size_t width, size_t height)
{
    size_t w16 = width & ~(size_t) 15;
    for (uint8_t *end = dst + dst_stride * height; dst < end; dst += dst_stride, src += src_stride) {
        size_t x = 0;
        for (; x < w16; x += 16)
            vst1q_u8(dst + x, vqaddq_u8(vld1q_u8(dst + x), vld1q_u8(src + x)));
        for (; x < width; x++) {
            unsigned out = dst[x] + src[x];
            dst[x] = FFMIN(out, 255);
        }
    }
}

// (a * b + 255) >> 8
ALWAYS_INLINE uint8x16_t mul_round(uint8x16_t a, uint8x16_t b)
{
    const uint16x8_t c255 = vdupq_n_u16(255);
    uint16x8_t lo = vmlal_u8(c255, vget_low_u8(a), vget_low_u8(b));
    uint16x8_t hi = vmlal_u8(c255, vget_high_u8(a), vget_high_u8(b));
    return vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8));
}

void ass_imul_bitmaps_neon(uint8_t *restrict dst, ptrdiff_t dst_stride,
                           const uint8_t *restrict src, ptrdiff_t src_stride,
                           size_t width, size_t height)
{
    size_t w16 = width & ~(size_t) 15;
    for (uint8_t *end = dst + dst_stride * height; dst < end; dst += dst_stride, src += src_stride) {
        size_t x = 0;
        for (; x < w16; x += 16)
            vst1q_u8(dst + x, mul_round(vld1q_u8(dst + x), vmvnq_u8(vld1q_u8(src + x))));
        for (; x < width; x++)
            dst[x] = (dst[x] * (255 - src[x]) + 255) >> 8;
    }
}

void ass_mul_bitmaps_neon(uint8_t *restrict dst, ptrdiff_t dst_stride,
                          const uint8_t *restrict src1, ptrdiff_t src1_stride,
                          const uint8_t *restrict src2, ptrdiff_t src2_stride,
                          size_t width, size_t height)
{
    size_t w16 = width & ~(size_t) 15;
    uint8_t *end = dst + dst_stride * height;
    for (; dst < end; dst += dst_stride, src1 += src1_stride, src2 += src2_stride) {
        size_t x = 0;
        for (; x < w16; x += 16)
            vst1q_u8(dst + x, mul_round(vld1q_u8(src1 + x), vld1q_u8(src2 + x)));
        for (; x < width; x++)
            dst[x] = (src1[x] * src2[x] + 255) >> 8;
    }
}


/*
 * Outlines and shadows
 */

void ass_fix_outline_neon(uint8_t *restrict dst, ptrdiff_t dst_stride,
                          const uint8_t *restrict src, ptrdiff_t src_stride,
                          size_t width, size_t height)
{
    size_t w16 = width & ~(size_t) 15;
    for (uint8_t *end = dst + dst_stride * height; dst < end; dst += dst_stride, src += src_stride) {
        size_t x = 0;
        for (; x < w16; x += 16) {
            uint8x16_t o = vld1q_u8(dst + x), g = vld1q_u8(src + x);
            uint8x16_t res = vsubq_u8(o, vshrq_n_u8(g, 1));
            vst1q_u8(dst + x, vandq_u8(res, vcgtq_u8(o, g)));
        }
        for (; x < width; x++)
            dst[x] = dst[x] > src[x] ? dst[x] - src[x] / 2 : 0;
    }
}

// val * shift >> 6 for every byte
ALWAYS_INLINE uint8x16_t shift_part(uint8x16_t val, uint8x8_t shift)
{
    uint16x8_t lo = vmull_u8(vget_low_u8(val), shift);
    uint16x8_t hi = vmull_u8(vget_high_u8(val), shift);
    return vcombine_u8(vshrn_n_u16(lo, 6), vshrn_n_u16(hi, 6));
}

// The first n bytes set, n in [0, 16].
ALWAYS_INLINE uint8x16_t first_bytes(size_t n)
{
    static const uint8_t index[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
    return vcltq_u8(vld1q_u8(index), vdupq_n_u8(n));
}

// Whole aligned blocks; what would change past the width is masked out.
void ass_shift_horz_neon(uint8_t *buf, ptrdiff_t stride,
                         size_t width, size_t height, int shift)
{
    ASSUME(!((uintptr_t) buf % ALIGNMENT) && !(stride % ALIGNMENT));
    ASSUME(width > 0 && height > 0);

    uint8x8_t mul = vdup_n_u8(shift);
    // the last pixel of a row moves nothing to the right
    size_t last = (width - 1) & ~(size_t) 15;
    uint8x16_t edge = first_bytes((width - 1) % 16);
    for (uint8_t *end = buf + stride * height; buf < end; buf += stride) {
        uint8x16_t prev = vdupq_n_u8(0);
        for (size_t x = 0; x <= last; x += 16) {
            uint8x16_t src = vld1q_u8(buf + x);
            uint8x16_t part = shift_part(src, mul);
            if (x == last)
                part = vandq_u8(part, edge);
            uint8x16_t gain = vextq_u8(prev, part, 15);
            vst1q_u8(buf + x, vaddq_u8(vsubq_u8(src, part), gain));
            prev = part;
        }
    }
}

void ass_shift_vert_neon(uint8_t *buf, ptrdiff_t stride,
                         size_t width, size_t height, int shift)
{
    ASSUME(!((uintptr_t) buf % ALIGNMENT) && !(stride % ALIGNMENT));
    ASSUME(width > 0 && height > 0);

    uint8x8_t mul = vdup_n_u8(shift);
    uint8x16_t edge = first_bytes((width - 1) % 16 + 1);
    // bottom up, as each row gains what the row above loses
    for (size_t x = 0; x < width; x += 16) {
        uint8x16_t mask = width - x < 16 ? edge : vdupq_n_u8(255);
        uint8_t *ptr = buf + x + stride * (height - 1);
        uint8x16_t cur = vld1q_u8(ptr);
        uint8x16_t cur_part = vdupq_n_u8(0);
        for (size_t y = 1; y < height; y++) {
            uint8x16_t prev = vld1q_u8(ptr - stride);
            uint8x16_t prev_part = vandq_u8(shift_part(prev, mul), mask);
            vst1q_u8(ptr, vaddq_u8(vsubq_u8(cur, cur_part), prev_part));
            cur = prev;
            cur_part = prev_part;
            ptr -= stride;
        }
        vst1q_u8(ptr, vsubq_u8(cur, cur_part));
    }
}


/*
 * Box blur
 */

// src[x - 1] + 2 * src[x] + src[x + 1] for 8 pixels
ALWAYS_INLINE uint16x8_t be_horz(const uint8_t *src)
{
    uint16x8_t sides = vaddl_u8(vld1_u8(src - 1), vld1_u8(src + 1));
    return vaddq_u16(sides, vshll_n_u8(vld1_u8(src), 1));
}

static inline uint16_t be_horz_at(const uint8_t *src, size_t x, size_t width)
{
    if (!x)
        return 2 * src[0] + src[1];
    if (x == width - 1)
        return src[x - 1] + 2 * src[x];
    return src[x - 1] + 2 * src[x] + src[x + 1];
}

void ass_be_blur_neon(uint8_t *restrict buf, ptrdiff_t stride,
                      size_t width, size_t height, uint16_t *restrict tmp)
{
    ASSUME(!((uintptr_t) buf % ALIGNMENT) && !(stride % ALIGNMENT));
    ASSUME(!((uintptr_t) tmp % ALIGNMENT));
    ASSUME(width > 1 && height > 1);

    uint16_t *col_pix_buf = tmp;
    uint16_t *col_sum_buf = tmp + stride;
    // columns 1 to inner_end - 1 have both neighbours in blocks of 8
    size_t inner_end = 1 + ((width - 2) & ~(size_t) 7);

    size_t x = 1;
    for (; x < inner_end; x += 8) {
        uint16x8_t pix = be_horz(buf + x);
        vst1q_u16(col_pix_buf + x, pix);
        vst1q_u16(col_sum_buf + x, pix);
    }
    col_pix_buf[0] = col_sum_buf[0] = be_horz_at(buf, 0, width);
    for (; x < width; x++)
        col_pix_buf[x] = col_sum_buf[x] = be_horz_at(buf, x, width);

    for (size_t y = 1; y < height; y++) {
        uint8_t *dst = buf;
        buf += stride;

        for (x = 1; x < inner_end; x += 8) {
            uint16x8_t pix = be_horz(buf + x);
            uint16x8_t col_sum = vaddq_u16(vld1q_u16(col_pix_buf + x), pix);
            uint16x8_t out = vaddq_u16(vld1q_u16(col_sum_buf + x), col_sum);
            vst1q_u16(col_pix_buf + x, pix);
            vst1q_u16(col_sum_buf + x, col_sum);
            vst1_u8(dst + x, vshrn_n_u16(out, 4));
        }
        for (size_t i = 0; i < width; i = (i ? i + 1 : inner_end)) {
            uint16_t pix = be_horz_at(buf, i, width);
            uint16_t col_sum = col_pix_buf[i] + pix;
            col_pix_buf[i] = pix;
            dst[i] = (uint16_t) (col_sum_buf[i] + col_sum) >> 4;
            col_sum_buf[i] = col_sum;
        }
    }

    for (x = 0; x + 8 <= width; x += 8) {
        uint16x8_t sum = vaddq_u16(vld1q_u16(col_sum_buf + x), vld1q_u16(col_pix_buf + x));
        vst1_u8(buf + x, vshrn_n_u16(sum, 4));
    }
    for (; x < width; x++)
        buf[x] = (uint16_t) (col_sum_buf[x] + col_pix_buf[x]) >> 4;
}


/*
 * Gaussian blur
 *
 * Images are vertical stripes of 8 int16_t, as in ../c/blur_template.h.
 */

#define STRIPE 8

static const int16_t zero_line[STRIPE];

ALWAYS_INLINE int16x8_t load_line(const int16_t *ptr, size_t offs, size_t size)
{
    return vld1q_s16(offs < size ? ptr + offs : zero_line);
}

void ass_stripe_unpack16_neon(int16_t *restrict dst, const uint8_t *restrict src,
                              ptrdiff_t src_stride, size_t width, size_t height)
{
    const uint16x8_t one = vdupq_n_u16(1);
    for (size_t y = 0; y < height; y++) {
        int16_t *ptr = dst;
        for (size_t x = 0; x < width; x += STRIPE) {
            // (((v << 7) | (v >> 1)) + 1) >> 1 maps 0..255 to 0..0x4000
            uint16x8_t v = vmovl_u8(vld1_u8(src + x));
            v = vorrq_u16(vshlq_n_u16(v, 7), vshrq_n_u16(v, 1));
            vst1q_s16(ptr, vreinterpretq_s16_u16(vshrq_n_u16(vaddq_u16(v, one), 1)));
            ptr += STRIPE * height;
        }
        dst += STRIPE;
        src += src_stride;
    }
}

void ass_stripe_pack16_neon(uint8_t *restrict dst, ptrdiff_t dst_stride,
                            const int16_t *restrict src, size_t width, size_t height)
{
    static const int16_t dither[2][STRIPE] = {
        {  8, 40,  8, 40,  8, 40,  8, 40 },
        { 56, 24, 56, 24, 56, 24, 56, 24 },
    };
    const int16x8_t dither_even = vld1q_s16(dither[0]);
    const int16x8_t dither_odd  = vld1q_s16(dither[1]);
    for (size_t x = 0; x < width; x += STRIPE) {
        uint8_t *ptr = dst;
        for (size_t y = 0; y < height; y++) {
            int16x8_t v = vld1q_s16(src);
            v = vaddq_s16(vsubq_s16(v, vshrq_n_s16(v, 8)), y & 1 ? dither_odd : dither_even);
            vst1_u8(ptr, vmovn_u16(vshrq_n_u16(vreinterpretq_u16_s16(v), 6)));
            ptr += dst_stride;
            src += STRIPE;
        }
        dst += STRIPE;
    }
    size_t left = dst_stride - ((width + STRIPE - 1) & ~(size_t) (STRIPE - 1));
    for (size_t y = 0; y < height; y++) {
        for (size_t x = 0; x < left; x++)
            dst[x] = 0;
        dst += dst_stride;
    }
}

// shrink_func() of ../c/c_blur.c on 4 lanes widened to int32
ALWAYS_INLINE int32x4_t shrink4(int16x4_t p1p, int16x4_t p1n, int16x4_t z0p,
                                int16x4_t z0n, int16x4_t n1p, int16x4_t n1n)
{
    int32x4_t z0 = vaddl_s16(z0p, z0n);
    int32x4_t r = vshrq_n_s32(vaddq_s32(vaddl_s16(p1p, p1n), vaddl_s16(n1p, n1n)), 1);
    r = vshrq_n_s32(vaddq_s32(r, z0), 1);
    r = vshrq_n_s32(vaddq_s32(r, vaddl_s16(p1n, n1p)), 1);
    return vshrq_n_s32(vaddq_s32(vaddq_s32(r, z0), vdupq_n_s32(2)), 2);
}

ALWAYS_INLINE int16x8_t shrink8(int16x8_t p1p, int16x8_t p1n, int16x8_t z0p,
                                int16x8_t z0n, int16x8_t n1p, int16x8_t n1n)
{
    int32x4_t lo = shrink4(vget_low_s16(p1p), vget_low_s16(p1n), vget_low_s16(z0p),
                           vget_low_s16(z0n), vget_low_s16(n1p), vget_low_s16(n1n));
    int32x4_t hi = shrink4(vget_high_s16(p1p), vget_high_s16(p1n), vget_high_s16(z0p),
                           vget_high_s16(z0n), vget_high_s16(n1p), vget_high_s16(n1n));
    return vcombine_s16(vmovn_s32(lo), vmovn_s32(hi));
}

// expand_func() of ../c/c_blur.c, in its wrapping uint16_t arithmetic
ALWAYS_INLINE void expand8(int16x8_t p1, int16x8_t z0, int16x8_t n1,
                           int16x8_t *rp, int16x8_t *rn)
{
    uint16x8_t up = vreinterpretq_u16_s16(p1), uz = vreinterpretq_u16_s16(z0);
    uint16x8_t un = vreinterpretq_u16_s16(n1), one = vdupq_n_u16(1);
    uint16x8_t r = vshrq_n_u16(vaddq_u16(vshrq_n_u16(vaddq_u16(up, un), 1), uz), 1);
    uint16x8_t p = vshrq_n_u16(vaddq_u16(vaddq_u16(vshrq_n_u16(vaddq_u16(r, up), 1), uz), one), 1);
    uint16x8_t n = vshrq_n_u16(vaddq_u16(vaddq_u16(vshrq_n_u16(vaddq_u16(r, un), 1), uz), one), 1);
    *rp = vreinterpretq_s16_u16(p);
    *rn = vreinterpretq_s16_u16(n);
}

void ass_shrink_vert16_neon(int16_t *restrict dst, const int16_t *restrict src,
                            size_t src_width, size_t src_height)
{
    size_t dst_height = (src_height + 5) >> 1;
    size_t step = STRIPE * src_height;
    for (size_t x = 0; x < src_width; x += STRIPE) {
        size_t offs = 0;
        for (size_t y = 0; y < dst_height; y++) {
            vst1q_s16(dst, shrink8(load_line(src, offs - 4 * STRIPE, step),
                                   load_line(src, offs - 3 * STRIPE, step),
                                   load_line(src, offs - 2 * STRIPE, step),
                                   load_line(src, offs - 1 * STRIPE, step),
                                   load_line(src, offs - 0 * STRIPE, step),
                                   load_line(src, offs + 1 * STRIPE, step)));
            dst  += STRIPE;
            offs += 2 * STRIPE;
        }
        src += step;
    }
}

void ass_expand_vert16_neon(int16_t *restrict dst, const int16_t *restrict src,
                            size_t src_width, size_t src_height)
{
    size_t dst_height = 2 * src_height + 4;
    size_t step = STRIPE * src_height;
    for (size_t x = 0; x < src_width; x += STRIPE) {
        size_t offs = 0;
        for (size_t y = 0; y < dst_height; y += 2) {
            int16x8_t rp, rn;
            expand8(load_line(src, offs - 2 * STRIPE, step),
                    load_line(src, offs - 1 * STRIPE, step),
                    load_line(src, offs - 0 * STRIPE, step), &rp, &rn);
            vst1q_s16(dst, rp);
            vst1q_s16(dst + STRIPE, rn);
            dst  += 2 * STRIPE;
            offs += 1 * STRIPE;
        }
        src += step;
    }
}

// Lanes 8 - k to 15 - k of lo:hi; with lo and hi the pixels -8..-1 and 0..7 of
// a row, the pixels -k..7 - k. k must be a constant.
ALWAYS_INLINE int16x8_t window(int16x8_t lo, int16x8_t hi, int k)
{
    switch (k) {
    case 0:  return hi;
    case 1:  return vextq_s16(lo, hi, 7);
    case 2:  return vextq_s16(lo, hi, 6);
    case 3:  return vextq_s16(lo, hi, 5);
    case 4:  return vextq_s16(lo, hi, 4);
    case 5:  return vextq_s16(lo, hi, 3);
    case 6:  return vextq_s16(lo, hi, 2);
    case 7:  return vextq_s16(lo, hi, 1);
    default: return lo;
    }
}

void ass_shrink_horz16_neon(int16_t *restrict dst, const int16_t *restrict src,
                            size_t src_width, size_t src_height)
{
    size_t dst_width = (src_width + 5) >> 1;
    size_t size = ((src_width + STRIPE - 1) & ~(size_t) (STRIPE - 1)) * src_height;
    size_t step = STRIPE * src_height;

    size_t offs = 0;
    for (size_t x = 0; x < dst_width; x += STRIPE) {
        for (size_t y = 0; y < src_height; y++) {
            int16x8_t prev = load_line(src, offs - 1 * step, size);
            int16x8_t cur  = load_line(src, offs + 0 * step, size);
            int16x8_t next = load_line(src, offs + 1 * step, size);

            // output k takes pixels 2k - 4 to 2k + 1: the even and the odd
            // pixels from -4 on, shifted by one and two
            int16x8x2_t from_m4 = vuzpq_s16(window(prev, cur, 4), window(cur, next, 4));
            int16x8x2_t from_8 = vuzpq_s16(next, next);
            int16x8_t even_12 = vextq_s16(from_8.val[0], from_8.val[0], 2);
            int16x8_t odd_13  = vextq_s16(from_8.val[1], from_8.val[1], 2);
            vst1q_s16(dst, shrink8(from_m4.val[0], from_m4.val[1],
                                   vextq_s16(from_m4.val[0], even_12, 1),
                                   vextq_s16(from_m4.val[1], odd_13, 1),
                                   vextq_s16(from_m4.val[0], even_12, 2),
                                   vextq_s16(from_m4.val[1], odd_13, 2)));
            dst  += STRIPE;
            offs += STRIPE;
        }
        offs += step;
    }
}

// Outputs 0..7 of a stripe from pixels -8..7 of the source row
ALWAYS_INLINE void expand_horz8(int16_t *out0, int16_t *out1, int16x8_t prev, int16x8_t cur)
{
    int16x8_t rp, rn;
    expand8(window(prev, cur, 2), window(prev, cur, 1), cur, &rp, &rn);
    int16x8x2_t out = vzipq_s16(rp, rn);
    vst1q_s16(out0, out.val[0]);
    if (out1)
        vst1q_s16(out1, out.val[1]);
}

void ass_expand_horz16_neon(int16_t *restrict dst, const int16_t *restrict src,
                            size_t src_width, size_t src_height)
{
    size_t dst_width = 2 * src_width + 4;
    size_t size = ((src_width + STRIPE - 1) & ~(size_t) (STRIPE - 1)) * src_height;
    size_t step = STRIPE * src_height;

    size_t offs = 0;
    for (size_t x = STRIPE; x < dst_width; x += 2 * STRIPE) {
        for (size_t y = 0; y < src_height; y++) {
            // the second half of the outputs goes to the next stripe
            expand_horz8(dst, dst + step, load_line(src, offs - 1 * step, size),
                         load_line(src, offs - 0 * step, size));
            dst  += STRIPE;
            offs += STRIPE;
        }
        dst += step;
    }
    if ((dst_width - 1) & STRIPE)
        return;

    for (size_t y = 0; y < src_height; y++) {
        expand_horz8(dst, NULL, load_line(src, offs - 1 * step, size),
                     load_line(src, offs - 0 * step, size));
        dst  += STRIPE;
        offs += STRIPE;
    }
}

// acc + (l1 - center) * param + (l2 - center) * param, the differences
// wrapping to int16_t as in the C version
ALWAYS_INLINE void blur_tap(int32x4_t acc[2], int16x8_t l1, int16x8_t l2,
                            int16x8_t center, int16_t param)
{
    int16x8_t d1 = vsubq_s16(l1, center), d2 = vsubq_s16(l2, center);
    acc[0] = vmlal_n_s16(vmlal_n_s16(acc[0], vget_low_s16(d1), param), vget_low_s16(d2), param);
    acc[1] = vmlal_n_s16(vmlal_n_s16(acc[1], vget_high_s16(d1), param), vget_high_s16(d2), param);
}

ALWAYS_INLINE int16x8_t blur_result(int16x8_t center, const int32x4_t acc[2])
{
    return vaddq_s16(center, vcombine_s16(vshrn_n_s32(acc[0], 16), vshrn_n_s32(acc[1], 16)));
}

ALWAYS_INLINE void blur_vert(int16_t *restrict dst, const int16_t *restrict src,
                             size_t src_width, size_t src_height,
                             const int16_t *restrict param, const int n)
{
    size_t dst_height = src_height + 2 * n;
    size_t step = STRIPE * src_height;
    for (size_t x = 0; x < src_width; x += STRIPE) {
        size_t offs = 0;
        for (size_t y = 0; y < dst_height; y++) {
            int32x4_t acc[2] = { vdupq_n_s32(0x8000), vdupq_n_s32(0x8000) };
            int16x8_t center = load_line(src, offs - n * STRIPE, step);
            for (int i = n; i > 0; i--)
                blur_tap(acc, load_line(src, offs - (n + i) * STRIPE, step),
                         load_line(src, offs - (n - i) * STRIPE, step), center, param[i - 1]);
            vst1q_s16(dst, blur_result(center, acc));
            dst  += STRIPE;
            offs += STRIPE;
        }
        src += step;
    }
}

// Pixels -k..7 - k from the rows a, b, c holding pixels -16..-9, -8..-1, 0..7
#define TAP(k) ((k) <= STRIPE ? window(b, c, (k)) : window(a, b, (k) - STRIPE))

// Unrolled, as vextq takes its lane as a literal.
#define TAP_PAIR(i) \
    if ((i) <= n) \
        blur_tap(acc, TAP(n + (i)), TAP(n - (i)), center, param[(i) - 1]);

ALWAYS_INLINE void blur_horz(int16_t *restrict dst, const int16_t *restrict src,
                             size_t src_width, size_t src_height,
                             const int16_t *restrict param, const int n)
{
    size_t dst_width = src_width + 2 * n;
    size_t size = ((src_width + STRIPE - 1) & ~(size_t) (STRIPE - 1)) * src_height;
    size_t step = STRIPE * src_height;

    size_t offs = 0;
    for (size_t x = 0; x < dst_width; x += STRIPE) {
        for (size_t y = 0; y < src_height; y++) {
            // taps reach pixel -2n
            int16x8_t a = 2 * n > STRIPE ? load_line(src, offs - 2 * step, size) : vdupq_n_s16(0);
            int16x8_t b = load_line(src, offs - 1 * step, size);
            int16x8_t c = load_line(src, offs - 0 * step, size);

            int32x4_t acc[2] = { vdupq_n_s32(0x8000), vdupq_n_s32(0x8000) };
            int16x8_t center = TAP(n);
            TAP_PAIR(8) TAP_PAIR(7) TAP_PAIR(6) TAP_PAIR(5)
            TAP_PAIR(4) TAP_PAIR(3) TAP_PAIR(2) TAP_PAIR(1)
            vst1q_s16(dst, blur_result(center, acc));
            dst  += STRIPE;
            offs += STRIPE;
        }
    }
}

#undef TAP_PAIR
#undef TAP

#define BLUR_FUNCTIONS(n) \
    void ass_blur ## n ## _horz16_neon(int16_t *restrict dst, const int16_t *restrict src, \
                                      size_t src_width, size_t src_height, \
                                      const int16_t *restrict param) \
    { \
        blur_horz(dst, src, src_width, src_height, param, n); \
    } \
    void ass_blur ## n ## _vert16_neon(int16_t *restrict dst, const int16_t *restrict src, \
                                      size_t src_width, size_t src_height, \
                                      const int16_t *restrict param) \
    { \
        blur_vert(dst, src, src_width, src_height, param, n); \
    }

BLUR_FUNCTIONS(4)
BLUR_FUNCTIONS(5)
BLUR_FUNCTIONS(6)
BLUR_FUNCTIONS(7)
BLUR_FUNCTIONS(8)

#undef BLUR_FUNCTIONS
#undef STRIPE


/*
 * Rasterizer
 *
 * As ../c/rasterizer_template.h, for tiles of 16 and 32 pixels; `order` is
 * log2 of the tile size and always a constant.
 */

#define FULL_VALUE(order) (1 << (14 - (order)))
#define RESCALE_AB(ab, scale, order) \
    (((ab) * (int64_t) (scale) + ((int64_t) 1 << (45 + (order)))) >> (46 + (order)))
#define RESCALE_C(c, scale, order) \
    (((int32_t) ((c) >> (7 + (order))) * (int64_t) (scale) + ((int64_t) 1 << 44)) >> 45)

ALWAYS_INLINE void fill_solid(uint8_t *buf, ptrdiff_t stride, int set, const int order)
{
    uint8x16_t value = vdupq_n_u8(set ? 255 : 0);
    for (int y = 0; y < 1 << order; y++) {
        for (int x = 0; x < 1 << order; x += 16)
            vst1q_u8(buf + x, value);
        buf += stride;
    }
}

ALWAYS_INLINE void merge(uint8_t *restrict buf, ptrdiff_t stride,
                         const uint8_t *restrict tile, const int order)
{
    for (int y = 0; y < 1 << order; y++) {
        for (int x = 0; x < 1 << order; x += 16)
            vst1q_u8(buf + x, vmaxq_u8(vld1q_u8(buf + x), vld1q_u8(tile + x)));
        buf += stride;
        tile += 1 << order;
    }
}

// a * x for the 8 pixels from x0
ALWAYS_INLINE int16x8_t times_x(int16_t a, int x0)
{
    static const int16_t index[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    return vmulq_n_s16(vaddq_s16(vld1q_s16(index), vdupq_n_s16(x0)), a);
}

ALWAYS_INLINE int16x8_t clamp(int16x8_t v, int16x8_t max)
{
    return vminq_s16(vmaxq_s16(v, vdupq_n_s16(0)), max);
}

// v >> (7 - order), spelled out as the shift has to be a literal
ALWAYS_INLINE int16x8_t shr_order(int16x8_t v, const int order)
{
    return order == 4 ? vshrq_n_s16(v, 3) : vshrq_n_s16(v, 2);
}

ALWAYS_INLINE void fill_halfplane(uint8_t *buf, ptrdiff_t stride,
                                  int32_t a, int32_t b, int64_t c, int32_t scale,
                                  const int order)
{
    int16_t aa = RESCALE_AB(a, scale, order), bb = RESCALE_AB(b, scale, order);
    int16_t cc = RESCALE_C(c, scale, order) + FULL_VALUE(order) / 2 - ((aa + bb) >> 1);

    int16_t abs_a = aa < 0 ? -aa : aa;
    int16_t abs_b = bb < 0 ? -bb : bb;
    int16_t delta = (FFMIN(abs_a, abs_b) + 2) >> 2;

    const int16x8_t full = vdupq_n_s16(FULL_VALUE(order));
    const int16x8_t c255 = vdupq_n_s16(255);
    for (int y = 0; y < 1 << order; y++) {
        for (int x = 0; x < 1 << order; x += 16) {
            int16x8_t res[2];
            for (int i = 0; i < 2; i++) {
                int16x8_t cx = vsubq_s16(vdupq_n_s16(cc), times_x(aa, x + 8 * i));
                int16x8_t c1 = clamp(vaddq_s16(cx, vdupq_n_s16(delta)), full);
                int16x8_t c2 = clamp(vsubq_s16(cx, vdupq_n_s16(delta)), full);
                res[i] = vminq_s16(shr_order(vaddq_s16(c1, c2), order), c255);
            }
            vst1q_u8(buf + x, vcombine_u8(vqmovun_s16(res[0]), vqmovun_s16(res[1])));
        }
        buf += stride;
        cc -= bb;
    }
}

// update_border_line() of the C version, the top or bottom line of a trapezoid
ALWAYS_INLINE void border_line(int16_t *res, int16_t abs_a, const int16_t *va,
                               int16_t b, int16_t abs_b, int16_t c, int up, int dn,
                               const int order)
{
    int16_t size = dn - up;
    int16_t w = FULL_VALUE(order) + (size << (8 - order)) - abs_a;
    w = FFMIN(w, FULL_VALUE(order)) << (2 * order - 5);

    int16_t dc_b = abs_b * (int32_t) size >> 6;
    int16_t dc = (FFMIN(abs_a, dc_b) + 2) >> 2;

    int16_t base = (int32_t) b * (int16_t) (up + dn) >> 7;
    int16_t offs1 = size - ((base + dc) * (int32_t) w >> 16);
    int16_t offs2 = size - ((base - dc) * (int32_t) w >> 16);

    const int16x8_t max = vdupq_n_s16(size << 1);
    const int16x4_t cv = vdup_n_s16(c);
    for (int x = 0; x < 1 << order; x += 8) {
        // (c - va[x]) * w >> 16, the difference not cut to int16_t
        int16x8_t vax = vld1q_s16(va + x);
        int32x4_t lo = vmulq_n_s32(vsubl_s16(cv, vget_low_s16(vax)), w);
        int32x4_t hi = vmulq_n_s32(vsubl_s16(cv, vget_high_s16(vax)), w);
        int16x8_t cw = vcombine_s16(vshrn_n_s32(lo, 16), vshrn_n_s32(hi, 16));
        int16x8_t c1 = clamp(vaddq_s16(cw, vdupq_n_s16(offs1)), max);
        int16x8_t c2 = clamp(vaddq_s16(cw, vdupq_n_s16(offs2)), max);
        vst1q_s16(res + x, vaddq_s16(vld1q_s16(res + x), vaddq_s16(c1, c2)));
    }
}

ALWAYS_INLINE void fill_generic(uint8_t *restrict buf, ptrdiff_t stride,
                                const struct segment *restrict line, size_t n_lines,
                                int winding, const int order)
{
    enum { TILE_MAX = 32 };
    _Alignas(16) int16_t res[TILE_MAX][TILE_MAX];
    int16_t delta[TILE_MAX + 2] = {0};
    for (int y = 0; y < 1 << order; y++)
        for (int x = 0; x < 1 << order; x += 8)
            vst1q_s16(res[y] + x, vdupq_n_s16(0));

    const int16x8_t full = vdupq_n_s16(FULL_VALUE(order));
    const struct segment *end = line + n_lines;
    for (; line != end; ++line) {
        int16_t up_delta = line->flags & SEGFLAG_DN ? 4 : 0;
        int16_t dn_delta = up_delta;
        if (!line->x_min && (line->flags & SEGFLAG_EXACT_LEFT))
            dn_delta ^= 4;
        if (line->flags & SEGFLAG_UL_DR) {
            int16_t tmp = up_delta;
            up_delta = dn_delta;
            dn_delta = tmp;
        }

        int up = line->y_min >> 6, dn = line->y_max >> 6;
        int16_t up_pos = line->y_min & 63;
        int16_t up_delta1 = up_delta * up_pos;
        int16_t dn_pos = line->y_max & 63;
        int16_t dn_delta1 = dn_delta * dn_pos;
        delta[up + 1] -= up_delta1;
        delta[up] -= (up_delta << 6) - up_delta1;
        delta[dn + 1] += dn_delta1;
        delta[dn] += (dn_delta << 6) - dn_delta1;
        if (line->y_min == line->y_max)
            continue;

        int16_t a = RESCALE_AB(line->a, line->scale, order);
        int16_t b = RESCALE_AB(line->b, line->scale, order);
        int16_t c = RESCALE_C(line->c, line->scale, order) - (a >> 1) - b * up;

        _Alignas(16) int16_t va[TILE_MAX];
        for (int x = 0; x < 1 << order; x += 8)
            vst1q_s16(va + x, times_x(a, x));
        int16_t abs_a = a < 0 ? -a : a;
        int16_t abs_b = b < 0 ? -b : b;
        int16_t dc = (FFMIN(abs_a, abs_b) + 2) >> 2;
        int16_t base = FULL_VALUE(order) / 2 - (b >> 1);
        int16_t dc1 = base + dc;
        int16_t dc2 = base - dc;

        if (up_pos) {
            if (dn == up) {
                border_line(res[up], abs_a, va, b, abs_b, c, up_pos, dn_pos, order);
                continue;
            }
            border_line(res[up], abs_a, va, b, abs_b, c, up_pos, 64, order);
            up++;
            c -= b;
        }
        for (int y = up; y < dn; y++) {
            for (int x = 0; x < 1 << order; x += 8) {
                int16x8_t cx = vsubq_s16(vdupq_n_s16(c), vld1q_s16(va + x));
                int16x8_t c1 = clamp(vaddq_s16(cx, vdupq_n_s16(dc1)), full);
                int16x8_t c2 = clamp(vaddq_s16(cx, vdupq_n_s16(dc2)), full);
                int16x8_t add = shr_order(vaddq_s16(c1, c2), order);
                vst1q_s16(res[y] + x, vaddq_s16(vld1q_s16(res[y] + x), add));
            }
            c -= b;
        }
        if (dn_pos)
            border_line(res[dn], abs_a, va, b, abs_b, c, 0, dn_pos, order);
    }

    int16_t cur = 256 * (int8_t) winding;
    const int16x8_t c255 = vdupq_n_s16(255);
    for (int y = 0; y < 1 << order; y++) {
        cur += delta[y];
        for (int x = 0; x < 1 << order; x += 16) {
            int16x8_t v0 = vaddq_s16(vld1q_s16(res[y] + x), vdupq_n_s16(cur));
            int16x8_t v1 = vaddq_s16(vld1q_s16(res[y] + x + 8), vdupq_n_s16(cur));
            // max(v, -v), -v wrapping as in the C version
            v0 = vminq_s16(vmaxq_s16(v0, vnegq_s16(v0)), c255);
            v1 = vminq_s16(vmaxq_s16(v1, vnegq_s16(v1)), c255);
            vst1q_u8(buf + x, vcombine_u8(vqmovun_s16(v0), vqmovun_s16(v1)));
        }
        buf += stride;
    }
}

#define RASTERIZER_FUNCTIONS(size, order) \
    void ass_fill_solid_tile ## size ## _neon(uint8_t *buf, ptrdiff_t stride, int set) \
    { \
        fill_solid(buf, stride, set, order); \
    } \
    void ass_fill_halfplane_tile ## size ## _neon(uint8_t *buf, ptrdiff_t stride, \
                                                 int32_t a, int32_t b, int64_t c, \
                                                 int32_t scale) \
    { \
        fill_halfplane(buf, stride, a, b, c, scale, order); \
    } \
    void ass_fill_generic_tile ## size ## _neon(uint8_t *restrict buf, ptrdiff_t stride, \
                                               const struct segment *restrict line, \
                                               size_t n_lines, int winding) \
    { \
        fill_generic(buf, stride, line, n_lines, winding, order); \
    } \
    void ass_merge_tile ## size ## _neon(uint8_t *restrict buf, ptrdiff_t stride, \
                                        const uint8_t *restrict tile) \
    { \
        merge(buf, stride, tile, order); \
    }

RASTERIZER_FUNCTIONS(16, 4)
RASTERIZER_FUNCTIONS(32, 5)
