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

#include "ass_compat.h"

#include "checkasm.h"

#include <string.h>

#define MAX_HEIGHT 8
#define STRIDE 64

static void check_shift_bitmap(BitmapShiftFunc func, const char *name)
{
    ALIGN(uint8_t buf_ref[STRIDE * MAX_HEIGHT], 32);
    ALIGN(uint8_t buf_new[STRIDE * MAX_HEIGHT], 32);
    declare_func(void,
                 uint8_t *buf, ptrdiff_t stride,
                 size_t width, size_t height, int shift);

    if (check_func(func, name)) {
        for (int w = 1; w <= STRIDE; w++) {
            // pixels past the width must stay as they are
            for (int i = 0; i < sizeof(buf_ref); i++)
                buf_ref[i] = buf_new[i] = rnd();

            int h = 1 + rnd() % MAX_HEIGHT;
            int shift = rnd() % 64;
            call_ref(buf_ref, STRIDE, w, h, shift);
            call_new(buf_new, STRIDE, w, h, shift);

            if (memcmp(buf_ref, buf_new, sizeof(buf_ref))) {
                fail();
                break;
            }
        }

        bench_new(buf_new, STRIDE, STRIDE, MAX_HEIGHT, 32);
    }

    report(name);
}

void checkasm_check_shift_bitmap(unsigned cpu_flag)
{
    BitmapEngine engine = ass_bitmap_engine_init(cpu_flag);
    check_shift_bitmap(engine.shift_horz, "shift_horz");
    check_shift_bitmap(engine.shift_vert, "shift_vert");
}
