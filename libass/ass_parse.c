/*
 * Copyright (C) 2009 Grigori Goronzy <greg@geekmind.org>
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

#include "config.h"
#include "ass_compat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ass_library.h"
#include "ass_render.h"
#include "ass_parse.h"

#define MAX_VALID_NARGS 7
#define MAX_BE 127
#define NBSP 0xa0   // unicode non-breaking space character

// A tag's argument, and what it reads as when read ahead.
struct tag_arg {
    char *start, *end;
    double number;
    int32_t integer, hex;
    bool read;
};

static const struct tag_arg no_arg = { "", "", 0, 0, 0, true };

static inline int32_t argtoi32(struct tag_arg arg)
{
    if (arg.read)
        return arg.integer;
    int32_t value;
    mystrtoi32(&arg.start, 10, &value);
    return value;
}

static inline double argtod(struct tag_arg arg)
{
    if (arg.read)
        return arg.number;
    double value;
    mystrtod(&arg.start, &value);
    return value;
}

// As colors and alpha are written: hex after any '&' and 'H'.
static inline int32_t argtohex(struct tag_arg arg)
{
    if (arg.read)
        return arg.hex;
    char *str = arg.start;
    while (*str == '&' || *str == 'H')
        ++str;
    int32_t value = 0;
    mystrtoi32(&str, 16, &value);
    return value;
}

static void read_arg(struct tag_arg *arg)
{
    arg->number = argtod(*arg);
    arg->integer = argtoi32(*arg);
    arg->hex = argtohex(*arg);
    arg->read = true;
}

/**
 * \brief Check if starting part of (*p) matches sample.
 * If true, shift p to the first symbol after the matching part.
 */
static inline int mystrcmp(char **p, const char *sample)
{
    char *p2;
    for (p2 = *p; *sample != 0 && *p2 == *sample; p2++, sample++)
        ;
    if (*sample == 0) {
        *p = p2;
        return 1;
    }
    return 0;
}

/**
 * \brief Change current font, using setting from render_priv->state.
 */
void ass_update_font(RenderContext *state)
{
    unsigned val;
    ASS_FontDesc desc;

    desc.family = state->family;
    if (!desc.family.str)
        return;
    if (desc.family.len && desc.family.str[0] == '@') {
        desc.vertical = 1;
        desc.family.str++;
        desc.family.len--;
    } else {
        desc.vertical = 0;
    }

    val = state->bold;
    // 0 = normal, 1 = bold, >1 = exact weight
    if (val == 1 || val == -1)
        val = 700;               // bold
    else if (val <= 0)
        val = 400;               // normal
    desc.bold = val;

    val = state->italic;
    if (val == 1)
        val = 100;              // italic
    else if (val <= 0)
        val = 0;                // normal
    desc.italic = val;

    state->font = ass_font_new(state->renderer, &state->cache_client, &desc);
}

/**
 * \brief Convert double to int32_t without UB
 * on out-of-range values; match x86 behavior
 */
static inline int32_t dtoi32(double val)
{
    if (ass_isnan(val) || val <= INT32_MIN || val >= INT32_MAX + 1LL)
        return INT32_MIN;
    return val;
}

static double calc_anim(double new, double old, double pwr)
{
   return (1 - pwr) * old + new * pwr;
}

static int32_t calc_anim_int32(uint32_t new, uint32_t old, double pwr)
{
    return dtoi32(calc_anim(new, old, pwr));
}

/**
 * \brief Calculate a weighted average of two colors
 * calculates c1*(1-a) + c2*a, but separately for each component except alpha
 */
static void change_color(uint32_t *var, uint32_t new, double pwr)
{
    uint32_t co = ass_bswap32(*var);
    uint32_t cn = ass_bswap32(new);

    uint32_t cc = (calc_anim_int32(cn & 0xff0000, co & 0xff0000, pwr) & 0xff0000) |
                  (calc_anim_int32(cn & 0x00ff00, co & 0x00ff00, pwr) & 0x00ff00) |
                  (calc_anim_int32(cn & 0x0000ff, co & 0x0000ff, pwr) & 0x0000ff);

    (*var) = (ass_bswap32(cc & 0xffffff)) | _a(*var);
}

// like change_color, but for alpha component only
static inline void change_alpha(uint32_t *var, int32_t new, double pwr)
{
    *var = (*var & 0xFFFFFF00) | (uint8_t)calc_anim_int32(new, _a(*var), pwr);
}

/**
 * \brief Multiply two alpha values
 * \param a first value
 * \param b second value
 * \return result of multiplication
 * At least one of the parameters must be less than or equal to 0xFF.
 * The result is less than or equal to max(a, b, 0xFF).
 */
static inline uint32_t mult_alpha(uint32_t a, uint32_t b)
{
    return a - ((uint64_t) a * b + 0x7F) / 0xFF + b;
}

void ass_apply_fade(uint32_t *clr, int fade)
{
    // VSFilter compatibility: apply fade only when it's positive
    if (fade > 0)
        change_alpha(clr, mult_alpha(_a(*clr), fade), 1);
}

/**
 * \brief Note that the event looks the same from `from` up to `until` of its
 * own time, the frame's time being among those.
 */
static void same_within(RenderContext *state, long long from, long long until)
{
    Stretch *stretch = &state->stretch;
    if (stretch->moving)
        return;
    stretch->from = FFMAX(stretch->from, from);
    stretch->until = FFMIN(stretch->until, until);
}

/**
 * \brief Note that the event keeps changing up to `until` of its own time.
 */
static void changes_until(RenderContext *state, long long until)
{
    Stretch *stretch = &state->stretch;
    if (stretch->moving) {
        stretch->until = FFMAX(stretch->until, until);
        return;
    }
    long long now = state->renderer->time - state->event->Start;
    *stretch = (Stretch) { now, until, true };
}

/**
 * \brief Note that something changes the event from `from` up to `until` of
 * its own time, and leaves it as it is before and after.
 */
static void changes_within(RenderContext *state, long long from, long long until)
{
    long long now = state->renderer->time - state->event->Start;
    if (now < from)
        same_within(state, LLONG_MIN, from);
    else if (now < until)
        changes_until(state, until);
    else
        same_within(state, until, LLONG_MAX);
}

