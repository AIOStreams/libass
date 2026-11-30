/*
 * Copyright (C) 2022 libass contributors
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

#include "asm.S"

const edge_mask, align=4
    .dcb.b 16, 0xFF
    .dcb.b 16, 0x00
endconst

/*
 * void ass_add_bitmaps(uint8_t *dst, ptrdiff_t dst_stride,
 *                      const uint8_t *src, ptrdiff_t src_stride,
 *                      size_t width, size_t height);
 */

function add_bitmaps_neon, export=1
    neg x6, x4
    and x6, x6, 15
    movrel x7, edge_mask
    add x7, x7, x6
    ld1 {v0.16b}, [x7]
    add x6, x6, x4
    sub x6, x6, 16
    sub x1, x1, x6
    sub x3, x3, x6
0:
    subs x6, x4, 16
    b.ls 2f
1:
    ld1 {v1.16b}, [x0]
    ld1 {v2.16b}, [x2], 16
    uqadd v1.16b, v1.16b, v2.16b
    st1 {v1.16b}, [x0], 16
    subs x6, x6, 16
    b.hi 1b
2:
    ld1 {v1.16b}, [x0]
    ld1 {v2.16b}, [x2]
    and v2.16b, v2.16b, v0.16b
    uqadd v1.16b, v1.16b, v2.16b
    st1 {v1.16b}, [x0]
    subs x5, x5, 1
    add x0, x0, x1
    add x2, x2, x3
    b.ne 0b
    ret
endfunc

/*
 * void ass_imul_bitmaps(uint8_t *dst, ptrdiff_t dst_stride,
 *                       const uint8_t *src, ptrdiff_t src_stride,
 *                       size_t width, size_t height);
 */

function imul_bitmaps_neon, export=1
    neg x6, x4
    and x6, x6, 15
    movrel x7, edge_mask
    add x7, x7, x6
    ld1 {v0.16b}, [x7]
    add x6, x6, x4
    sub x6, x6, 16
    sub x1, x1, x6
    sub x3, x3, x6
0:
    subs x6, x4, 16
    b.ls 2f
1:
    ld1 {v1.16b}, [x0]
    ld1 {v2.16b}, [x2], 16
    movi v3.8h, 255
    movi v4.8h, 255
    not v2.16b, v2.16b
    umlal v3.8h, v1.8b, v2.8b
    umlal2 v4.8h, v1.16b, v2.16b
    uzp2 v1.16b, v3.16b, v4.16b
    st1 {v1.16b}, [x0], 16
    subs x6, x6, 16
    b.hi 1b
2:
    ld1 {v1.16b}, [x0]
    ld1 {v2.16b}, [x2]
    and v2.16b, v2.16b, v0.16b
    movi v3.8h, 255
    movi v4.8h, 255
    not v2.16b, v2.16b
    umlal v3.8h, v1.8b, v2.8b
    umlal2 v4.8h, v1.16b, v2.16b
    uzp2 v1.16b, v3.16b, v4.16b
    st1 {v1.16b}, [x0]
    subs x5, x5, 1
    add x0, x0, x1
    add x2, x2, x3
    b.ne 0b
    ret
endfunc

/*
 * void ass_mul_bitmaps(uint8_t *dst, ptrdiff_t dst_stride,
 *                      const uint8_t *src1, ptrdiff_t src1_stride,
 *                      const uint8_t *src2, ptrdiff_t src2_stride,
 *                      size_t width, size_t height);
 */

function mul_bitmaps_neon, export=1
    neg x8, x6
    and x8, x8, 15
    movrel x9, edge_mask
    add x9, x9, x8
    ld1 {v0.16b}, [x9]
    add x8, x8, x6
    sub x8, x8, 16
    sub x1, x1, x8
    sub x3, x3, x8
    sub x5, x5, x8
0:
    subs x8, x6, 16
    b.ls 2f
1:
    ld1 {v1.16b}, [x2], 16
    ld1 {v2.16b}, [x4], 16
    movi v3.8h, 255
    movi v4.8h, 255
    umlal v3.8h, v1.8b, v2.8b
    umlal2 v4.8h, v1.16b, v2.16b
    uzp2 v1.16b, v3.16b, v4.16b
    st1 {v1.16b}, [x0], 16
    subs x8, x8, 16
    b.hi 1b
2:
    ld1 {v1.16b}, [x2]
    ld1 {v2.16b}, [x4]
    movi v3.8h, 255
    movi v4.8h, 255
    umlal v3.8h, v1.8b, v2.8b
    umlal2 v4.8h, v1.16b, v2.16b
    uzp2 v1.16b, v3.16b, v4.16b
    and v1.16b, v1.16b, v0.16b
    st1 {v1.16b}, [x0]
    subs x7, x7, 1
    add x0, x0, x1
    add x2, x2, x3
    add x4, x4, x5
    b.ne 0b
    ret
endfunc

