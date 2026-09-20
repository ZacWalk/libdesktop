// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The CoreText text host, macOS: CoreText lays text out and rasterises glyphs, and CoreFoundation names
// families, behind the text seam (text_host.h). The host's state is one block from the caller's allocator, its scratch
// an arena over the same; what CoreFoundation makes is released by the call that made it, or by destroy. A fenced file
// of libdesktop::draw_native.

#include "libdesktop/draw/text_coretext.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	CORETEXT_FACE_CAP = 256
};

typedef struct coretext_face
{
	CTFontRef font;
	int32_t line_height;
	int32_t baseline;
} coretext_face;

typedef struct coretext_host
{
	const dd_allocator* alloc;              /* the state's and the scratch's */
	coretext_face faces[CORETEXT_FACE_CAP]; /* a draw_face is an index plus one: zero is none */
	uint32_t face_count;
	CTFontDescriptorRef icon_descriptor; /* set when the icon font was registered from bytes */
	CFStringRef icon_family;             /* set when an icon font is registered */
	CGColorSpaceRef gray_space;          /* device grey colour space, reused across glyph rasters */
	dd_arena scratch;                    /* growable; each call restores it before it returns */
} coretext_host;

/* UTF-16 index to UTF-8 byte offset: n16 + 1 entries, the last being the text's length. */
typedef struct coretext_map
{
	uint32_t* to8;
	size_t n16;
} coretext_map;

typedef struct coretext_line_metric
{
	int32_t width;
	int32_t ascent;
	int32_t height;
	int32_t y;
} coretext_line_metric;

typedef struct coretext_generic
{
	dd_string kind;
	dd_string family;
} coretext_generic;

static const coretext_generic coretext_generics[] = {
	{DD_STR("serif"), DD_STR("Times New Roman")},    {DD_STR("sans-serif"), DD_STR("Helvetica Neue")},
	{DD_STR("system-ui"), DD_STR("Helvetica Neue")}, {DD_STR("monospace"), DD_STR("Menlo")},
	{DD_STR("cursive"), DD_STR("Apple Chancery")},   {DD_STR("fantasy"), DD_STR("Papyrus")},
	{DD_STR("emoji"), DD_STR("Apple Color Emoji")},  {DD_STR("math"), DD_STR("STIX Two Math")},
};

static coretext_host* coretext_state(void* ctx)
{
	LD_CHECK(ctx != NULL);
	return (coretext_host*)ctx;
}

static int32_t coretext_max_i32(int32_t a, int32_t b)
{
	return a > b ? a : b;
}

static int32_t coretext_clamp_i32(int32_t value, int32_t low, int32_t high)
{
	if (value < low)
	{
		return low;
	}
	return value > high ? high : value;
}

static int32_t coretext_ceil_i32(double value)
{
	return (int32_t)ceil(value);
}

static int32_t coretext_round_i32(double value)
{
	return (int32_t)lround(value);
}

/* A box extent is set when it is positive and not INT32_MAX, which measurement asks for as no limit. */
static bool coretext_is_box(int32_t extent)
{
	return extent > 0 && extent != INT32_MAX;
}

static int32_t coretext_align_offset(draw_text_align align, int32_t box, int32_t line)
{
	if (line >= box)
	{
		return 0;
	}
	switch (align)
	{
	case DRAW_ALIGN_CENTRE: return (box - line) / 2;
	case DRAW_ALIGN_RIGHT: return box - line;
	case DRAW_ALIGN_LEFT: return 0;
	}
	return 0;
}

/* The code point at byte at of text and its length in bytes; false where the bytes are not UTF-8. */
static bool coretext_utf8_next(dd_string text, size_t at, uint32_t* cp, size_t* len)
{
	const uint8_t lead = text.p[at];
	uint32_t value = lead;
	size_t n = 1;
	if (lead >= 0xF0 && lead <= 0xF7)
	{
		n = 4;
		value = lead & 0x07u;
	}
	else if (lead >= 0xE0 && lead <= 0xEF)
	{
		n = 3;
		value = lead & 0x0Fu;
	}
	else if (lead >= 0xC2 && lead <= 0xDF)
	{
		n = 2;
		value = lead & 0x1Fu;
	}
	else if (lead >= 0x80)
	{
		return false;
	}
	if (n > text.len - at)
	{
		return false;
	}
	for (size_t k = 1; k < n; ++k)
	{
		const uint8_t cont = text.p[at + k];
		if ((cont & 0xC0u) != 0x80u)
		{
			return false;
		}
		value = (value << 6) | (cont & 0x3Fu);
	}
	*cp = value;
	*len = n;
	return true;
}

/* Builds the map of text, whose UTF-16 length is n16, into the scratch arena. */
static dd_status coretext_map_build(coretext_host* host, dd_string text, size_t n16, coretext_map* map)
{
	uint32_t* to8 = dd_arena_array(&host->scratch, n16 + 1, sizeof *to8, _Alignof(uint32_t));
	size_t at = 0;
	size_t units = 0;
	if (to8 == NULL)
	{
		return DD_NO_MEMORY;
	}
	while (at < text.len)
	{
		uint32_t cp = 0;
		size_t n = 0;
		if (!coretext_utf8_next(text, at, &cp, &n))
		{
			return DD_INVALID_ARGUMENT;
		}
		const size_t width = cp > 0xFFFFu ? 2 : 1;
		if (width > n16 - units)
		{
			return DD_INVALID_ARGUMENT;
		}
		to8[units] = (uint32_t)at;
		if (width == 2)
		{
			to8[units + 1] = (uint32_t)at;
		}
		units += width;
		at += n;
	}
	if (units != n16)
	{
		return DD_INVALID_ARGUMENT;
	}
	to8[n16] = (uint32_t)text.len;
	map->to8 = to8;
	map->n16 = n16;
	return DD_OK;
}