/**
 * \brief Note the stretch interpolate_alpha() gives one value all through,
 * or that it is between two.
 */
static void fade_stretch(RenderContext *state, long long now, const int32_t at[4])
{
    long long from = LLONG_MIN;
    int i = 0;
    for (; i < 4 && now >= at[i]; i++)
        from = FFMAX(from, at[i]);
    if (i == 1 || i == 3)
        changes_until(state, at[i]);
    else
        same_within(state, from, i < 4 ? at[i] : LLONG_MAX);
}

/**
 * \brief Calculate alpha value by piecewise linear function
 * Used for \fad, \fade implementation.
 */
static int
interpolate_alpha(long long now, int32_t t1, int32_t t2, int32_t t3,
                  int32_t t4, int a1, int a2, int a3)
{
    int a;
    double cf;

    if (now < t1) {
        a = a1;
    } else if (now < t2) {
        cf = ((double) (int32_t) ((uint32_t) now - t1)) /
                (int32_t) ((uint32_t) t2 - t1);
        a = a1 * (1 - cf) + a2 * cf;
    } else if (now < t3) {
        a = a2;
    } else if (now < t4) {
        cf = ((double) (int32_t) ((uint32_t) now - t3)) /
                (int32_t) ((uint32_t) t4 - t3);
        a = a2 * (1 - cf) + a3 * cf;
    } else {                    // now >= t4
        a = a3;
    }

    return a;
}

/**
 * Parse a vector clip into an outline, using the proper scaling
 * parameters.  Translate it to correct for screen borders, if needed.
 */
static bool parse_vector_clip(RenderContext *state,
                              const struct tag_arg *args, int nargs)
{
    if (nargs != 1 && nargs != 2)
        return false;

    int scale = 1;
    if (nargs == 2)
        scale = FFMAX(argtoi32(args[0]), 1);

    struct tag_arg text = args[nargs - 1];
    state->clip_drawing_text.str = text.start;
    state->clip_drawing_text.len = text.end - text.start;
    state->clip_drawing_scale = scale;
    return true;
}

static uint32_t color_arg(struct tag_arg arg)
{
    return ass_bswap32((uint32_t) argtohex(arg));
}

/**
 * \brief find style by name as in \r
 * \param track track
 * \param name style name
 * \param len style name length
 * \return style in track->styles
 * Returns NULL if no style has the given name.
 */
static ASS_Style *lookup_style_strict(ASS_Track *track, char *name, size_t len)
{
    int i;
    for (i = track->n_styles - 1; i >= 0; --i) {
        if (strncmp(track->styles[i].Name, name, len) == 0 &&
            track->styles[i].Name[len] == '\0')
            return track->styles + i;
    }
    ass_msg(track->library, MSGL_WARN,
            "[%p]: Warning: no style named '%.*s' found",
            track, (int) len, name);
    return NULL;
}

enum {
    TAG_NONE,
    // take arguments in parentheses only
    TAG_ICLIP, TAG_MOVE, TAG_POS, TAG_FADE, TAG_ORG, TAG_T, TAG_CLIP,
    TAG_LAST_PARENTHESIZED = TAG_CLIP,
    TAG_XBORD, TAG_YBORD, TAG_XSHAD, TAG_YSHAD, TAG_FAX, TAG_FAY, TAG_BLUR,
    TAG_FSCX, TAG_FSCY, TAG_FSC, TAG_FSP, TAG_FS, TAG_BORD, TAG_FRX, TAG_FRY,
    TAG_FRZ, TAG_FN, TAG_ALPHA, TAG_AN, TAG_A, TAG_1C, TAG_2C, TAG_3C, TAG_4C,
    TAG_1A, TAG_2A, TAG_3A, TAG_4A, TAG_R, TAG_BE, TAG_B, TAG_I, TAG_KT,
    TAG_KF, TAG_KO, TAG_K, TAG_SHAD, TAG_S, TAG_U, TAG_PBO, TAG_P, TAG_Q,
    TAG_FE,
};

/**
 * \brief Find the tag whose name (*p) starts with.
 * If there is one, shift p to the first symbol after the name.
 * Where one name starts with another, the first one listed wins.
 */
