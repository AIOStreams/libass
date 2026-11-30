/*
 * Copyright (C) 2006 Evgeniy Stepanov <eugeni.stepanov@gmail.com>
 * Copyright (C) 2011 Grigori Goronzy <greg@chown.ath.cx>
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

#ifndef LIBASS_CACHE_H
#define LIBASS_CACHE_H

#include "ass.h"
#include "ass_font.h"
#include "ass_outline.h"
#include "ass_bitmap.h"

typedef struct cache Cache;
typedef uint64_t ass_hashcode;

// cache values

typedef struct {
    Bitmap bm, bm_o, bm_s;
    uint32_t id;
} CompositeHashValue;

typedef struct {
    uint32_t cluster, glyph;
    int32_t x_offset, y_offset, x_advance, y_advance;
} ShapedGlyph;

typedef struct {
    int count;  // -1 when the result could not be stored
    ShapedGlyph *glyphs;
} ShapeHashValue;

// A rendered event, for a stretch of its time it looks the same all through
typedef struct {
    long long until;        // the stretch's end; LLONG_MIN when nothing is kept
    bool rendered;
    ASS_Image *imgs;        // before collisions move them; held
    int top, height, left, width;
    int detect_collisions;
    int shift_direction;
} EventHashValue;

typedef struct {
    bool valid;
    ASS_Outline outline[2];
    ASS_Rect cbox;  // bounding box of all control points
    int advance;    // 26.6, advance distance to the next outline in line
    int asc, desc;  // ascender/descender
} OutlineHashValue;

// a block's override tags parsed out of its text, see ass_parse.c
typedef struct {
    struct parsed_tag *tags;
    struct tag_arg *args;
    uint32_t n_tags;    // the block's own, first; the rest belong to its \t tags
    bool ok;
} ParsedTags;

// Create definitions for bitmap, outline and composite hash keys
#define CREATE_STRUCT_DEFINITIONS
#include "ass_cache_template.h"

// Type-specific function pointers
typedef ass_hashcode (*HashFunction)(void *key, ass_hashcode hval);
typedef bool (*HashCompare)(void *a, void *b);
typedef bool (*CacheKeyMove)(void *dst, void *src);
typedef size_t (*CacheValueConstructor)(void *key, void *value, void *priv);
typedef void (*CacheDestructor)(void *key_or_value);

// cache hash keys

// ownership of members of the types in the union is documented in ass_cache_template.h
typedef struct outline_hash_key {
    enum {
        OUTLINE_GLYPH,
        OUTLINE_DRAWING,
        OUTLINE_BORDER,
        OUTLINE_BOX,
    } type;
    union {
        GlyphHashKey glyph;
        DrawingHashKey drawing;
        BorderHashKey border;
    } u;
} OutlineHashKey;

enum {
    FILTER_BORDER_STYLE_3 = 0x01,
    FILTER_NONZERO_BORDER = 0x02,
    FILTER_NONZERO_SHADOW = 0x04,
    FILTER_FILL_IN_SHADOW = 0x08,
    FILTER_FILL_IN_BORDER = 0x10,
};

// ass_cache_get() takes ownership of the bitmaps array and either frees it
// or persists it in the item key; individual bitmaps in the array behave
// as documented in ass_cache_template.h
typedef struct {
    FilterDesc filter;
    size_t bitmap_count;
    BitmapRef *bitmaps;
} CompositeHashKey;

typedef struct
{
    HashFunction hash_func;
    HashCompare compare_func;
    CacheKeyMove key_move_func;
    CacheValueConstructor construct_func;
    CacheDestructor key_destruct_func;
    CacheDestructor value_destruct_func;    // optional
    size_t key_size;
    size_t value_size;
} CacheDesc;

// One thread's use of the caches: the items it used first this frame, which
// ass_cache_flush() moves to the back of their caches' eviction order.
typedef struct {
    struct cache_item *recent;
    int64_t wait_us;    // spent waiting for items other threads were constructing
} CacheClient;

// Lookups may run on several threads at once, each with its own client.
// ass_cache_flush(), ass_cache_cut() and ass_cache_empty() may not overlap them.
Cache *ass_cache_create(const CacheDesc *desc);
void *ass_cache_get(Cache *cache, CacheClient *client, void *key, void *priv);
void *ass_cache_peek(Cache *cache, CacheClient *client, void *key);
void *ass_cache_key(void *value);
void ass_cache_inc_ref(void *value);
void ass_cache_dec_ref(void *value);
// Counts as a lookup of a value held from an earlier frame.
void ass_cache_use(CacheClient *client, void *value);
void ass_cache_flush(CacheClient *client);
void ass_cache_cut(Cache *cache, size_t max_size);
// Like ass_cache_cut(), for the items no lookup used in the last `frames` frames.
void ass_cache_cut_unused(Cache *cache, unsigned frames);
// Remembers evicted items' hashes, so ass_cache_take_returned() can tell how
// many bytes of them lookups made again since it was last called.
bool ass_cache_watch_returns(Cache *cache, unsigned slots_log2);
size_t ass_cache_take_returned(Cache *cache);
void ass_cache_empty(Cache *cache);
void ass_cache_done(Cache *cache);
Cache *ass_font_cache_create(void);
Cache *ass_outline_cache_create(void);
Cache *ass_face_size_metrics_cache_create(void);
Cache *ass_glyph_metrics_cache_create(void);
Cache *ass_shape_cache_create(void);
Cache *ass_bitmap_cache_create(void);
Cache *ass_composite_cache_create(void);
Cache *ass_event_cache_create(void);
Cache *ass_tags_cache_create(void);

#endif                          /* LIBASS_CACHE_H */
