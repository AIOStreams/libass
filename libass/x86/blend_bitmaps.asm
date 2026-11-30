;******************************************************************************
;* blend_bitmaps.asm: SSE2 and AVX2 bitmap blending
;******************************************************************************
;* Copyright (C) 2013 rcombs <rcombs@rcombs.me>
;*
;* This file is part of libass.
;*
;* Permission to use, copy, modify, and distribute this software for any
;* purpose with or without fee is hereby granted, provided that the above
;* copyright notice and this permission notice appear in all copies.
;*
;* THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
;* WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
;* MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
;* ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
;* WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
;* ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
;* OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
;******************************************************************************

%include "x86/utils.asm"

SECTION_RODATA 32

%if ARCH_X86_64 || !PIC
times 32 db 0xFF
edge_mask: times 32 db 0x00
words_255: times 16 dw 0xFF
%endif

SECTION .text

;------------------------------------------------------------------------------
; LOAD_EDGE_MASK 1:m_dst, 2:n, 3:tmp
; Set n last bytes of xmm/ymm register to zero and other bytes to 255
;------------------------------------------------------------------------------

%macro LOAD_EDGE_MASK 3
%if !PIC
    movu m%1, [edge_mask + %2 - mmsize]
%elif ARCH_X86_64
    lea %3, [rel edge_mask]
    movu m%1, [%3 + %2 - mmsize]
%elif mmsize <= STACK_ALIGNMENT
    %assign %%pad -(stack_offset + gprsize) & (mmsize - 1)
    pxor m%1, m%1
    mova [rsp - %%pad - mmsize], m%1
    pcmpeqb m%1, m%1
    mova [rsp - %%pad - 2 * mmsize], m%1
    movu m%1, [rsp + %2 - %%pad - 2 * mmsize]
%else
    mov %3, rsp
    and %3, -mmsize
    pxor m%1, m%1
    mova [%3 - mmsize], m%1
    pcmpeqb m%1, m%1
    mova [%3 - 2 * mmsize], m%1
    movu m%1, [%3 + %2 - 2 * mmsize]
%endif
%endmacro

;------------------------------------------------------------------------------
; ADD_BITMAPS
; void add_bitmaps(uint8_t *dst, ptrdiff_t dst_stride,
;                  const uint8_t *src, ptrdiff_t src_stride,
;                  size_t width, size_t height);
;------------------------------------------------------------------------------

%macro ADD_BITMAPS 0
%if ARCH_X86_64
cglobal add_bitmaps, 6,8,3
    DECLARE_REG_TMP 7
%else
cglobal add_bitmaps, 5,7,3
    DECLARE_REG_TMP 5
%endif
    lea r0, [r0 + r4]
    lea r2, [r2 + r4]
    neg r4
    mov r6, r4
    and r4, mmsize - 1
    LOAD_EDGE_MASK 2, r4, t0
%if !ARCH_X86_64
    mov r5, r5m
%endif
    imul r5, r3
    add r5, r2
    mov r4, r6
    jmp .loop_entry

.width_loop:
    paddusb m0, m1
    movu [r0 + r4 - mmsize], m0
.loop_entry:
    movu m0, [r0 + r4]
    movu m1, [r2 + r4]
    add r4, mmsize
    jnc .width_loop
    pand m1, m2
    paddusb m0, m1
    movu [r0 + r4 - mmsize], m0
    add r0, r1
    add r2, r3
    mov r4, r6
    cmp r2, r5
    jl .loop_entry
    RET
%endmacro

INIT_XMM sse2
ADD_BITMAPS
INIT_YMM avx2
ADD_BITMAPS

;------------------------------------------------------------------------------
; IMUL_BITMAPS
; void imul_bitmaps(uint8_t *dst, ptrdiff_t dst_stride,
;                   const uint8_t *src, ptrdiff_t src_stride,
;                   size_t width, size_t height);
;------------------------------------------------------------------------------

%macro IMUL_BITMAPS 0
%if ARCH_X86_64
cglobal imul_bitmaps, 6,8,8
    DECLARE_REG_TMP 7
%else
cglobal imul_bitmaps, 5,7,8
    DECLARE_REG_TMP 5
%endif
    lea r0, [r0 + r4]
    lea r2, [r2 + r4]
    neg r4
    mov r6, r4
    and r4, mmsize - 1
    LOAD_EDGE_MASK 4, r4, t0
%if ARCH_X86_64 || !PIC
    mova m5, [words_255]
%else
    mov t0d, 255 * 0x10001
    BCASTD 5, t0d
%endif
    pxor m6, m6
    pcmpeqb m7, m7
%if !ARCH_X86_64
    mov r5, r5m
%endif
    imul r5, r3
    add r5, r2
    mov r4, r6
    jmp .loop_entry