static int find_tag(char **p)
{
    switch (**p) {
    case 'x':
        if (mystrcmp(p, "xbord")) return TAG_XBORD;
        if (mystrcmp(p, "xshad")) return TAG_XSHAD;
        break;
    case 'y':
        if (mystrcmp(p, "ybord")) return TAG_YBORD;
        if (mystrcmp(p, "yshad")) return TAG_YSHAD;
        break;
    case 'f':
        if (mystrcmp(p, "fax")) return TAG_FAX;
        if (mystrcmp(p, "fay")) return TAG_FAY;
        if (mystrcmp(p, "fscx")) return TAG_FSCX;
        if (mystrcmp(p, "fscy")) return TAG_FSCY;
        if (mystrcmp(p, "fsc")) return TAG_FSC;
        if (mystrcmp(p, "fsp")) return TAG_FSP;
        if (mystrcmp(p, "fs")) return TAG_FS;
        if (mystrcmp(p, "frx")) return TAG_FRX;
        if (mystrcmp(p, "fry")) return TAG_FRY;
        if (mystrcmp(p, "frz")) return TAG_FRZ;
        if (mystrcmp(p, "fr")) return TAG_FRZ;
        if (mystrcmp(p, "fn")) return TAG_FN;
        if (mystrcmp(p, "fade")) return TAG_FADE;
        if (mystrcmp(p, "fad")) return TAG_FADE;
        if (mystrcmp(p, "fe")) return TAG_FE;
        break;
    case 'i':
        if (mystrcmp(p, "iclip")) return TAG_ICLIP;
        if (mystrcmp(p, "i")) return TAG_I;
        break;
    case 'b':
        if (mystrcmp(p, "blur")) return TAG_BLUR;
        if (mystrcmp(p, "bord")) return TAG_BORD;
        if (mystrcmp(p, "be")) return TAG_BE;
        if (mystrcmp(p, "b")) return TAG_B;
        break;
    case 'm':
        if (mystrcmp(p, "move")) return TAG_MOVE;
        break;
    case 'a':
        if (mystrcmp(p, "alpha")) return TAG_ALPHA;
        if (mystrcmp(p, "an")) return TAG_AN;
        if (mystrcmp(p, "a")) return TAG_A;
        break;
    case 'p':
        if (mystrcmp(p, "pos")) return TAG_POS;
        if (mystrcmp(p, "pbo")) return TAG_PBO;
        if (mystrcmp(p, "p")) return TAG_P;
        break;
    case 'o':
        if (mystrcmp(p, "org")) return TAG_ORG;
        break;
    case 't':
        if (mystrcmp(p, "t")) return TAG_T;
        break;
    case 'c':
        if (mystrcmp(p, "clip")) return TAG_CLIP;
        if (mystrcmp(p, "c")) return TAG_1C;
        break;
    case '1':
        if (mystrcmp(p, "1c")) return TAG_1C;
        if (mystrcmp(p, "1a")) return TAG_1A;
        break;
    case '2':
        if (mystrcmp(p, "2c")) return TAG_2C;
        if (mystrcmp(p, "2a")) return TAG_2A;
        break;
    case '3':
        if (mystrcmp(p, "3c")) return TAG_3C;
        if (mystrcmp(p, "3a")) return TAG_3A;
        break;
    case '4':
        if (mystrcmp(p, "4c")) return TAG_4C;
        if (mystrcmp(p, "4a")) return TAG_4A;
        break;
    case 'r':
        if (mystrcmp(p, "r")) return TAG_R;
        break;
    case 'k':
        if (mystrcmp(p, "kt")) return TAG_KT;
        if (mystrcmp(p, "kf")) return TAG_KF;
        if (mystrcmp(p, "ko")) return TAG_KO;
        if (mystrcmp(p, "k")) return TAG_K;
        break;
    case 'K':
        if (mystrcmp(p, "K")) return TAG_KF;
        break;
    case 's':
        if (mystrcmp(p, "shad")) return TAG_SHAD;
        if (mystrcmp(p, "s")) return TAG_S;
        break;
    case 'u':
        if (mystrcmp(p, "u")) return TAG_U;
        break;
    case 'q':
        if (mystrcmp(p, "q")) return TAG_Q;
        break;
    }
    return TAG_NONE;
}

/*
 * Override tags
 *
 * A block's tags are parsed out of its text first, then applied in order.
 * The tags of a \t's last argument are parsed as a list of their own, applied
 * as the \t is. The parsed tags of blocks of events that stay on screen are
 * kept in the tags cache, their arguments read ahead.
 */

typedef struct parsed_tag {
    uint8_t tag, nargs;
    bool backslash_arg;
    uint32_t args;              // its first in the block's arguments
    uint32_t inner, n_inner;    // a \t's own tags, among the block's
} ParsedTag;

// Whether the tag is a \t with tags in its last argument.
static inline bool inner_tags(const ParsedTag *tag)
{
    return tag->tag == TAG_T && tag->backslash_arg && tag->nargs >= 1 && tag->nargs <= 4;
}

static bool push_arg(TagBuffer *buf, ParsedTag *tag, char *start, char *end, bool read)
{
    if (tag->nargs > MAX_VALID_NARGS)
        return true;
    rskip_spaces(&end, start);
    if (end <= start)
        return true;
    if (buf->n_args >= buf->max_args) {
        size_t max = FFMAX(2 * buf->max_args, 16);
        if (!ASS_REALLOC_ARRAY(buf->args, max))
            return false;
        buf->max_args = max;
    }
    struct tag_arg *arg = &buf->args[buf->n_args++];
    *arg = (struct tag_arg) { start, end };
    if (read)
        read_arg(arg);
    tag->nargs++;
    return true;
}

/**
 * \brief Parse the tags of a stretch of a block into the buffer
 * \param end end of string to parse, which must be '}', ')', or the first
 *            of a number of spaces immediately preceding '}' or ')'
 * \param read whether to read the arguments ahead
 * \param first, count out: where its tags are in the buffer's
 */
static bool parse_tags(TagBuffer *buf, char *p, char *end, bool read,
                       uint32_t *first, uint32_t *count)
{
    *first = buf->n_tags;
    for (char *q; p < end; p = q) {
        while (*p != '\\' && p != end)
            ++p;
        if (*p != '\\')
            break;
        ++p;
        if (p != end)
            skip_spaces(&p);

        q = p;
        while (*q != '(' && *q != '\\' && q != end)
            ++q;
        if (q == p)
            continue;

        char *name_end = q;

        if (buf->n_tags >= buf->max_tags) {
            size_t max = FFMAX(2 * buf->max_tags, 16);
            if (!ASS_REALLOC_ARRAY(buf->tags, max))
                return false;
            buf->max_tags = max;
        }
        ParsedTag *tag = &buf->tags[buf->n_tags];
        *tag = (ParsedTag) { .args = buf->n_args };

        // Split parenthesized arguments. Do this for all tags and before
        // any non-parenthesized argument because that's what VSFilter does.
        if (*q == '(') {
            ++q;
            while (1) {
                if (q != end)
                    skip_spaces(&q);

                // Split on commas. If there is a backslash, ignore any
                // commas following it and lump everything starting from
                // the last comma, through the backslash and all the way
                // to the end of the argument string into a single argument.

                char *r = q;
                while (*r != ',' && *r != '\\' && *r != ')' && r != end)
                    ++r;

                if (*r == ',') {
                    if (!push_arg(buf, tag, q, r, read))
                        return false;
                    q = r + 1;
                } else {
                    // Swallow the rest of the parenthesized string. This could
                    // be either a backslash-argument or simply the last argument.
                    if (*r == '\\') {
                        tag->backslash_arg = true;
                        char *paren = memchr(r, ')', end - r);
                        if (paren)
                            r = paren;
                        else
                            r = end;
                    }
                    if (!push_arg(buf, tag, q, r, read))
                        return false;
                    q = r;
                    // The closing parenthesis could be missing.
                    if (q != end)
                        ++q;
                    break;
                }
            }
        }

        tag->tag = find_tag(&p);
        if (tag->tag > TAG_LAST_PARENTHESIZED && !push_arg(buf, tag, p, name_end, read))
            return false;
        if (tag->tag == TAG_NONE) {
            buf->n_args = tag->args;
            continue;
        }
        buf->n_tags++;

        // When a \t's tags run to the end, none can follow it.
        if (inner_tags(tag) && !(buf->args[tag->args + tag->nargs - 1].end < end))
            break;
    }
    *count = buf->n_tags - *first;

    for (uint32_t i = *first; i < *first + *count; i++) {
        if (!inner_tags(&buf->tags[i]))
            continue;
        const struct tag_arg *last = &buf->args[buf->tags[i].args + buf->tags[i].nargs - 1];
        char *inner_end = last->end < end ? last->end : end;
        uint32_t inner, n_inner;
        if (!parse_tags(buf, last->start, inner_end, read, &inner, &n_inner))
            return false;
        buf->tags[i].inner = inner;
        buf->tags[i].n_inner = n_inner;
    }
    return true;
}