/* The UTF-16 index of the first unit at or after UTF-8 byte offset byte. */
static size_t coretext_map_unit(const coretext_map* map, uint32_t byte)
{
	size_t low = 0;
	size_t high = map->n16;
	while (low < high)
	{
		const size_t mid = low + (high - low) / 2;
		if (map->to8[mid] < byte)
		{
			low = mid + 1;
		}
		else
		{
			high = mid;
		}
	}
	return low;
}

/* A CoreText index, clamped to the text's UTF-16 range. */
static size_t coretext_unit_index(CFIndex index, size_t n16)
{
	if (index <= 0)
	{
		return 0;
	}
	return (size_t)index < n16 ? (size_t)index : n16;
}

static bool coretext_is_hard_break(UniChar unit)
{
	return unit == 0x000Au || unit == 0x000Du || unit == 0x2029u;
}

/* Whether the line holding units [begin, end) ends a paragraph or the text. */
static bool coretext_ends_paragraph(CFStringRef str, size_t begin, size_t end, size_t n16)
{
	if (end == n16)
	{
		return true;
	}
	return end > begin && coretext_is_hard_break(CFStringGetCharacterAtIndex(str, (CFIndex)(end - 1)));
}

static CFStringRef coretext_string_create(dd_string text)
{
	return CFStringCreateWithBytes(kCFAllocatorDefault, text.p, (CFIndex)text.len, kCFStringEncodingUTF8, false);
}

/* Writes text as UTF-8 into out when it fits; *len is its length either way. */
static dd_status coretext_write_utf8(CFStringRef text, dd_slice_u8 out, size_t* len)
{
	const CFRange whole = CFRangeMake(0, CFStringGetLength(text));
	CFIndex used = 0;
	CFStringGetBytes(text, whole, kCFStringEncodingUTF8, 0, false, NULL, 0, &used);
	*len = (size_t)used;
	if (*len > out.len)
	{
		return DD_TOO_SMALL;
	}
	if (used != 0)
	{
		CFStringGetBytes(text, whole, kCFStringEncodingUTF8, 0, false, out.p, (CFIndex)out.len, &used);
	}
	return DD_OK;
}

/* The installed family whose name equals name without regard to case, retained for the caller, or null. */
static CFStringRef coretext_copy_installed_family(CFStringRef name)
{
	CFStringRef found = NULL;
	CFArrayRef families = CTFontManagerCopyAvailableFontFamilyNames();
	if (families == NULL)
	{
		return NULL;
	}
	const CFIndex count = CFArrayGetCount(families);
	for (CFIndex k = 0; k < count && found == NULL; ++k)
	{
		const CFStringRef candidate = (CFStringRef)CFArrayGetValueAtIndex(families, k);
		if (CFStringCompare(candidate, name, kCFCompareCaseInsensitive) == kCFCompareEqualTo)
		{
			found = (CFStringRef)CFRetain(candidate);
		}
	}
	CFRelease(families);
	return found;
}

/* A CSS weight from 100 to 900 on CoreText's weight trait, which runs from -1 to 1. */
static CGFloat coretext_ct_weight(int32_t weight)
{
	if (weight <= 100)
	{
		return -0.8;
	}
	if (weight <= 200)
	{
		return -0.6;
	}
	if (weight <= 300)
	{
		return -0.4;
	}
	if (weight <= 400)
	{
		return 0.0;
	}
	if (weight <= 500)
	{
		return 0.23;
	}
	if (weight <= 600)
	{
		return 0.3;
	}
	if (weight <= 700)
	{
		return 0.4;
	}
	if (weight <= 800)
	{
		return 0.56;
	}
	return 0.62;
}

/* A font of family with the weight and italic traits, or null when CoreText cannot make one. Owned by the caller. */
static CTFontRef coretext_create_traited_font(CFStringRef family, CGFloat size, int32_t weight, bool italic)
{
	CTFontRef font = NULL;
	CFMutableDictionaryRef traits = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
	                                                          &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef attributes = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	                                                              &kCFTypeDictionaryKeyCallBacks,
	                                                              &kCFTypeDictionaryValueCallBacks);
	if (traits != NULL && attributes != NULL)
	{
		if (weight != 400)
		{
			CGFloat css = coretext_ct_weight(weight);
			CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberCGFloatType, &css);
			if (value != NULL)
			{
				CFDictionarySetValue(traits, kCTFontWeightTrait, value);
				CFRelease(value);
			}
		}
		if (italic)
		{
			const int32_t bits = (int32_t)kCTFontTraitItalic;
			CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &bits);
			if (value != NULL)
			{
				CFDictionarySetValue(traits, kCTFontSymbolicTrait, value);
				CFRelease(value);
			}
		}
		CFDictionarySetValue(attributes, kCTFontFamilyNameAttribute, family);
		CFDictionarySetValue(attributes, kCTFontTraitsAttribute, traits);
		const CTFontDescriptorRef descriptor = CTFontDescriptorCreateWithAttributes(attributes);
		if (descriptor != NULL)
		{
			font = CTFontCreateWithFontDescriptor(descriptor, size, NULL);
			CFRelease(descriptor);
		}
	}
	if (attributes != NULL)
	{
		CFRelease(attributes);
	}
	if (traits != NULL)
	{
		CFRelease(traits);
	}
	return font;
}