.width_loop:
    pxor m1, m7
    punpckhbw m2, m0, m6
    punpckhbw m3, m1, m6
    punpcklbw m0, m6
    punpcklbw m1, m6
    pmullw m2, m3
    pmullw m0, m1
    paddw m2, m5
    paddw m0, m5
    psrlw m2, 8
    psrlw m0, 8
    packuswb m0, m2
    movu [r0 + r4 - mmsize], m0
.loop_entry:
    movu m0, [r0 + r4]
    movu m1, [r2 + r4]
    add r4, mmsize
    jnc .width_loop
    pand m1, m4
    pxor m1, m7
    punpckhbw m2, m0, m6
    punpckhbw m3, m1, m6
    punpcklbw m0, m6
    punpcklbw m1, m6
    pmullw m2, m3
    pmullw m0, m1
    paddw m2, m5
    paddw m0, m5
    psrlw m2, 8
    psrlw m0, 8
    packuswb m0, m2
    movu [r0 + r4 - mmsize], m0
    add r0, r1
    add r2, r3
    mov r4, r6
    cmp r2, r5
    jl .loop_entry
    RET
%endmacro

INIT_XMM sse2
IMUL_BITMAPS
INIT_YMM avx2
IMUL_BITMAPS

;------------------------------------------------------------------------------
; MUL_BITMAPS
; void mul_bitmaps(uint8_t *dst, ptrdiff_t dst_stride,
;                  const uint8_t *src1, ptrdiff_t src1_stride,
;                  const uint8_t *src2, ptrdiff_t src2_stride,
;                  size_t width, size_t height);
;------------------------------------------------------------------------------

%macro MUL_BITMAPS 0
%if ARCH_X86_64
cglobal mul_bitmaps, 7,9,7
    DECLARE_REG_TMP 8,7
%else
cglobal mul_bitmaps, 1,7,7
    DECLARE_REG_TMP 1,3
    mov r2, r2m
    mov r4, r4m
    mov r5, r5m
    mov r6, r6m
%endif
    lea r0, [r0 + r6]
    lea r2, [r2 + r6]
    lea r4, [r4 + r6]
    neg r6
    mov t0, r6
    and r6, mmsize - 1
    LOAD_EDGE_MASK 4, r6, t1
%if ARCH_X86_64 || !PIC
    mova m5, [words_255]
%else
    mov t1d, 255 * 0x10001
    BCASTD 5, t1d
%endif
    pxor m6, m6
    mov t1, r7m
    imul t1, r5
    add t1, r4
    mov r6, t0
    jmp .loop_entry

.width_loop:
    mova [r0 + r6 - mmsize], m0
.loop_entry:
    movu m0, [r2 + r6]
    movu m1, [r4 + r6]
    punpckhbw m2, m0, m6
    punpckhbw m3, m1, m6
    punpcklbw m0, m6
    punpcklbw m1, m6
    pmullw m2, m3
    pmullw m0, m1
    paddw m2, m5
    paddw m0, m5
    psrlw m2, 8
    psrlw m0, 8
    packuswb m0, m2
    add r6, mmsize
    jnc .width_loop
    pand m0, m4
    mova [r0 + r6 - mmsize], m0
%if ARCH_X86_64
    add r0, r1
    add r2, r3
%else
    add r0, r1m
    add r2, r3m
%endif
    add r4, r5
    mov r6, t0
    cmp r4, t1
    jl .loop_entry
    RET
%endmacro

INIT_XMM sse2
MUL_BITMAPS
INIT_YMM avx2
MUL_BITMAPS

;------------------------------------------------------------------------------
; FIX_OUTLINE
; void fix_outline(uint8_t *buf_o, ptrdiff_t stride_o,
;                  const uint8_t *buf_g, ptrdiff_t stride_g,
;                  size_t width, size_t height);
;------------------------------------------------------------------------------

; o > g ? o - g / 2 : 0, from m0 = o and m1 = g to m3
%macro FIX_OUTLINE_BLOCK 0
    psubusb m3, m0, m1
    pcmpeqb m3, m4
    psrlw m1, 1
    pand m1, m5
    psubb m0, m1
    pandn m3, m0
%endmacro

%macro FIX_OUTLINE 0
%if ARCH_X86_64
cglobal fix_outline, 6,8,6
    DECLARE_REG_TMP 7
%else
cglobal fix_outline, 5,7,6
    DECLARE_REG_TMP 5
%endif
    lea r0, [r0 + r4]
    lea r2, [r2 + r4]
    neg r4
    mov r6, r4
    and r4, mmsize - 1
    LOAD_EDGE_MASK 2, r4, t0
    pxor m4, m4
    pcmpeqb m5, m5
    psrlw m5, 9
    packuswb m5, m5