/**
 * \param pwr multiplier for some tag effects (comes from \t tags)
 */
static void apply_tags(RenderContext *state, const ParsedTag *tags,
                       const struct tag_arg *all_args, uint32_t first, uint32_t count,
                       double pwr, bool nested)
{
    ASS_Renderer *render_priv = state->renderer;
    for (const ParsedTag *tag = tags + first; tag < tags + first + count; tag++) {
        int nargs = tag->nargs;
        bool has_backslash_arg = tag->backslash_arg;
        const struct tag_arg *args = nargs ? all_args + tag->args : &no_arg;

        switch (tag->tag) {
        // New tags introduced in vsfilter 2.39
        case TAG_XBORD: {
            double val;
            if (nargs) {
                val = argtod(*args);
                val = state->border_x * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->style->Outline;
            state->border_x = val;
            break;
        }
        case TAG_YBORD: {
            double val;
            if (nargs) {
                val = argtod(*args);
                val = state->border_y * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->style->Outline;
            state->border_y = val;
            break;
        }
        case TAG_XSHAD: {
            double val;
            if (nargs) {
                val = argtod(*args);
                val = state->shadow_x * (1 - pwr) + val * pwr;
            } else
                val = state->style->Shadow;
            state->shadow_x = val;
            break;
        }
        case TAG_YSHAD: {
            double val;
            if (nargs) {
                val = argtod(*args);
                val = state->shadow_y * (1 - pwr) + val * pwr;
            } else
                val = state->style->Shadow;
            state->shadow_y = val;
            break;
        }
        case TAG_FAX: {
            double val;
            if (nargs) {
                val = argtod(*args);
                state->fax =
                    val * pwr + state->fax * (1 - pwr);
            } else
                state->fax = 0.;
            break;
        }
        case TAG_FAY: {
            double val;
            if (nargs) {
                val = argtod(*args);
                state->fay =
                    val * pwr + state->fay * (1 - pwr);
            } else
                state->fay = 0.;
            break;
        }
        case TAG_ICLIP: {
            if (nargs == 4) {
                int32_t x0, y0, x1, y1;
                x0 = argtoi32(args[0]);
                y0 = argtoi32(args[1]);
                x1 = argtoi32(args[2]);
                y1 = argtoi32(args[3]);
                state->clip_x0 =
                    state->clip_x0 * (1 - pwr) + x0 * pwr;
                state->clip_x1 =
                    state->clip_x1 * (1 - pwr) + x1 * pwr;
                state->clip_y0 =
                    state->clip_y0 * (1 - pwr) + y0 * pwr;
                state->clip_y1 =
                    state->clip_y1 * (1 - pwr) + y1 * pwr;
                state->clip_mode = 1;
            } else if (!state->clip_drawing_text.str) {
                if (parse_vector_clip(state, args, nargs))
                    state->clip_drawing_mode = 1;
            }
            break;
        }
        case TAG_BLUR: {
            double val;
            if (nargs) {
                val = argtod(*args);
                val = state->blur * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
                val = (val > BLUR_MAX_RADIUS) ? BLUR_MAX_RADIUS : val;
                state->blur = val;
            } else
                state->blur = 0.0;
            break;
        }
        // ASS standard tags
        case TAG_FSCX: {
            double val;
            if (nargs) {
                val = argtod(*args) / 100;
                val = state->scale_x * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->style->ScaleX;
            state->scale_x = val;
            break;
        }
        case TAG_FSCY: {
            double val;
            if (nargs) {
                val = argtod(*args) / 100;
                val = state->scale_y * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->style->ScaleY;
            state->scale_y = val;
            break;
        }
        case TAG_FSC: {
            state->scale_x = state->style->ScaleX;
            state->scale_y = state->style->ScaleY;
            break;
        }
        case TAG_FSP: {
            double val;
            if (nargs) {
                val = argtod(*args);
                state->hspacing =
                    state->hspacing * (1 - pwr) + val * pwr;
            } else
                state->hspacing = state->style->Spacing;
            break;
        }
        case TAG_FS: {
            double val = 0;
            if (nargs) {
                val = argtod(*args);
                if (*args->start == '+' || *args->start == '-')
                    val = state->font_size * (1 + pwr * val / 10);
                else
                    val = state->font_size * (1 - pwr) + val * pwr;
            }
            if (val <= 0)
                val = state->style->FontSize;
            state->font_size = val;
            break;
        }
        case TAG_BORD: {
            double val, xval, yval;
            if (nargs) {
                val = argtod(*args);
                xval = state->border_x * (1 - pwr) + val * pwr;
                yval = state->border_y * (1 - pwr) + val * pwr;
                xval = (xval < 0) ? 0 : xval;
                yval = (yval < 0) ? 0 : yval;
            } else
                xval = yval = state->style->Outline;
            state->border_x = xval;
            state->border_y = yval;
            break;
        }
        case TAG_MOVE: {
            double x1, x2, y1, y2;
            int32_t t1, t2, delta_t, t;
            double x, y;
            double k;
            if (nargs == 4 || nargs == 6) {
                x1 = argtod(args[0]);
                y1 = argtod(args[1]);
                x2 = argtod(args[2]);
                y2 = argtod(args[3]);
                t1 = t2 = 0;
                if (nargs == 6) {
                    t1 = argtoi32(args[4]);
                    t2 = argtoi32(args[5]);
                    if (t1 > t2) {
                        long long tmp = t2;
                        t2 = t1;
                        t1 = tmp;
                    }
                }
            } else
                continue;
            if (t1 <= 0 && t2 <= 0) {
                t1 = 0;
                t2 = state->event->Duration;
            }
            delta_t = (uint32_t) t2 - t1;
            t = render_priv->time - state->event->Start;
            changes_within(state, t1 + 1LL, FFMAX(t1 + 1LL, t2));
            if (t <= t1)
                k = 0.;
            else if (t >= t2)
                k = 1.;
            else
                k = ((double) (int32_t) ((uint32_t) t - t1)) / delta_t;
            x = k * (x2 - x1) + x1;
            y = k * (y2 - y1) + y1;
            if (!(state->evt_type & EVENT_POSITIONED)) {
                state->pos_x = x;
                state->pos_y = y;
                state->detect_collisions = 0;
                state->evt_type |= EVENT_POSITIONED;
            }
            break;
        }
        case TAG_FRX: {
            double val;
            if (nargs) {
                val = argtod(*args);
                state->frx =
                    val * pwr + state->frx * (1 - pwr);
            } else
                state->frx = 0.;
            break;
        }
        case TAG_FRY: {
            double val;
            if (nargs) {
                val = argtod(*args);
                state->fry =
                    val * pwr + state->fry * (1 - pwr);
            } else
                state->fry = 0.;
            break;
        }
        case TAG_FRZ: {
            double val;
            if (nargs) {
                val = argtod(*args);
                state->frz =
                    val * pwr + state->frz * (1 - pwr);
            } else
                state->frz =
                    state->style->Angle;
            break;
        }
        case TAG_FN: {
            char *start = args->start;
            if (nargs && strncmp(start, "0", args->end - start)) {
                skip_spaces(&start);
                state->family.str = start;
                state->family.len = args->end - start;
            } else {
                state->family.str = state->style->FontName;
                state->family.len = strlen(state->style->FontName);
            }
            ass_update_font(state);
            break;
        }
        case TAG_ALPHA: {
            int i;
            if (nargs) {
                int32_t a = argtohex(*args);
                for (i = 0; i < 4; ++i)
                    change_alpha(&state->c[i], a, pwr);
            } else {
                change_alpha(&state->c[0],
                             _a(state->style->PrimaryColour), 1);
                change_alpha(&state->c[1],
                             _a(state->style->SecondaryColour), 1);
                change_alpha(&state->c[2],
                             _a(state->style->OutlineColour), 1);
                change_alpha(&state->c[3],
                             _a(state->style->BackColour), 1);
            }
            break;
        }
        // FIXME: simplify
        case TAG_AN: {
            int32_t val = argtoi32(*args);
            if ((state->parsed_tags & PARSED_A) == 0) {
                if (val >= 1 && val <= 9)
                    state->alignment = numpad2align(val);
                else
                    state->alignment =
                        state->style->Alignment;
                state->parsed_tags |= PARSED_A;
            }
            break;
        }
        case TAG_A: {
            int32_t val = argtoi32(*args);
            if ((state->parsed_tags & PARSED_A) == 0) {
                if (val >= 1 && val <= 11)
                    // take care of a vsfilter quirk:
                    // handle illegal \a8 and \a4 like \a5
                    state->alignment = ((val & 3) == 0) ? 5 : val;
                else
                    state->alignment =
                        state->style->Alignment;
                state->parsed_tags |= PARSED_A;
            }
            break;
        }
        case TAG_POS: {
            double v1, v2;
            if (nargs == 2) {
                v1 = argtod(args[0]);
                v2 = argtod(args[1]);
            } else
                continue;
            if (state->evt_type & EVENT_POSITIONED) {
                ass_msg(render_priv->library, MSGL_V, "Subtitle has a new \\pos "
                       "after \\move or \\pos, ignoring");
            } else {
                state->evt_type |= EVENT_POSITIONED;
                state->detect_collisions = 0;
                state->pos_x = v1;
                state->pos_y = v2;
            }
            break;
        }
        case TAG_FADE: {
            int32_t a1, a2, a3;
            int32_t t1, t2, t3, t4;
            if (nargs == 2) {
                // 2-argument version (\fad, according to specs)
                a1 = 0xFF;
                a2 = 0;
                a3 = 0xFF;
                t1 = -1;
                t2 = argtoi32(args[0]);
                t3 = argtoi32(args[1]);
                t4 = -1;
            } else if (nargs == 7) {
                // 7-argument version (\fade)
                a1 = argtoi32(args[0]);
                a2 = argtoi32(args[1]);
                a3 = argtoi32(args[2]);
                t1 = argtoi32(args[3]);
                t2 = argtoi32(args[4]);
                t3 = argtoi32(args[5]);
                t4 = argtoi32(args[6]);
            } else
                continue;
            if (t1 == -1 && t4 == -1) {
                t1 = 0;
                t4 = state->event->Duration;
                t3 = (uint32_t) t4 - t3;
            }
            if ((state->parsed_tags & PARSED_FADE) == 0) {
                long long now = render_priv->time - state->event->Start;
                state->fade =
                    interpolate_alpha(now, t1, t2, t3, t4, a1, a2, a3);
                fade_stretch(state, now, (int32_t[4]) { t1, t2, t3, t4 });
                state->parsed_tags |= PARSED_FADE;
            }
            break;
        }
        case TAG_ORG: {
            double v1, v2;
            if (nargs == 2) {
                v1 = argtod(args[0]);
                v2 = argtod(args[1]);
            } else
                continue;
            if (!state->have_origin) {
                state->org_x = v1;
                state->org_y = v2;
                state->have_origin = 1;
                state->detect_collisions = 0;
            }
            break;
        }
        case TAG_T: {
            double accel;
            int cnt = nargs - 1;
            int32_t t1, t2, t, delta_t;
            double k;
            // VSFilter compatibility (because we can): parse the
            // timestamps differently depending on argument count.
            if (cnt == 3) {
                t1 = argtoi32(args[0]);
                t2 = argtoi32(args[1]);
                accel = argtod(args[2]);
            } else if (cnt == 2) {
                t1 = dtoi32(argtod(args[0]));
                t2 = dtoi32(argtod(args[1]));
                accel = 1.;
            } else if (cnt == 1) {
                t1 = 0;
                t2 = 0;
                accel = argtod(args[0]);
            } else {
                t1 = 0;
                t2 = 0;
                accel = 1.;
            }
            state->detect_collisions = 0;
            if (t2 == 0)
                t2 = state->event->Duration;
            delta_t = (uint32_t) t2 - t1;
            t = render_priv->time - state->event->Start;        // FIXME: move to render_context
            changes_within(state, t1, FFMAX(t1, t2));
            if (t < t1)
                k = 0.;
            else if (t >= t2)
                k = 1.;
            else {
                assert(delta_t != 0.);
                k = pow((double) (int32_t) ((uint32_t) t - t1) / delta_t, accel);
            }
            if (nested)
                pwr = k;
            if (cnt < 0 || cnt > 3)
                continue;
            // If there's no backslash in the arguments, there are no
            // override tags, so it's pointless to try to parse them.
            if (!has_backslash_arg)
                continue;
            apply_tags(state, tags, all_args, tag->inner, tag->n_inner, k, true);
            break;
        }
        case TAG_CLIP: {
            if (nargs == 4) {
                int32_t x0, y0, x1, y1;
                x0 = argtoi32(args[0]);
                y0 = argtoi32(args[1]);
                x1 = argtoi32(args[2]);
                y1 = argtoi32(args[3]);
                state->clip_x0 =
                    state->clip_x0 * (1 - pwr) + x0 * pwr;
                state->clip_x1 =
                    state->clip_x1 * (1 - pwr) + x1 * pwr;
                state->clip_y0 =
                    state->clip_y0 * (1 - pwr) + y0 * pwr;
                state->clip_y1 =
                    state->clip_y1 * (1 - pwr) + y1 * pwr;
                state->clip_mode = 0;
            } else if (!state->clip_drawing_text.str) {
                if (parse_vector_clip(state, args, nargs))
                    state->clip_drawing_mode = 0;
            }
            break;
        }
        case TAG_1C: {
            if (nargs) {
                uint32_t val = color_arg(*args);
                change_color(&state->c[0], val, pwr);
            } else
                change_color(&state->c[0],
                             state->style->PrimaryColour, 1);
            break;
        }
        case TAG_2C: {
            if (nargs) {
                uint32_t val = color_arg(*args);
                change_color(&state->c[1], val, pwr);
            } else
                change_color(&state->c[1],
                             state->style->SecondaryColour, 1);
            break;
        }
        case TAG_3C: {
            if (nargs) {
                uint32_t val = color_arg(*args);
                change_color(&state->c[2], val, pwr);
            } else
                change_color(&state->c[2],
                             state->style->OutlineColour, 1);
            break;
        }
        case TAG_4C: {
            if (nargs) {
                uint32_t val = color_arg(*args);
                change_color(&state->c[3], val, pwr);
            } else
                change_color(&state->c[3],
                             state->style->BackColour, 1);
            break;
        }
        case TAG_1A: {
            if (nargs) {
                uint32_t val = argtohex(*args);
                change_alpha(&state->c[0], val, pwr);
            } else
                change_alpha(&state->c[0],
                             _a(state->style->PrimaryColour), 1);
            break;
        }
        case TAG_2A: {
            if (nargs) {
                uint32_t val = argtohex(*args);
                change_alpha(&state->c[1], val, pwr);
            } else
                change_alpha(&state->c[1],
                             _a(state->style->SecondaryColour), 1);
            break;
        }
        case TAG_3A: {
            if (nargs) {
                uint32_t val = argtohex(*args);
                change_alpha(&state->c[2], val, pwr);
            } else
                change_alpha(&state->c[2],
                             _a(state->style->OutlineColour), 1);
            break;
        }
        case TAG_4A: {
            if (nargs) {
                uint32_t val = argtohex(*args);
                change_alpha(&state->c[3], val, pwr);
            } else
                change_alpha(&state->c[3],
                             _a(state->style->BackColour), 1);
            break;
        }
        case TAG_R: {
            if (nargs) {
                int len = args->end - args->start;
                ass_reset_render_context(state,
                        lookup_style_strict(render_priv->track, args->start, len));
            } else
                ass_reset_render_context(state, NULL);
            break;
        }
        case TAG_BE: {
            double dval;
            if (nargs) {
                int32_t val;
                dval = argtod(*args);
                // VSFilter always adds +0.5, even if the value is negative
                val = dtoi32(state->be * (1 - pwr) + dval * pwr + 0.5);
                // Clamp to a safe upper limit, since high values need excessive CPU
                val = (val < 0) ? 0 : val;
                val = (val > MAX_BE) ? MAX_BE : val;
                state->be = val;
            } else
                state->be = 0;
            break;
        }
        case TAG_B: {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1 || val >= 100))
                val = state->style->Bold;
            state->bold = val;
            ass_update_font(state);
            break;
        }
        case TAG_I: {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1))
                val = state->style->Italic;
            state->italic = val;
            ass_update_font(state);
            break;
        }
        case TAG_KT: {
            // v4++
            double val = 0;
            if (nargs)
                val = argtod(*args) * 10;
            state->effect_skip_timing = dtoi32(val);
            state->effect_timing = 0;
            state->reset_effect = true;
            break;
        }
        case TAG_KF: {
            double val = 100;
            if (nargs)
                val = argtod(*args);
            state->effect_type = EF_KARAOKE_KF;
            state->effect_skip_timing +=
                    (uint32_t) state->effect_timing;
            state->effect_timing = dtoi32(val * 10);
            break;
        }
        case TAG_KO: {
            double val = 100;
            if (nargs)
                val = argtod(*args);
            state->effect_type = EF_KARAOKE_KO;
            state->effect_skip_timing +=
                    (uint32_t) state->effect_timing;
            state->effect_timing = dtoi32(val * 10);
            break;
        }
        case TAG_K: {
            double val = 100;
            if (nargs)
                val = argtod(*args);
            state->effect_type = EF_KARAOKE;
            state->effect_skip_timing +=
                    (uint32_t) state->effect_timing;
            state->effect_timing = dtoi32(val * 10);
            break;
        }
        case TAG_SHAD: {
            double val, xval, yval;
            if (nargs) {
                val = argtod(*args);
                xval = state->shadow_x * (1 - pwr) + val * pwr;
                yval = state->shadow_y * (1 - pwr) + val * pwr;
                // VSFilter compatibility: clip for \shad but not for \[xy]shad
                xval = (xval < 0) ? 0 : xval;
                yval = (yval < 0) ? 0 : yval;
            } else
                xval = yval = state->style->Shadow;
            state->shadow_x = xval;
            state->shadow_y = yval;
            break;
        }
        case TAG_S: {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1))
                val = state->style->StrikeOut;
            if (val)
                state->flags |= DECO_STRIKETHROUGH;
            else
                state->flags &= ~DECO_STRIKETHROUGH;
            break;
        }
        case TAG_U: {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1))
                val = state->style->Underline;
            if (val)
                state->flags |= DECO_UNDERLINE;
            else
                state->flags &= ~DECO_UNDERLINE;
            break;
        }
        case TAG_PBO: {
            double val = argtod(*args);
            state->pbo = val;
            break;
        }
        case TAG_P: {
            int32_t val = argtoi32(*args);
            val = (val < 0) ? 0 : val;
            state->drawing_scale = val;
            break;
        }
        case TAG_Q: {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val >= 0 && val <= 3))
                val = render_priv->track->WrapStyle;
            state->wrap_style = val;
            break;
        }
        case TAG_FE: {
            int32_t val;
            if (nargs)
                val = argtoi32(*args);
            else
                val = state->style->Encoding;
            state->font_encoding = val;
            break;
        }
        }
    }
}