/* A font of family (null: the system UI font) at size, with the weight and italic traits. Owned by the caller. */
static CTFontRef coretext_create_font(CFStringRef family, CGFloat size, int32_t weight, bool italic)
{
	CTFontRef font = NULL;
	if (family != NULL)
	{
		if (weight != 400 || italic)
		{
			font = coretext_create_traited_font(family, size, weight, italic);
		}
		if (font == NULL)
		{
			font = CTFontCreateWithName(family, size, NULL);
		}
	}
	if (font == NULL)
	{
		font = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, NULL);
	}
	return font;
}

/* The font a descriptor names: the icon font's descriptor where family is the icon family, else a font of family. */
static CTFontRef coretext_font_for(const coretext_host* host, CFStringRef family, CGFloat size, int32_t weight,
                                   bool italic)
{
	if (family != NULL && host->icon_descriptor != NULL && host->icon_family != NULL &&
	    CFStringCompare(family, host->icon_family, kCFCompareCaseInsensitive) == kCFCompareEqualTo)
	{
		return CTFontCreateWithFontDescriptor(host->icon_descriptor, size, NULL);
	}
	return coretext_create_font(family, size, weight, italic);
}

/* The face metrics of a font: its line height, and its baseline from the top of a line. */
static void coretext_font_metrics(CTFontRef font, int32_t* line_height, int32_t* baseline)
{
	const CGFloat ascent = CTFontGetAscent(font);
	const CGFloat descent = CTFontGetDescent(font);
	const CGFloat leading = CTFontGetLeading(font);
	const int32_t base = coretext_max_i32(1, coretext_ceil_i32(ascent + leading * 0.5));
	*baseline = base;
	*line_height = coretext_max_i32(base + 1, coretext_ceil_i32(ascent + descent + leading));
}

static bool coretext_same_font(CTFontRef a, CTFontRef b)
{
	if (a == b)
	{
		return true;
	}
	if (CTFontGetSize(a) != CTFontGetSize(b))
	{
		return false;
	}
	const CGAffineTransform ma = CTFontGetMatrix(a);
	const CGAffineTransform mb = CTFontGetMatrix(b);
	if (ma.a != mb.a || ma.b != mb.b || ma.c != mb.c || ma.d != mb.d || ma.tx != mb.tx || ma.ty != mb.ty)
	{
		return false;
	}
	CFStringRef name_a = CTFontCopyPostScriptName(a);
	CFStringRef name_b = CTFontCopyPostScriptName(b);
	const bool same = name_a != NULL && name_b != NULL && CFEqual(name_a, name_b);
	if (name_a != NULL)
	{
		CFRelease(name_a);
	}
	if (name_b != NULL)
	{
		CFRelease(name_b);
	}
	return same;
}

/* The face of font: an existing one that holds the same font, else a new entry that retains it. CoreText may return a
   new object for a face it has already given, so faces are matched by content. */
static dd_status coretext_intern_face(coretext_host* host, CTFontRef font, draw_face* out)
{
	for (uint32_t k = 0; k < host->face_count; ++k)
	{
		if (coretext_same_font(host->faces[k].font, font))
		{
			*out = k + 1;
			return DD_OK;
		}
	}
	if (host->face_count == CORETEXT_FACE_CAP)
	{
		return DD_LIMIT;
	}
	coretext_face* face = &host->faces[host->face_count];
	face->font = (CTFontRef)CFRetain(font);
	coretext_font_metrics(font, &face->line_height, &face->baseline);
	++host->face_count;
	*out = host->face_count;
	return DD_OK;
}

static draw_face coretext_face_open(void* ctx, const draw_face_desc* desc)
{
	coretext_host* host = coretext_state(ctx);
	if (desc == NULL)
	{
		return 0;
	}
	CFStringRef family = desc->family.len != 0 ? coretext_string_create(desc->family) : NULL;
	const CGFloat size = desc->size >= 1.0f ? (CGFloat)desc->size : 1.0;
	CTFontRef font = coretext_font_for(host, family, size, desc->weight, desc->italic);
	if (font != NULL && desc->cell_size)
	{
		/* The cell's height is the line height, so the em size is scaled until the line height is that. */
		int32_t line_height = 0;
		int32_t baseline = 0;
		coretext_font_metrics(font, &line_height, &baseline);
		if ((float)line_height != desc->size)
		{
			const double em = round((double)size * (double)size / (double)line_height);
			CFRelease(font);
			font = coretext_font_for(host, family, em >= 1.0 ? (CGFloat)em : 1.0, desc->weight, desc->italic);
		}
	}
	draw_face face = 0;
	if (font != NULL && coretext_intern_face(host, font, &face) != DD_OK)
	{
		face = 0;
	}
	if (font != NULL)
	{
		CFRelease(font);
	}
	if (family != NULL)
	{
		CFRelease(family);
	}
	return face;
}