%if !ARCH_X86_64
    mov r5, r5m
%endif
    imul r5, r3
    add r5, r2
    mov r4, r6
    jmp .loop_entry

.width_loop:
    FIX_OUTLINE_BLOCK
    movu [r0 + r4 - mmsize], m3
.loop_entry:
    movu m0, [r0 + r4]
    movu m1, [r2 + r4]
    add r4, mmsize
    jnc .width_loop
    pand m1, m2
    FIX_OUTLINE_BLOCK
    movu [r0 + r4 - mmsize], m3
    add r0, r1
    add r2, r3
    mov r4, r6
    cmp r2, r5
    jl .loop_entry
    RET
%endmacro

INIT_XMM sse2
FIX_OUTLINE
INIT_YMM avx2
FIX_OUTLINE

;------------------------------------------------------------------------------
; SHIFT_PART 1:m_dst, 2:m_src, 3:m_tmp
; m_dst = m_src * shift >> 6 for every byte, with m5 = 0 and m6 = shift words
;------------------------------------------------------------------------------

%macro SHIFT_PART 3
    punpckhbw m%3, m%2, m5
    punpcklbw m%1, m%2, m5
    pmullw m%3, m6
    pmullw m%1, m6
    psrlw m%3, 6
    psrlw m%1, 6
    packuswb m%1, m%3
%endmacro

;------------------------------------------------------------------------------
; SHIFT_HORZ
; void shift_horz(uint8_t *buf, ptrdiff_t stride,
;                 size_t width, size_t height, int shift);
;------------------------------------------------------------------------------

; m0 - m1 + (m1 one byte on, m4's last byte first) to m0, m4 = m1
%macro SHIFT_HORZ_BLOCK 0
%if mmsize == 32
    vperm2i128 m3, m1, m4, 0x03
    palignr m3, m1, m3, 15
%else
    psrldq m4, 15
    pslldq m3, m1, 1
    por m3, m4
%endif
    psubb m0, m1
    paddb m0, m3
    mova m4, m1
%endmacro

%macro SHIFT_HORZ 0
cglobal shift_horz, 5,7,8
    imul r4d, 0x10001
    BCASTD 6, r4d
    lea r4, [r2 - 1]
    mov r2, r4
    and r2, ~(mmsize - 1)
    and r4, mmsize - 1
    neg r4
    add r4, mmsize
    LOAD_EDGE_MASK 7, r4, r5
    pxor m5, m5
    imul r3, r1
    add r3, r0

.row_loop:
    pxor m4, m4
    xor r4, r4
    cmp r4, r2
    je .last_block
.block_loop:
    mova m0, [r0 + r4]
    SHIFT_PART 1, 0, 2
    SHIFT_HORZ_BLOCK
    mova [r0 + r4], m0
    add r4, mmsize
    cmp r4, r2
    jb .block_loop
.last_block:
    mova m0, [r0 + r4]
    SHIFT_PART 1, 0, 2
    pand m1, m7
    SHIFT_HORZ_BLOCK
    mova [r0 + r4], m0
    add r0, r1
    cmp r0, r3
    jb .row_loop
    RET
%endmacro

INIT_XMM sse2
SHIFT_HORZ
INIT_YMM avx2
SHIFT_HORZ

;------------------------------------------------------------------------------
; SHIFT_VERT
; void shift_vert(uint8_t *buf, ptrdiff_t stride,
;                 size_t width, size_t height, int shift);
;------------------------------------------------------------------------------

%macro SHIFT_VERT 0
cglobal shift_vert, 5,7,8
    imul r4d, 0x10001
    BCASTD 6, r4d
    mov r4, r2
    neg r4
    and r4, mmsize - 1
    LOAD_EDGE_MASK 7, r4, r5
    pxor m5, m5
    dec r3
    mov r4, r1
    imul r4, r3
    add r0, r4
    xor r5, r5
.col_loop:
    pcmpeqb m4, m4
    lea r6, [r5 + mmsize]
    cmp r6, r2
    jbe .full_block
    mova m4, m7
.full_block:
    lea r6, [r0 + r5]
    mova m0, [r6]
    pxor m1, m1
    mov r4, r3
    test r4, r4
    jz .top_row
.row_loop:
    sub r6, r1
    psubb m0, m1
    mova m2, [r6]
    SHIFT_PART 3, 2, 1
    pand m3, m4
    paddb m0, m3
    mova [r6 + r1], m0
    mova m0, m2
    mova m1, m3
    dec r4
    jnz .row_loop
.top_row:
    psubb m0, m1
    mova [r6], m0
    add r5, mmsize
    cmp r5, r2
    jb .col_loop
    RET
%endmacro

INIT_XMM sse2
SHIFT_VERT
INIT_YMM avx2
SHIFT_VERT