size_t ass_tags_construct(void *key, void *value, void *priv)
{
    TagsHashKey *k = key;
    ParsedTags *v = value;
    TagBuffer buf = {0};
    char *text = (char *) k->text.str;
    uint32_t first;
    v->ok = parse_tags(&buf, text, text + k->text.len - 1, true, &first, &v->n_tags);
    v->tags = buf.tags;
    v->args = buf.args;
    return sizeof(*k) + sizeof(*v) + k->text.len +
           buf.n_tags * sizeof(ParsedTag) + buf.n_args * sizeof(struct tag_arg);
}

void ass_tags_destruct(ParsedTags *value)
{
    free(value->tags);
    free(value->args);
}

void ass_tag_buffer_free(TagBuffer *buf)
{
    free(buf->tags);
    free(buf->args);
}

/**
 * \brief Apply the override tags of a block
 * \param p the block's '{'
 * \param end its '}'
 */
void ass_apply_tags(RenderContext *state, char *p, char *end)
{
    if (state->event->Duration >= EVENT_CACHE_MIN_MS) {
        TagsHashKey key = { .text = { p, end + 1 - p } };
        ParsedTags *parsed = ass_cache_get(state->renderer->cache.tags_cache,
                                           &state->cache_client, &key, NULL);
        if (parsed && parsed->ok) {
            apply_tags(state, parsed->tags, parsed->args, 0, parsed->n_tags, 1., false);
            return;
        }
    }

    TagBuffer *buf = &state->tag_buffer;
    buf->n_tags = buf->n_args = 0;
    uint32_t first, count;
    if (parse_tags(buf, p, end, false, &first, &count))
        apply_tags(state, buf->tags, buf->args, first, count, 1., false);
}