static dd_status coretext_face_metrics(void* ctx, draw_face face, draw_face_metrics* out)
{
	const coretext_host* host = coretext_state(ctx);
	if (out == NULL || face == 0 || face > host->face_count)
	{
		return DD_INVALID_ARGUMENT;
	}
	out->line_height = host->faces[face - 1].line_height;
	out->baseline = host->faces[face - 1].baseline;
	return DD_OK;
}

static bool coretext_spans_cover(draw_text_span_view spans, size_t len)
{
	if (spans.len == 0 || spans.p == NULL)
	{
		return false;
	}
	size_t at = 0;
	for (size_t k = 0; k < spans.len; ++k)
	{
		const draw_text_span* span = &spans.p[k];
		if ((size_t)span->begin != at || span->end < span->begin)
		{
			return false;
		}
		at = span->end;
	}
	return at == len;
}

/* Breaks the typeset text into lines as break_lines does, appending each CTLine to lines, which retains it. */
static void coretext_break_lines(CTTypesetterRef typesetter, size_t n16, double wrap_width, CFMutableArrayRef lines)
{
	const CFIndex total = (CFIndex)n16;
	CFIndex index = 0;
	while (index < total)
	{
		CFIndex count = CTTypesetterSuggestLineBreak(typesetter, index, wrap_width);
		if (count <= 0)
		{
			count = 1;
		}
		if (count > total - index)
		{
			count = total - index;
		}
		const CTLineRef line = CTTypesetterCreateLine(typesetter, CFRangeMake(index, count));
		if (line == NULL)
		{
			return;
		}
		CFArrayAppendValue(lines, line);
		CFRelease(line);
		index += count;
	}
}

/* The metrics of each line, each top below the last, and the layout's natural width and height. */
static void coretext_measure_lines(const coretext_face* base, CFArrayRef lines, coretext_line_metric* metrics,
                                   int32_t* width, int32_t* height)
{
	const size_t count = (size_t)CFArrayGetCount(lines);
	int32_t top = 0;
	int32_t widest = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const CTLineRef line = (CTLineRef)CFArrayGetValueAtIndex(lines, (CFIndex)i);
		CGFloat ascent = 0.0;
		CGFloat descent = 0.0;
		CGFloat leading = 0.0;
		const double line_width = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
		const int32_t ascender = coretext_max_i32(base->baseline, coretext_ceil_i32(ascent + leading * 0.5));
		const int32_t descender = coretext_max_i32(0, coretext_ceil_i32(descent + leading * 0.5));
		const int32_t line_height = coretext_max_i32(base->line_height, ascender + descender);
		metrics[i].width = coretext_ceil_i32(line_width);
		metrics[i].ascent = ascender;
		metrics[i].height = line_height;
		metrics[i].y = top;
		top += line_height;
		widest = coretext_max_i32(widest, metrics[i].width);
	}
	*width = widest;
	*height = top;
}

/* The glyphs all the runs hold: an upper bound on the glyphs a layout emits. */
static size_t coretext_glyph_total(CFArrayRef lines)
{
	size_t total = 0;
	const CFIndex line_count = CFArrayGetCount(lines);
	for (CFIndex i = 0; i < line_count; ++i)
	{
		const CFArrayRef runs = CTLineGetGlyphRuns((CTLineRef)CFArrayGetValueAtIndex(lines, i));
		const CFIndex run_count = runs != NULL ? CFArrayGetCount(runs) : 0;
		for (CFIndex r = 0; r < run_count; ++r)
		{
			const CFIndex count = CTRunGetGlyphCount((CTRunRef)CFArrayGetValueAtIndex(runs, r));
			if (count > 0)
			{
				total += (size_t)count;
			}
		}
	}
	return total;
}

/* The face a run is drawn in: the face of its font attribute, or the span's face where the run has none. */
static dd_status coretext_run_face(coretext_host* host, const draw_text_request* request, const coretext_map* map,
                                   CTRunRef run, CFIndex first, draw_face* out)
{
	const CFDictionaryRef attributes = CTRunGetAttributes(run);
	const void* font = attributes != NULL ? CFDictionaryGetValue(attributes, kCTFontAttributeName) : NULL;
	if (font != NULL)
	{
		return coretext_intern_face(host, (CTFontRef)font, out);
	}
	const size_t byte = map->to8[coretext_unit_index(first, map->n16)];
	for (size_t k = 0; k < request->spans.len; ++k)
	{
		const draw_text_span* span = &request->spans.p[k];
		if (byte >= span->begin && byte < span->end)
		{
			*out = span->face;
			return DD_OK;
		}
	}
	*out = request->spans.p[0].face;
	return DD_OK;
}

/* Appends one line's glyphs in visual order. Trimming follows place_string: a glyph past the box's trailing edge
   is dropped from a line wider than the box. Glyphs with an empty raster are kept: their advances place the rest. */