/*
 * void ass_fix_outline(uint8_t *buf_o, ptrdiff_t stride_o,
 *                      const uint8_t *buf_g, ptrdiff_t stride_g,
 *                      size_t width, size_t height);
 */

function fix_outline_neon, export=1
    neg x6, x4
    and x6, x6, 15
    movrel x7, edge_mask
    add x7, x7, x6
    ld1 {v0.16b}, [x7]
    add x6, x6, x4
    sub x6, x6, 16
    sub x1, x1, x6
    sub x3, x3, x6
0:
    subs x6, x4, 16
    b.ls 2f
1:
    ld1 {v1.16b}, [x0]
    ld1 {v2.16b}, [x2], 16
    cmhi v3.16b, v1.16b, v2.16b
    ushr v2.16b, v2.16b, 1
    sub v1.16b, v1.16b, v2.16b
    and v1.16b, v1.16b, v3.16b
    st1 {v1.16b}, [x0], 16
    subs x6, x6, 16
    b.hi 1b
2:
    ld1 {v1.16b}, [x0]
    ld1 {v2.16b}, [x2]
    and v2.16b, v2.16b, v0.16b
    cmhi v3.16b, v1.16b, v2.16b
    ushr v2.16b, v2.16b, 1
    sub v1.16b, v1.16b, v2.16b
    and v1.16b, v1.16b, v3.16b
    st1 {v1.16b}, [x0]
    subs x5, x5, 1
    add x0, x0, x1
    add x2, x2, x3
    b.ne 0b
    ret
endfunc

/*
 * void ass_shift_horz(uint8_t *buf, ptrdiff_t stride,
 *                     size_t width, size_t height, int shift);
 */

function shift_horz_neon, export=1
    dup v6.16b, w4
    sub x5, x2, 1
    and x6, x5, 15
    and x5, x5, ~15
    movrel x7, edge_mask
    add x7, x7, 16
    sub x7, x7, x6
    ld1 {v7.16b}, [x7]
0:
    movi v4.16b, 0
    mov x8, x0
    add x9, x0, x5
    cmp x8, x9
    b.eq 2f
1:
    ld1 {v0.16b}, [x8]
    umull v1.8h, v0.8b, v6.8b
    umull2 v2.8h, v0.16b, v6.16b
    shrn v1.8b, v1.8h, 6
    shrn2 v1.16b, v2.8h, 6
    ext v3.16b, v4.16b, v1.16b, 15
    sub v0.16b, v0.16b, v1.16b
    add v0.16b, v0.16b, v3.16b
    st1 {v0.16b}, [x8], 16
    mov v4.16b, v1.16b
    cmp x8, x9
    b.lo 1b
2:
    ld1 {v0.16b}, [x8]
    umull v1.8h, v0.8b, v6.8b
    umull2 v2.8h, v0.16b, v6.16b
    shrn v1.8b, v1.8h, 6
    shrn2 v1.16b, v2.8h, 6
    and v1.16b, v1.16b, v7.16b
    ext v3.16b, v4.16b, v1.16b, 15
    sub v0.16b, v0.16b, v1.16b
    add v0.16b, v0.16b, v3.16b
    st1 {v0.16b}, [x8]
    subs x3, x3, 1
    add x0, x0, x1
    b.ne 0b
    ret
endfunc

/*
 * void ass_shift_vert(uint8_t *buf, ptrdiff_t stride,
 *                     size_t width, size_t height, int shift);
 */

function shift_vert_neon, export=1
    dup v6.16b, w4
    neg x6, x2
    and x6, x6, 15
    movrel x7, edge_mask
    add x7, x7, x6
    ld1 {v7.16b}, [x7]
    sub x3, x3, 1
    mul x8, x1, x3
    add x0, x0, x8
    mov x9, 0
0:
    movi v5.16b, 255
    add x10, x9, 16
    cmp x10, x2
    b.ls 1f
    mov v5.16b, v7.16b
1:
    add x10, x0, x9
    ld1 {v0.16b}, [x10]
    movi v1.16b, 0
    cbz x3, 3f
    mov x11, x3
2:
    sub x12, x10, x1
    ld1 {v2.16b}, [x12]
    umull v3.8h, v2.8b, v6.8b
    umull2 v4.8h, v2.16b, v6.16b
    shrn v3.8b, v3.8h, 6
    shrn2 v3.16b, v4.8h, 6
    and v3.16b, v3.16b, v5.16b
    sub v0.16b, v0.16b, v1.16b
    add v0.16b, v0.16b, v3.16b
    st1 {v0.16b}, [x10]
    mov v0.16b, v2.16b
    mov v1.16b, v3.16b
    mov x10, x12
    subs x11, x11, 1
    b.ne 2b
3:
    sub v0.16b, v0.16b, v1.16b
    st1 {v0.16b}, [x10]
    add x9, x9, 16
    cmp x9, x2
    b.lo 0b
    ret
endfunc