void ass_apply_transition_effects(RenderContext *state)
{
    ASS_Renderer *render_priv = state->renderer;
    int v[4];
    int cnt;
    ASS_Event *event = state->event;
    char *p = event->Effect;

    if (!p || !*p)
        return;

    cnt = 0;
    while (cnt < 4 && (p = strchr(p, ';'))) {
        v[cnt++] = atoi(++p);
    }

    ASS_Vector layout_res = ass_layout_res(render_priv);
    if (strncmp(event->Effect, "Banner;", 7) == 0) {
        double delay;
        if (cnt < 1) {
            ass_msg(render_priv->library, MSGL_V,
                    "Error parsing effect: '%s'", event->Effect);
            return;
        }
        if (cnt >= 2 && v[1])   // left-to-right
            state->scroll_direction = SCROLL_LR;
        else                    // right-to-left
            state->scroll_direction = SCROLL_RL;

        delay = v[0];
        // VSF works in storage coordinates, but scales delay to PlayRes canvas
        // before applying max(scaled_ delay, 1). This means, if scaled_delay < 1
        // (esp. delay=0) we end up with 1 ms per _storage pixel_ without any
        // PlayRes scaling.
        // The way libass deals with delay, it is automatically relative to the
        // PlayRes canvas, so we only want to "unscale" the small delay values.
        //
        // VSF also casts the scaled delay to int, which if not emulated leads to
        // easily noticeable deviations from VSFilter as the effect goes on.
        // To achieve both we need to keep our Playres-relative delay with high precision,
        // but must temporarily convert to storage-relative and truncate and take the
        // maxuimum there, before converting back.
        double scale_x = ((double) layout_res.x) / render_priv->track->PlayResX;
        delay = ((int) FFMAX(delay / scale_x, 1)) * scale_x;
        state->scroll_shift =
            (render_priv->time - event->Start) / delay;
        state->evt_type |= EVENT_HSCROLL;
        changes_until(state, LLONG_MAX);
        state->detect_collisions = 0;
        state->wrap_style = 2;
        return;
    }

    if (strncmp(event->Effect, "Scroll up;", 10) == 0) {
        state->scroll_direction = SCROLL_BT;
    } else if (strncmp(event->Effect, "Scroll down;", 12) == 0) {
        state->scroll_direction = SCROLL_TB;
    } else {
        ass_msg(render_priv->library, MSGL_DBG2,
                "Unknown transition effect: '%s'", event->Effect);
        return;
    }
    // parse scroll up/down parameters
    {
        double delay;
        int y0, y1;
        if (cnt < 3) {
            ass_msg(render_priv->library, MSGL_V,
                    "Error parsing effect: '%s'", event->Effect);
            return;
        }
        delay = v[2];
        // See explanation for Banner
        double scale_y = ((double) layout_res.y) / render_priv->track->PlayResY;
        delay = ((int) FFMAX(delay / scale_y, 1)) * scale_y;
        state->scroll_shift =
            (render_priv->time - event->Start) / delay;
        if (v[0] < v[1]) {
            y0 = v[0];
            y1 = v[1];
        } else {
            y0 = v[1];
            y1 = v[0];
        }
        state->scroll_y0 = y0;
        state->scroll_y1 = y1;
        state->evt_type |= EVENT_VSCROLL;
        changes_until(state, LLONG_MAX);
        state->detect_collisions = 0;
    }

}