static dd_status coretext_emit_line(coretext_host* host, const draw_text_request* request, const coretext_map* map,
                                    CTLineRef line, int32_t line_left, int32_t baseline_y, int32_t line_width,
                                    draw_glyph_slice glyphs, size_t* glyph_count)
{
	const bool trim = coretext_is_box(request->width) && line_width > request->width;
	const CFArrayRef runs = CTLineGetGlyphRuns(line);
	const CFIndex run_count = runs != NULL ? CFArrayGetCount(runs) : 0;
	for (CFIndex r = 0; r < run_count; ++r)
	{
		const CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs, r);
		const CFIndex count = CTRunGetGlyphCount(run);
		if (count <= 0)
		{
			continue;
		}
		const size_t n = (size_t)count;
		const dd_arena_mark run_mark = dd_arena_save(&host->scratch);
		CGGlyph* ids = dd_arena_array(&host->scratch, n, sizeof *ids, _Alignof(CGGlyph));
		CGPoint* points = dd_arena_array(&host->scratch, n, sizeof *points, _Alignof(CGPoint));
		CGSize* advances = dd_arena_array(&host->scratch, n, sizeof *advances, _Alignof(CGSize));
		CFIndex* indices = dd_arena_array(&host->scratch, n, sizeof *indices, _Alignof(CFIndex));
		if (ids == NULL || points == NULL || advances == NULL || indices == NULL)
		{
			return DD_NO_MEMORY;
		}
		const CFRange all = CFRangeMake(0, count);
		CTRunGetGlyphs(run, all, ids);
		CTRunGetPositions(run, all, points);
		CTRunGetAdvances(run, all, advances);
		CTRunGetStringIndices(run, all, indices);
		draw_face face = 0;
		const dd_status status = coretext_run_face(host, request, map, run, indices[0], &face);
		if (status != DD_OK)
		{
			return status;
		}
		for (size_t g = 0; g < n; ++g)
		{
			const int32_t pen_end = coretext_ceil_i32(points[g].x + advances[g].width);
			if (trim && pen_end > request->width)
			{
				continue;
			}
			LD_CHECK(*glyph_count < glyphs.len);
			draw_glyph* out = &glyphs.p[*glyph_count];
			out->face = face;
			out->glyph = (uint32_t)ids[g];
			out->cluster = map->to8[coretext_unit_index(indices[g], map->n16)];
			out->x = (float)(line_left + coretext_round_i32(points[g].x));
			out->y = (float)(baseline_y - coretext_round_i32(points[g].y));
			out->advance = (float)advances[g].width;
			++*glyph_count;
		}
		dd_arena_restore(&host->scratch, run_mark);
	}
	return DD_OK;
}

// What a layout holds of CoreFoundation's while it works, released newest first by one close.
typedef struct coretext_layout_refs
{
	CFStringRef str;
	CFMutableAttributedStringRef attr;
	CTTypesetterRef typesetter;
	CFMutableArrayRef lines;
} coretext_layout_refs;

static void coretext_layout_refs_close(coretext_layout_refs* refs)
{
	if (refs->lines != NULL)
	{
		CFRelease(refs->lines);
	}
	if (refs->typesetter != NULL)
	{
		CFRelease(refs->typesetter);
	}
	if (refs->attr != NULL)
	{
		CFRelease(refs->attr);
	}
	if (refs->str != NULL)
	{
		CFRelease(refs->str);
	}
}