/**
 * \brief determine karaoke effects
 * Karaoke effects cannot be calculated during parse stage (ass_get_next_char()),
 * so they are done in a separate step.
 * Parse stage: when karaoke style override is found, its parameters are stored in the next glyph's
 * (the first glyph of the karaoke word)'s effect_type and effect_timing.
 * This function:
 * 1. sets effect_type for all glyphs in the word (_karaoke_ word)
 * 2. sets effect_timing for all glyphs to x coordinate of the border line between the left and right karaoke parts
 * (left part is filled with PrimaryColour, right one - with SecondaryColour).
 */
void ass_process_karaoke_effects(RenderContext *state)
{
    TextInfo *text_info = &state->text_info;
    long long tm_current = state->renderer->time - state->event->Start;

    int32_t timing = 0, skip_timing = 0;
    Effect effect_type = EF_NONE;
    GlyphInfo *last_boundary = NULL;
    bool has_reset = false;
    for (int i = 0; i <= text_info->length; i++) {
        if (i < text_info->length &&
            !text_info->glyphs[i].starts_new_run) {

            if (text_info->glyphs[i].reset_effect) {
                has_reset = true;
                skip_timing = 0;
            }

            // VSFilter compatibility: if we have \k12345\k0 without a run
            // break, subsequent text is still part of the same karaoke word,
            // the current word's starting and ending time stay unchanged,
            // but the starting time of the next karaoke word is advanced.
            skip_timing += (uint32_t) text_info->glyphs[i].effect_skip_timing;
            continue;
        }

        GlyphInfo *start = last_boundary;
        GlyphInfo *end = text_info->glyphs + i;
        last_boundary = end;
        if (!start)
            continue;

        if (start->effect_type != EF_NONE)
            effect_type = start->effect_type;
        if (effect_type == EF_NONE)
            continue;

        if (start->reset_effect)
            timing = 0;

        long long tm_start = timing + start->effect_skip_timing;
        long long tm_end = tm_start + start->effect_timing;
        timing = !has_reset * tm_end + skip_timing;
        skip_timing = 0;
        has_reset = false;

        if (effect_type != EF_KARAOKE_KF)
            tm_end = tm_start;
        changes_within(state, tm_start, tm_end);

        int x;
        if (tm_current < tm_start)
            x = -100000000;
        else if (tm_current >= tm_end)
            x = 100000000;
        else {
            GlyphInfo *first_visible = start, *last_visible = end - 1;
            while (first_visible < last_visible && first_visible->skip)
                ++first_visible;
            while (first_visible < last_visible && last_visible->skip)
                --last_visible;

            int x_start = first_visible->pos.x;
            int x_end = last_visible->pos.x + last_visible->advance.x;
            double dt = (double) (tm_current - tm_start) / (tm_end - tm_start);
            double frz = fmod(start->frz, 360);
            if (frz > 90 && frz < 270) {
                // Fill from right to left
                dt = 1 - dt;
                for (GlyphInfo *info = start; info < end; info++) {
                    uint32_t tmp = info->c[0];
                    info->c[0] = info->c[1];
                    info->c[1] = tmp;
                }
            }
            x = x_start + ass_lrint((x_end - x_start) * dt);
        }

        for (GlyphInfo *info = start; info < end; info++) {
            info->effect_type = effect_type;
            info->effect_timing = x - info->pos.x;
        }
    }
}