static dd_status coretext_layout_work(coretext_host* host, const draw_text_request* request, draw_layout_out* out,
                                      coretext_layout_refs* refs)
{
	const coretext_face* base = &host->faces[request->spans.p[0].face - 1];
	coretext_map map = {NULL, 0};
	coretext_line_metric* metrics = NULL;
	draw_glyph* glyphs = NULL;
	draw_line* line_out = NULL;
	double wrap_width = 1.0e9;
	size_t n16 = 0;
	size_t line_count = 0;
	size_t glyph_bound = 0;
	size_t glyph_count = 0;
	size_t kept = 0;
	int32_t width = 0;
	int32_t height = 0;
	int32_t top_offset = 0;
	bool overflows = false;
	dd_status status = DD_OK;

	refs->str = coretext_string_create(request->text);
	if (refs->str == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	n16 = (size_t)CFStringGetLength(refs->str);
	status = coretext_map_build(host, request->text, n16, &map);
	if (status != DD_OK)
	{
		return status;
	}

	refs->attr = CFAttributedStringCreateMutable(kCFAllocatorDefault, 0);
	if (refs->attr == NULL)
	{
		return DD_NO_MEMORY;
	}
	CFAttributedStringReplaceString(refs->attr, CFRangeMake(0, 0), refs->str);
	for (size_t k = 0; k < request->spans.len; ++k)
	{
		const draw_text_span* span = &request->spans.p[k];
		const size_t first = coretext_map_unit(&map, span->begin);
		const size_t last = coretext_map_unit(&map, span->end);
		if (last > first)
		{
			CFAttributedStringSetAttribute(refs->attr, CFRangeMake((CFIndex)first, (CFIndex)(last - first)),
			                               kCTFontAttributeName, host->faces[span->face - 1].font);
		}
	}

	refs->typesetter = CTTypesetterCreateWithAttributedString(refs->attr);
	if (refs->typesetter == NULL)
	{
		return DD_IO;
	}
	refs->lines = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
	if (refs->lines == NULL)
	{
		return DD_NO_MEMORY;
	}
	/* Without wrap, break_lines' width of 1e9 stands, as it does for single-line styles. */
	if (request->wrap && coretext_is_box(request->width))
	{
		wrap_width = (double)request->width;
	}
	coretext_break_lines(refs->typesetter, n16, wrap_width, refs->lines);
	line_count = (size_t)CFArrayGetCount(refs->lines);
	if (line_count == 0)
	{
		return DD_IO;
	}

	glyph_bound = coretext_glyph_total(refs->lines);
	metrics = dd_arena_array(&host->scratch, line_count, sizeof *metrics, _Alignof(coretext_line_metric));
	glyphs = dd_arena_array(&host->scratch, glyph_bound + 1, sizeof *glyphs, _Alignof(draw_glyph));
	line_out = dd_arena_array(&host->scratch, line_count, sizeof *line_out, _Alignof(draw_line));
	if (metrics == NULL || glyphs == NULL || line_out == NULL)
	{
		return DD_NO_MEMORY;
	}
	coretext_measure_lines(base, refs->lines, metrics, &width, &height);
	if (coretext_is_box(request->height))
	{
		overflows = height > request->height;
		if (height < request->height)
		{
			top_offset = (request->height - height) / 2;
		}
	}

	for (size_t i = 0; i < line_count; ++i)
	{
		const coretext_line_metric* m = &metrics[i];
		if (i > 0 && overflows && m->y + m->height > request->height)
		{
			break;
		}
		const CTLineRef line = (CTLineRef)CFArrayGetValueAtIndex(refs->lines, (CFIndex)i);
		const int32_t line_left = coretext_is_box(request->width)
		                              ? coretext_align_offset(request->align, request->width, m->width)
		                              : 0;
		const int32_t baseline_y = top_offset + m->y + m->ascent;
		const size_t first = glyph_count;
		const CFRange range = CTLineGetStringRange(line);
		draw_line* d = &line_out[kept];
		const draw_glyph_slice room = {glyphs, glyph_bound + 1};
		status = coretext_emit_line(host, request, &map, line, line_left, baseline_y, m->width, room, &glyph_count);
		if (status != DD_OK)
		{
			return status;
		}
		const size_t begin = coretext_unit_index(range.location, n16);
		size_t end = coretext_unit_index(range.location + range.length, n16);
		if (end < begin)
		{
			end = begin;
		}
		d->glyph_first = (uint32_t)first;
		d->glyph_count = (uint32_t)(glyph_count - first);
		d->begin = map.to8[begin];
		d->end = map.to8[end];
		d->top = (float)(top_offset + m->y);
		d->height = (float)m->height;
		d->width = (float)m->width;
		d->paragraph_end = coretext_ends_paragraph(refs->str, begin, end, n16) ? 1u : 0u;
		++kept;
	}

	out->extent.width = width;
	out->extent.height = height;
	out->glyph_count = glyph_count;
	out->line_count = kept;
	if (glyph_count > out->glyphs.len || kept > out->lines.len)
	{
		return DD_TOO_SMALL;
	}
	if (glyph_count != 0)
	{
		memcpy(out->glyphs.p, glyphs, glyph_count * sizeof *glyphs);
	}
	if (kept != 0)
	{
		memcpy(out->lines.p, line_out, kept * sizeof *line_out);
	}

	return DD_OK;
}

static dd_status coretext_layout_text(coretext_host* host, const draw_text_request* request, draw_layout_out* out)
{
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	coretext_layout_refs refs = {NULL, NULL, NULL, NULL};
	const dd_status status = coretext_layout_work(host, request, out, &refs);
	coretext_layout_refs_close(&refs);
	dd_arena_restore(&host->scratch, mark);
	return status;
}

static dd_status coretext_layout(void* ctx, const draw_text_request* request, draw_layout_out* out)
{
	coretext_host* host = coretext_state(ctx);
	if (request == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (request->text.len == 0)
	{
		out->glyph_count = 0;
		out->line_count = 0;
		out->extent.width = 0;
		out->extent.height = 0;
		return DD_OK;
	}
	if (request->text.len > UINT32_MAX || !coretext_spans_cover(request->spans, request->text.len))
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t k = 0; k < request->spans.len; ++k)
	{
		const draw_face face = request->spans.p[k].face;
		if (face == 0 || face > host->face_count)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	return coretext_layout_text(host, request, out);
}

/* CoreText has no line-break iterator here, so word boundaries and the positions after ASCII spaces stand in. */
// What a break search holds of CoreFoundation's while it works, released newest first by one close.
typedef struct coretext_breaks_refs
{
	CFStringRef str;
	CFLocaleRef locale;
	CFStringTokenizerRef tokens;
} coretext_breaks_refs;

static void coretext_breaks_refs_close(coretext_breaks_refs* refs)
{
	if (refs->tokens != NULL)
	{
		CFRelease(refs->tokens);
	}
	if (refs->locale != NULL)
	{
		CFRelease(refs->locale);
	}
	if (refs->str != NULL)
	{
		CFRelease(refs->str);
	}
}

static dd_status coretext_breaks_work(coretext_host* host, dd_string text, dd_slice_u32 out, size_t* count,
                                      coretext_breaks_refs* refs)
{
	coretext_map map = {NULL, 0};
	uint8_t* marks = NULL;
	size_t total = 0;
	size_t k = 0;
	dd_status status = DD_OK;

	if (count == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (text.len == 0)
	{
		*count = 0;
		return DD_OK;
	}
	if (text.len > UINT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	refs->str = coretext_string_create(text);
	if (refs->str == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	status = coretext_map_build(host, text, (size_t)CFStringGetLength(refs->str), &map);
	if (status != DD_OK)
	{
		return status;
	}
	marks = dd_arena_array(&host->scratch, text.len + 1, sizeof *marks, _Alignof(uint8_t));
	if (marks == NULL)
	{
		return DD_NO_MEMORY;
	}
	refs->locale = CFLocaleCopyCurrent();
	if (refs->locale == NULL)
	{
		return DD_IO;
	}
	refs->tokens = CFStringTokenizerCreate(kCFAllocatorDefault, refs->str, CFRangeMake(0, (CFIndex)map.n16),
	                                       kCFStringTokenizerUnitWordBoundary, refs->locale);
	if (refs->tokens == NULL)
	{
		return DD_IO;
	}
	while (CFStringTokenizerAdvanceToNextToken(refs->tokens) != kCFStringTokenizerTokenNone)
	{
		const CFRange token = CFStringTokenizerGetCurrentTokenRange(refs->tokens);
		marks[map.to8[coretext_unit_index(token.location + token.length, map.n16)]] = 1;
	}
	for (size_t b = 0; b < text.len; ++b)
	{
		if (text.p[b] == ' ')
		{
			marks[b + 1] = 1;
		}
	}
	for (size_t b = 1; b < text.len; ++b)
	{
		if (marks[b] != 0)
		{
			++total;
		}
	}
	*count = total;
	if (total > out.len)
	{
		return DD_TOO_SMALL;
	}
	for (size_t b = 1; b < text.len; ++b)
	{
		if (marks[b] != 0)
		{
			out.p[k++] = (uint32_t)b;
		}
	}

	return DD_OK;
}

static dd_status coretext_breaks(void* ctx, dd_string text, dd_slice_u32 out, size_t* count)
{
	coretext_host* host = coretext_state(ctx);
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	coretext_breaks_refs refs = {NULL, NULL, NULL};
	const dd_status status = coretext_breaks_work(host, text, out, count, &refs);
	coretext_breaks_refs_close(&refs);
	dd_arena_restore(&host->scratch, mark);
	return status;
}

static dd_status coretext_glyph(void* ctx, draw_face face, uint32_t glyph, draw_glyph_raster* out)
{
	const coretext_host* host = coretext_state(ctx);
	if (out == NULL || face == 0 || face > host->face_count || glyph > UINT16_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	const CTFontRef font = host->faces[face - 1].font;
	out->left = 0;
	out->top = 0;
	out->width = 0;
	out->height = 0;
	out->format = DRAW_GLYPH_COVERAGE;
	if (glyph == 0)
	{
		return DD_OK;
	}
	const CGGlyph id = (CGGlyph)glyph;
	CGRect bounds = CGRectZero;
	CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationDefault, &id, &bounds, 1);
	if (!(bounds.size.width > 0.0 && bounds.size.height > 0.0))
	{
		return DD_OK;
	}

	const int32_t min_x = (int32_t)floor(bounds.origin.x) - 1;
	const int32_t min_y = (int32_t)floor(bounds.origin.y) - 1;
	const int32_t max_x = (int32_t)ceil(bounds.origin.x + bounds.size.width) + 1;
	const int32_t max_y = (int32_t)ceil(bounds.origin.y + bounds.size.height) + 1;
	const int32_t width = coretext_clamp_i32(max_x - min_x, 1, 512);
	const int32_t height = coretext_clamp_i32(max_y - min_y, 1, 512);
	out->left = min_x;
	out->top = min_y + height;
	out->width = width;
	out->height = height;
	const size_t need = (size_t)width * (size_t)height;
	if (out->pixels.len < need)
	{
		return DD_TOO_SMALL;
	}

	memset(out->pixels.p, 0, need);
	CGContextRef context = CGBitmapContextCreate(out->pixels.p, (size_t)width, (size_t)height, 8, (size_t)width,
	                                             host->gray_space, kCGImageAlphaNone);
	if (context == NULL)
	{
		return DD_IO;
	}
	CGContextSetAllowsAntialiasing(context, true);
	CGContextSetShouldAntialias(context, true);
	CGContextSetAllowsFontSmoothing(context, false);
	CGContextSetGrayFillColor(context, 1.0, 1.0);
	const CGPoint origin = CGPointMake((CGFloat)(-min_x), (CGFloat)(-min_y));
	CTFontDrawGlyphs(font, &id, &origin, 1, context);
	CFRelease(context);
	return DD_OK;
}

static dd_status coretext_installed_family(void* ctx, dd_string name, dd_slice_u8 out, size_t* len)
{
	const coretext_host* host = coretext_state(ctx);
	if (len == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*len = 0;
	if (name.len == 0)
	{
		return DD_OK;
	}
	CFStringRef wanted = coretext_string_create(name);
	if (wanted == NULL)
	{
		return DD_OK;
	}
	if (host->icon_family != NULL &&
	    CFStringCompare(host->icon_family, wanted, kCFCompareCaseInsensitive) == kCFCompareEqualTo)
	{
		CFRelease(wanted);
		return coretext_write_utf8(host->icon_family, out, len);
	}
	const CFStringRef found = coretext_copy_installed_family(wanted);
	CFRelease(wanted);
	if (found == NULL)
	{
		return DD_OK;
	}
	const dd_status status = coretext_write_utf8(found, out, len);
	CFRelease(found);
	return status;
}

static dd_status coretext_generic_family(void* ctx, dd_string generic, dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	if (len == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*len = 0;
	for (size_t k = 0; k < sizeof coretext_generics / sizeof coretext_generics[0]; ++k)
	{
		if (!dd_string_eq(coretext_generics[k].kind, generic))
		{
			continue;
		}
		const dd_string family = coretext_generics[k].family;
		*len = family.len;
		if (family.len > out.len)
		{
			return DD_TOO_SMALL;
		}
		ld_slice_u8_copy(out, dd_string_bytes(family));
		return DD_OK;
	}
	return DD_OK;
}

/* Replaces the icon font; the host takes ownership of both references. */
static void coretext_set_icon(coretext_host* host, CTFontDescriptorRef descriptor, CFStringRef family)
{
	if (host->icon_descriptor != NULL)
	{
		CFRelease(host->icon_descriptor);
	}
	if (host->icon_family != NULL)
	{
		CFRelease(host->icon_family);
	}
	host->icon_descriptor = descriptor;
	host->icon_family = family;
}

static dd_status coretext_icon_font(void* ctx, dd_view_u8 bytes, dd_string family)
{
	coretext_host* host = coretext_state(ctx);
	if (bytes.len != 0)
	{
		/* CFDataCreate copies the bytes, so the host keeps no view of them. */
		CFDataRef data = CFDataCreate(kCFAllocatorDefault, bytes.p, (CFIndex)bytes.len);
		if (data == NULL)
		{
			return DD_NO_MEMORY;
		}
		CFArrayRef descriptors = CTFontManagerCreateFontDescriptorsFromData(data);
		CFRelease(data);
		if (descriptors == NULL)
		{
			return DD_NOT_FOUND;
		}
		if (CFArrayGetCount(descriptors) == 0)
		{
			CFRelease(descriptors);
			return DD_NOT_FOUND;
		}
		const CTFontDescriptorRef descriptor = (CTFontDescriptorRef)CFArrayGetValueAtIndex(descriptors, 0);
		CFRetain(descriptor);
		CFStringRef name = NULL;
		const CFTypeRef attribute = CTFontDescriptorCopyAttribute(descriptor, kCTFontFamilyNameAttribute);
		if (attribute != NULL)
		{
			if (CFGetTypeID(attribute) == CFStringGetTypeID())
			{
				name = (CFStringRef)attribute;
			}
			else
			{
				CFRelease(attribute);
			}
		}
		CFRelease(descriptors);
		coretext_set_icon(host, descriptor, name);
		return DD_OK;
	}

	if (family.len == 0)
	{
		return DD_NOT_FOUND;
	}
	CFStringRef wanted = coretext_string_create(family);
	if (wanted == NULL)
	{
		return DD_NOT_FOUND;
	}
	const CFStringRef found = coretext_copy_installed_family(wanted);
	CFRelease(wanted);
	if (found == NULL)
	{
		return DD_NOT_FOUND;
	}
	coretext_set_icon(host, NULL, found);
	return DD_OK;
}

dd_status draw_coretext_host_create(const dd_allocator* alloc, draw_text_host* host)
{
	if (alloc == NULL || host == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	coretext_host* state = (coretext_host*)dd_alloc(alloc, sizeof(coretext_host));
	if (state == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(state, 0, sizeof *state);
	state->alloc = alloc;
	state->gray_space = CGColorSpaceCreateDeviceGray();
	if (state->gray_space == NULL)
	{
		dd_free(alloc, state, sizeof *state);
		return DD_IO;
	}
	dd_arena_init_growable(&state->scratch, alloc, 0);
	host->ctx = state;
	host->face_open = coretext_face_open;
	host->face_metrics = coretext_face_metrics;
	host->layout = coretext_layout;
	host->breaks = coretext_breaks;
	host->glyph = coretext_glyph;
	host->installed_family = coretext_installed_family;
	host->generic_family = coretext_generic_family;
	host->icon_font = coretext_icon_font;
	return DD_OK;
}

void draw_coretext_host_destroy(draw_text_host* host, const dd_allocator* alloc)
{
	if (host == NULL || host->ctx == NULL)
	{
		return;
	}
	coretext_host* state = (coretext_host*)host->ctx;
	for (uint32_t k = 0; k < state->face_count; ++k)
	{
		if (state->faces[k].font != NULL)
		{
			CFRelease(state->faces[k].font);
		}
	}
	if (state->icon_descriptor != NULL)
	{
		CFRelease(state->icon_descriptor);
	}
	if (state->icon_family != NULL)
	{
		CFRelease(state->icon_family);
	}
	if (state->gray_space != NULL)
	{
		CGColorSpaceRelease(state->gray_space);
	}
	dd_arena_free(&state->scratch);
	LD_CHECK(state->alloc == alloc);
	dd_free(alloc, state, sizeof *state);
	*host = (draw_text_host){0};
}