/**
 * \brief Get next ucs4 char from string, parsing UTF-8 and escapes
 * \param str string pointer
 * \return ucs4 code of the next char
 * On return str points to the unparsed part of the string
 */
unsigned ass_get_next_char(RenderContext *state, char **str)
{
    char *p = *str;
    unsigned chr;
    if (*p == '\t') {
        ++p;
        *str = p;
        return ' ';
    }
    if (*p == '\\') {
        if ((p[1] == 'N') || ((p[1] == 'n') &&
                              (state->wrap_style == 2))) {
            p += 2;
            *str = p;
            return '\n';
        } else if (p[1] == 'n') {
            p += 2;
            *str = p;
            return ' ';
        } else if (p[1] == 'h') {
            p += 2;
            *str = p;
            return NBSP;
        } else if (p[1] == '{') {
            p += 2;
            *str = p;
            return '{';
        } else if (p[1] == '}') {
            p += 2;
            *str = p;
            return '}';
        }
    }
    chr = ass_utf8_get_char((char **) &p);
    *str = p;
    return chr;
}

// Return 1 if the event contains tags that will apply overrides the selective
// style override code should not touch. Return 0 otherwise.
int ass_event_has_hard_overrides(char *str)
{
    // look for \pos and \move tags inside {...}
    // mirrors ass_get_next_char, but is faster and doesn't change any global state
    while (*str) {
        if (str[0] == '\\' && str[1] != '\0') {
            str += 2;
        } else if (str[0] == '{') {
            str++;
            while (*str && *str != '}') {
                if (*str == '\\') {
                    char *p = str + 1;
                    if (mystrcmp(&p, "pos") || mystrcmp(&p, "move") ||
                        mystrcmp(&p, "clip") || mystrcmp(&p, "iclip") ||
                        mystrcmp(&p, "org") || mystrcmp(&p, "pbo") ||
                        mystrcmp(&p, "p"))
                        return 1;
                }
                str++;
            }
        } else {
            str++;
        }
    }
    return 0;
}
