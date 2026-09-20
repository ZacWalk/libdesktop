// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Pango text host, Linux: Pango lays text out, FreeType rasterises glyphs and fontconfig names families.
// Lines are placed as the Windows engine places them: centred in their box, glyphs crossing its trailing edge trimmed,
// and nothing ellipsised. The host keeps no layout between calls; a face it opens lives until it is destroyed. Its
// state is one block from the caller's allocator, its scratch an arena over the same; what Pango, FreeType and
// fontconfig allocate is theirs. A fenced file of libdesktop::draw_native.

#include "libdesktop/draw/text_pango.h"

#include <fontconfig/fontconfig.h>
#include <fontconfig/fcfreetype.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <glib.h>
#include <glib/gstdio.h>
#include <pango/pango.h>
#include <pango/pango-break.h>
#include <pango/pangofc-font.h>
#include <pango/pangofc-fontmap.h>
#include <pango/pangoft2.h>

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum
{
	DRAW_PANGO_MAX_FACES = 512,
	DRAW_PANGO_MAX_FAMILY = 256,
	DRAW_PANGO_MAX_PATH = 4096,
	DRAW_PANGO_MAX_PIXELS = INT_MAX / PANGO_SCALE, // the largest size or width Pango's units hold
};

/* ---- Private icon selection --------------------------------------------------------------------------------- */

typedef struct draw_pango_icon_set
{
	PangoFontset parent;
	PangoFont* icon;
	PangoFontset* fallback;
	PangoLanguage* language;
} draw_pango_icon_set;
typedef struct draw_pango_icon_set_class
{
	PangoFontsetClass parent;
} draw_pango_icon_set_class;
typedef draw_pango_icon_set DrawPangoIconSet;
typedef draw_pango_icon_set_class DrawPangoIconSetClass;
static GType draw_pango_icon_set_get_type(void);
G_DEFINE_TYPE(DrawPangoIconSet, draw_pango_icon_set, PANGO_TYPE_FONTSET)

static PangoFont* draw_pango_icon_set_font(PangoFontset* fontset, guint ch)
{
	draw_pango_icon_set* set = (draw_pango_icon_set*)fontset;
	if (pango_font_has_char(set->icon, ch) || set->fallback == NULL)
	{
		return g_object_ref(set->icon);
	}
	return pango_fontset_get_font(set->fallback, ch);
}

static PangoLanguage* draw_pango_icon_set_language(PangoFontset* fontset)
{
	return ((draw_pango_icon_set*)fontset)->language;
}

typedef struct draw_pango_visit
{
	PangoFontset* set;
	PangoFontsetForeachFunc func;
	gpointer data;
} draw_pango_visit;

static gboolean draw_pango_icon_set_next(PangoFontset* fallback, PangoFont* font, gpointer data)
{
	(void)fallback;
	draw_pango_visit* visit = data;
	return visit->func(visit->set, font, visit->data);
}

static void draw_pango_icon_set_each(PangoFontset* fontset, PangoFontsetForeachFunc func, gpointer data)
{
	draw_pango_icon_set* set = (draw_pango_icon_set*)fontset;
	if (!func(fontset, set->icon, data) && set->fallback != NULL)
	{
		draw_pango_visit visit = {fontset, func, data};
		pango_fontset_foreach(set->fallback, draw_pango_icon_set_next, &visit);
	}
}

static void draw_pango_icon_set_free(GObject* object)
{
	draw_pango_icon_set* set = (draw_pango_icon_set*)object;
	g_object_unref(set->icon);
	g_clear_object(&set->fallback);
	G_OBJECT_CLASS(draw_pango_icon_set_parent_class)->finalize(object);
}

static void draw_pango_icon_set_class_init(DrawPangoIconSetClass* cls)
{
	PangoFontsetClass* fonts = &cls->parent;
	fonts->get_font = draw_pango_icon_set_font;
	fonts->get_language = draw_pango_icon_set_language;
	fonts->foreach = draw_pango_icon_set_each;
	G_OBJECT_CLASS(cls)->finalize = draw_pango_icon_set_free;
}

static void draw_pango_icon_set_init(DrawPangoIconSet* set)
{
	(void)set;
}

typedef struct draw_pango_icon_map
{
	PangoFontMap parent;
	PangoFontMap* ordinary;
	PangoFontMap* icon;
	guint revision;
} draw_pango_icon_map;
typedef struct draw_pango_icon_map_class
{
	PangoFontMapClass parent;
} draw_pango_icon_map_class;
typedef draw_pango_icon_map DrawPangoIconMap;
typedef draw_pango_icon_map_class DrawPangoIconMapClass;
static GType draw_pango_icon_map_get_type(void);
G_DEFINE_TYPE(DrawPangoIconMap, draw_pango_icon_map, PANGO_TYPE_FONT_MAP)

static const FcChar8* draw_pango_pattern_family(FcPattern* pattern, const FcChar8* name)
{
	FcChar8* family = NULL;
	for (int i = 0; pattern != NULL && FcPatternGetString(pattern, FC_FAMILY, i, &family) == FcResultMatch; ++i)
	{
		if (FcStrCmpIgnoreCase(family, name) == 0)
		{
			return family;
		}
	}
	return NULL;
}

static const FcChar8* draw_pango_icon_family(FcConfig* config, const FcChar8* name)
{
	FcFontSet* fonts = FcConfigGetFonts(config, FcSetApplication);
	for (int i = 0; fonts != NULL && i < fonts->nfont; ++i)
	{
		const FcChar8* family = draw_pango_pattern_family(fonts->fonts[i], name);
		if (family != NULL)
		{
			return family;
		}
	}
	return NULL;
}

static FcConfig* draw_pango_icon_config(const draw_pango_icon_map* map)
{
	return pango_fc_font_map_get_config(PANGO_FC_FONT_MAP(map->icon));
}

static const FcChar8* draw_pango_desc_icon_family(const draw_pango_icon_map* map, const PangoFontDescription* desc)
{
	const char* name = desc != NULL ? pango_font_description_get_family(desc) : NULL;
	if (name == NULL)
	{
		return NULL;
	}
	const char* comma = strchr(name, ',');
	if (comma == NULL)
	{
		return draw_pango_icon_family(draw_pango_icon_config(map), (const FcChar8*)name);
	}
	// face_open can append ordinary fallback families after the requested family.
	char primary[DRAW_PANGO_MAX_FAMILY];
	const size_t len = (size_t)(comma - name);
	if (len >= sizeof primary)
	{
		return NULL;
	}
	memcpy(primary, name, len);
	primary[len] = '\0';
	return draw_pango_icon_family(draw_pango_icon_config(map), (const FcChar8*)primary);
}

static PangoFont* draw_pango_icon_load(draw_pango_icon_map* map, PangoContext* context,
                                       const PangoFontDescription* desc)
{
	const FcChar8* family = draw_pango_desc_icon_family(map, desc);
	if (family == NULL)
	{
		return NULL;
	}

	PangoFontDescription* only_icon = NULL;
	if (strchr(pango_font_description_get_family(desc), ',') != NULL)
	{
		only_icon = pango_font_description_copy(desc);
		pango_font_description_set_family(only_icon, (const char*)family);
	}
	PangoFont* font = pango_font_map_load_font(map->icon, context, only_icon != NULL ? only_icon : desc);
	if (only_icon != NULL)
	{
		pango_font_description_free(only_icon);
	}
	if (font != NULL && (!PANGO_IS_FC_FONT(font) ||
	                     draw_pango_pattern_family(pango_fc_font_get_pattern(PANGO_FC_FONT(font)), family) == NULL))
	{
		g_clear_object(&font);
	}
	return font;
}

static PangoFont* draw_pango_icon_map_font(PangoFontMap* fontmap, PangoContext* context,
                                           const PangoFontDescription* desc)
{
	draw_pango_icon_map* map = (draw_pango_icon_map*)fontmap;
	PangoFont* icon = draw_pango_icon_load(map, context, desc);
	return icon != NULL ? icon : pango_font_map_load_font(map->ordinary, context, desc);
}

static PangoFontset* draw_pango_icon_map_set(PangoFontMap* fontmap, PangoContext* context,
                                             const PangoFontDescription* desc, PangoLanguage* language)
{
	draw_pango_icon_map* map = (draw_pango_icon_map*)fontmap;
	PangoFontset* ordinary = pango_font_map_load_fontset(map->ordinary, context, desc, language);
	PangoFont* icon = draw_pango_icon_load(map, context, desc);
	if (icon == NULL)
	{
		return ordinary;
	}
	draw_pango_icon_set* set = g_object_new(draw_pango_icon_set_get_type(), NULL);
	set->icon = icon;
	set->fallback = ordinary;
	set->language = language;
	return &set->parent;
}

static void draw_pango_icon_map_families(PangoFontMap* fontmap, PangoFontFamily*** families, int* count)
{
	draw_pango_icon_map* map = (draw_pango_icon_map*)fontmap;
	pango_font_map_list_families(map->ordinary, families, count);
}

static guint draw_pango_icon_map_serial(PangoFontMap* fontmap)
{
	draw_pango_icon_map* map = (draw_pango_icon_map*)fontmap;
	return pango_font_map_get_serial(map->ordinary) + map->revision;
}

static void draw_pango_icon_map_drop(PangoFontMap* icon)
{
	// Drop the private config reference even if Pango still holds the map.
	pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(icon), NULL);
	g_object_unref(icon);
}

static void draw_pango_icon_map_free(GObject* object)
{
	draw_pango_icon_map* map = (draw_pango_icon_map*)object;
	draw_pango_icon_map_drop(map->icon);
	g_object_unref(map->ordinary);
	G_OBJECT_CLASS(draw_pango_icon_map_parent_class)->finalize(object);
}

static void draw_pango_icon_map_class_init(DrawPangoIconMapClass* cls)
{
	PangoFontMapClass* map = &cls->parent;
	map->load_font = draw_pango_icon_map_font;
	map->load_fontset = draw_pango_icon_map_set;
	map->list_families = draw_pango_icon_map_families;
	map->get_serial = draw_pango_icon_map_serial;
	G_OBJECT_CLASS(cls)->finalize = draw_pango_icon_map_free;
}

static void draw_pango_icon_map_init(DrawPangoIconMap* map)
{
	(void)map;
}

// A face the host opened, or a fallback face a layout drew a run in. The raster fields are what fontconfig's pattern
// for the font says.
typedef struct draw_pango_face
{
	PangoFont* font;            // a reference the face holds
	PangoFontDescription* desc; // the description it was opened from; null for a fallback face
	int32_t line_height;        // pixels
	int32_t baseline;           // pixels, from a line's top
	FT_Face ft;                 // the font's file, for rasterising; null where the font has no file
	FT_F26Dot6 size;            // the pixel size, in 26.6
	FT_Int32 load_flags;
	FT_Render_Mode render_mode;
	bool embolden;
	bool transformed;
	bool icon;
	FT_Matrix matrix;
} draw_pango_face;

typedef struct draw_pango_state
{
	const dd_allocator* alloc; // the state's and the scratch's
	FT_Library ft;
	PangoFontMap* font_map;
	PangoContext* context;
	draw_pango_icon_map* icons;
	PangoContext* icon_context;
	dd_arena scratch; // the log attributes of a breaks call, restored when it returns
	size_t face_count;
	draw_pango_face faces[DRAW_PANGO_MAX_FACES]; // face n is faces[n - 1]
} draw_pango_state;

// A layout's geometry in Pango units, as the layout is placed.
typedef struct draw_pango_geometry
{
	int64_t box_w;  // the width lines align within and are trimmed at; zero where there is none
	int64_t box_h;  // the height the lines are placed in; zero where there is none
	bool overflows; // the layout is taller than its box
	int64_t top;    // where the first line sits
	draw_text_align align;
} draw_pango_geometry;

// A pass over a laid-out layout. The first pass counts what the layout needs; the second writes it into storage that
// the count showed fits. Both run the same code, so they cannot disagree.
typedef struct draw_pango_pass
{
	draw_pango_state* st;
	const draw_pango_geometry* geometry;
	draw_layout_out* out;
	bool write;
	size_t glyphs; // counted so far; the write pass puts its next glyph here
	size_t lines;
} draw_pango_pass;

/* ---- Text and names ----------------------------------------------------------------------------------------- */

static bool draw_pango_valid_utf8(const dd_string text)
{
	return text.len == 0 || g_utf8_validate((const char*)text.p, (gssize)text.len, NULL);
}

static bool draw_pango_is_continuation(const uint8_t byte)
{
	return (byte & 0xC0) == 0x80;
}

// The text as a NUL-terminated C string in buf; false when it names a NUL or does not fit.
static bool draw_pango_c_string(const dd_string text, const dd_slice_u8 buf)
{
	if (text.len != 0 && memchr(text.p, 0, text.len) != NULL)
	{
		return false;
	}
	ld_string_buf b = ld_string_buf_make(buf);
	ld_string_buf_add(&b, text);
	return !b.truncated;
}

// The family list a descriptor names: "Sans" where the family is empty, and the Windows icon font's fallbacks after its
// name.
static bool draw_pango_family_list(const dd_string family, const dd_slice_u8 buf)
{
	if (family.len == 0)
	{
		return draw_pango_c_string(dd_string_cstr("Sans"), buf);
	}
	if (memchr(family.p, 0, family.len) != NULL)
	{
		return false;
	}
	ld_string_buf list = ld_string_buf_make(buf);
	ld_string_buf_add(&list, family);
	if (dd_string_eq(family, dd_string_cstr("Segoe Fluent Icons")))
	{
		ld_string_buf_add(&list, dd_string_cstr(", Segoe MDL2 Assets, Sans"));
	}
	return !list.truncated;
}

// The em size in whole pixels: truncated, at least one, and no more than Pango's units hold.
static int32_t draw_pango_pixels(const float size)
{
	if (!(size >= 1.0f))
	{
		return 1;
	}
	if (size >= (float)DRAW_PANGO_MAX_PIXELS)
	{
		return DRAW_PANGO_MAX_PIXELS;
	}
	return (int32_t)size;
}

static PangoFontDescription* draw_pango_description(const char* family, const int32_t px, const int32_t weight,
                                                    const bool italic)
{
	PangoFontDescription* desc = pango_font_description_new();
	pango_font_description_set_family(desc, family);
	pango_font_description_set_absolute_size(desc, (double)px * PANGO_SCALE);
	pango_font_description_set_weight(desc, (PangoWeight)(weight < 100 ? 100 : weight > 1000 ? 1000 : weight));
	pango_font_description_set_style(desc, italic ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL);
	return desc;
}

// A font's line height and baseline in pixels. The line gap sits above the baseline, where the Windows engine puts it.
static void draw_pango_font_line(PangoFont* font, int32_t* height, int32_t* baseline)
{
	PangoFontMetrics* metrics = pango_font_get_metrics(font, NULL);
	const int descent = pango_font_metrics_get_descent(metrics);
	int line = pango_font_metrics_get_height(metrics);
	if (line <= 0)
	{
		line = pango_font_metrics_get_ascent(metrics) + descent;
	}
	pango_font_metrics_unref(metrics);
	*height = PANGO_PIXELS(line);
	*baseline = PANGO_PIXELS(line - descent);
}

static dd_status draw_pango_put(const dd_string text, const dd_slice_u8 out, size_t* len)
{
	*len = text.len;
	if (text.len > out.len)
	{
		return DD_TOO_SMALL;
	}
	ld_slice_u8_copy(out, dd_string_bytes(text));
	return DD_OK;
}

// FNV-1a over the bytes: the icon font's file name depends on its content.
static uint64_t draw_pango_hash(const dd_view_u8 bytes)
{
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	for (size_t i = 0; i < bytes.len; ++i)
	{
		hash = (hash ^ bytes.p[i]) * UINT64_C(0x100000001b3);
	}
	return hash;
}

/* ---- The face table ----------------------------------------------------------------------------------------- */

static draw_pango_face* draw_pango_face_at(draw_pango_state* st, const draw_face face)
{
	LD_CHECK(face != 0 && face <= st->face_count);
	return &st->faces[face - 1];
}

// The face already holding font, or zero.
static draw_face draw_pango_find_face(const draw_pango_state* st, const PangoFont* font)
{
	for (size_t i = 0; i < st->face_count; ++i)
	{
		if (st->faces[i].font == font)
		{
			return (draw_face)(i + 1);
		}
	}
	return 0;
}

// The raster state of a face: its file, the pixel size, and the load flags and transform fontconfig chose for its font.
// A font with no file draws nothing.
static void draw_pango_raster_setup(draw_pango_state* st, draw_pango_face* face, PangoFont* font)
{
	face->load_flags = FT_LOAD_DEFAULT;
	face->render_mode = FT_RENDER_MODE_NORMAL;
	if (!PANGO_IS_FC_FONT(font))
	{
		return;
	}

	FcPattern* pattern = pango_fc_font_get_pattern(PANGO_FC_FONT(font));
	FcChar8* file = NULL;
	if (pattern == NULL || FcPatternGetString(pattern, FC_FILE, 0, &file) != FcResultMatch || file == NULL)
	{
		return;
	}

	int index = 0;
	double pixel_size = 0.0;
	FcPatternGetInteger(pattern, FC_INDEX, 0, &index);
	FcPatternGetDouble(pattern, FC_PIXEL_SIZE, 0, &pixel_size);
	if (FT_New_Face(st->ft, (const char*)file, index, &face->ft) != 0)
	{
		face->ft = NULL;
	}
	face->size = (FT_F26Dot6)lround(pixel_size * 64.0);

	FcBool hinting = FcTrue;
	FcBool antialias = FcTrue;
	FcBool autohint = FcFalse;
	FcBool embolden = FcFalse;
	int hint_style = FC_HINT_SLIGHT;
	FcPatternGetBool(pattern, FC_HINTING, 0, &hinting);
	FcPatternGetBool(pattern, FC_ANTIALIAS, 0, &antialias);
	FcPatternGetBool(pattern, FC_AUTOHINT, 0, &autohint);
	FcPatternGetBool(pattern, FC_EMBOLDEN, 0, &embolden);
	FcPatternGetInteger(pattern, FC_HINT_STYLE, 0, &hint_style);

	if (!antialias)
	{
		face->load_flags |= FT_LOAD_TARGET_MONO;
		face->render_mode = FT_RENDER_MODE_MONO;
	}
	else if (!hinting || hint_style == FC_HINT_NONE)
	{
		face->load_flags |= FT_LOAD_NO_HINTING;
	}
	else if (hint_style == FC_HINT_SLIGHT)
	{
		face->load_flags |= FT_LOAD_TARGET_LIGHT;
	}

	if (autohint)
	{
		face->load_flags |= FT_LOAD_FORCE_AUTOHINT;
	}
	if (face->ft != NULL && FT_HAS_COLOR(face->ft))
	{
		face->load_flags |= FT_LOAD_COLOR;
	}
	face->embolden = embolden != FcFalse;

	FcMatrix* matrix = NULL;
	if (FcPatternGetMatrix(pattern, FC_MATRIX, 0, &matrix) == FcResultMatch && matrix != NULL)
	{
		face->transformed = true;
		face->matrix.xx = (FT_Fixed)(matrix->xx * 0x10000);
		face->matrix.xy = (FT_Fixed)(matrix->xy * 0x10000);
		face->matrix.yx = (FT_Fixed)(matrix->yx * 0x10000);
		face->matrix.yy = (FT_Fixed)(matrix->yy * 0x10000);
	}
}

// Adds a face for font, whose reference the table takes over, with desc when it has one. Out is the face.
static dd_status draw_pango_add_face(draw_pango_state* st, PangoFont* font, PangoFontDescription* desc, draw_face* out)
{
	if (st->face_count == DRAW_PANGO_MAX_FACES)
	{
		return DD_LIMIT;
	}
	draw_pango_face* face = &st->faces[st->face_count];
	*face = (draw_pango_face){.font = font, .desc = desc, .matrix = {.xx = 0x10000, .yy = 0x10000}};
	face->icon = st->icons != NULL && draw_pango_desc_icon_family(st->icons, desc) != NULL;
	draw_pango_font_line(font, &face->line_height, &face->baseline);
	draw_pango_raster_setup(st, face, font);
	++st->face_count;
	*out = (draw_face)st->face_count;
	return DD_OK;
}

// The face of a font a layout drew a run in, added when the table has not seen the font. The table takes its own
// reference, so the caller's font is not kept.
static dd_status draw_pango_face_for_font(draw_pango_state* st, PangoFont* font, draw_face* out)
{
	if (font == NULL)
	{
		return DD_UNSUPPORTED;
	}
	*out = draw_pango_find_face(st, font);
	if (*out != 0)
	{
		return DD_OK;
	}
	g_object_ref(font);
	const dd_status status = draw_pango_add_face(st, font, NULL, out);
	if (status != DD_OK)
	{
		g_object_unref(font);
	}
	return status;
}

/* ---- Rasters ------------------------------------------------------------------------------------------------ */

static FT_Pos draw_pango_distance(const FT_Pos a, const FT_Pos b)
{
	const FT_Pos d = a - b;
	return d < 0 ? -d : d;
}

// The coverage of a bitmap's pixel in any mode the rasteriser answers: a mono bit lit or not, or a gray or alpha byte.
static uint8_t draw_pango_coverage(const FT_Bitmap* bitmap, const int64_t x, const int64_t y)
{
	const uint8_t* row = bitmap->buffer + y * bitmap->pitch;
	switch (bitmap->pixel_mode)
	{
	case FT_PIXEL_MODE_MONO: return (row[x >> 3] & (0x80 >> (x & 7))) != 0 ? 255 : 0;
	case FT_PIXEL_MODE_BGRA: return row[x * 4 + 3];
	case FT_PIXEL_MODE_GRAY: return row[x];
	default: return 0;
	}
}

static void draw_pango_copy_coverage(const FT_Bitmap* bitmap, const int64_t w, const int64_t h, uint8_t* out)
{
	for (int64_t y = 0; y < h; ++y)
	{
		for (int64_t x = 0; x < w; ++x)
		{
			out[y * w + x] = draw_pango_coverage(bitmap, x, y);
		}
	}
}

// The bitmap's coverage resampled to dw by dh, the averages of the source pixels each one covers: how a colour emoji's
// fixed strike is scaled to the size asked for.
static void draw_pango_scale_coverage(const FT_Bitmap* bitmap, const int64_t w, const int64_t h, const int64_t dw,
                                      const int64_t dh, uint8_t* out)
{
	for (int64_t y = 0; y < dh; ++y)
	{
		const int64_t y0 = y * h / dh;
		int64_t y1 = (y + 1) * h / dh;
		if (y1 < y0 + 1)
		{
			y1 = y0 + 1;
		}

		for (int64_t x = 0; x < dw; ++x)
		{
			const int64_t x0 = x * w / dw;
			int64_t x1 = (x + 1) * w / dw;
			if (x1 < x0 + 1)
			{
				x1 = x0 + 1;
			}

			uint64_t sum = 0;
			uint64_t n = 0;
			for (int64_t sy = y0; sy < y1 && sy < h; ++sy)
			{
				for (int64_t sx = x0; sx < x1 && sx < w; ++sx, ++n)
				{
					sum += draw_pango_coverage(bitmap, sx, sy);
				}
			}
			// The mean of bytes is a byte.
			out[y * dw + x] = (uint8_t)(n != 0 ? sum / n : 0);
		}
	}
}

// Rasterises glyph of face into out. A glyph that draws nothing gives an empty box and DD_OK; a box that does not fit
// its pixels gives DD_TOO_SMALL with the box set.
static dd_status draw_pango_rasterise(draw_pango_face* face, const uint32_t glyph, draw_glyph_raster* out)
{
	FT_Face ft = face->ft;
	double scale = 1.0;
	if (FT_Set_Char_Size(ft, 0, face->size, 72, 72) != 0)
	{
		// A bitmap font has fixed strikes: the nearest to the size is scaled to it.
		if (ft->num_fixed_sizes <= 0)
		{
			return DD_OK;
		}
		int best = 0;
		for (int i = 1; i < ft->num_fixed_sizes; ++i)
		{
			if (draw_pango_distance(ft->available_sizes[i].y_ppem, face->size) <
			    draw_pango_distance(ft->available_sizes[best].y_ppem, face->size))
			{
				best = i;
			}
		}
		if (FT_Select_Size(ft, best) != 0 || ft->available_sizes[best].y_ppem <= 0)
		{
			return DD_OK;
		}
		scale = (double)face->size / (double)ft->available_sizes[best].y_ppem;
	}

	FT_Set_Transform(ft, face->transformed ? &face->matrix : NULL, NULL);
	if (FT_Load_Glyph(ft, glyph, face->load_flags) != 0)
	{
		return DD_OK;
	}

	FT_GlyphSlot slot = ft->glyph;
	if (face->embolden && slot->format == FT_GLYPH_FORMAT_OUTLINE)
	{
		FT_GlyphSlot_Embolden(slot);
	}
	if (slot->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(slot, face->render_mode) != 0)
	{
		return DD_OK;
	}

	const FT_Bitmap* bitmap = &slot->bitmap;
	const int64_t w = (int64_t)bitmap->width;
	const int64_t h = (int64_t)bitmap->rows;
	if (w <= 0 || h <= 0 || bitmap->pitch <= 0 || w > INT32_MAX || h > INT32_MAX)
	{
		return DD_OK;
	}

	int64_t dw = w;
	int64_t dh = h;
	out->left = slot->bitmap_left;
	out->top = slot->bitmap_top;
	if (scale != 1.0)
	{
		dw = (int64_t)lround((double)w * scale);
		dh = (int64_t)lround((double)h * scale);
		if (dw < 1)
		{
			dw = 1;
		}
		if (dh < 1)
		{
			dh = 1;
		}
		out->left = (int32_t)lround(slot->bitmap_left * scale);
		out->top = (int32_t)lround(slot->bitmap_top * scale);
	}
	if (dw > INT32_MAX || dh > INT32_MAX)
	{
		return DD_LIMIT;
	}
	out->width = (int32_t)dw;
	out->height = (int32_t)dh;

	size_t need = 0;
	if (!dd_mul_size((size_t)dw, (size_t)dh, &need) || out->pixels.len < need)
	{
		return DD_TOO_SMALL;
	}
	if (scale != 1.0)
	{
		draw_pango_scale_coverage(bitmap, w, h, dw, dh, out->pixels.p);
	}
	else
	{
		draw_pango_copy_coverage(bitmap, w, h, out->pixels.p);
	}
	return DD_OK;
}

/* ---- Placing a layout --------------------------------------------------------------------------------------- */

// Where a line this wide sits in a box this wide, as the Windows engine aligns it. A line as wide as its box, or wider,
// starts at the leading edge.
static int64_t draw_pango_align_offset(const draw_text_align align, const int64_t box, const int64_t line)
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

static void draw_pango_emit_glyph(draw_pango_pass* pass, const draw_glyph glyph)
{
	if (pass->write)
	{
		LD_CHECK(pass->glyphs < pass->out->glyphs.len);
		pass->out->glyphs.p[pass->glyphs] = glyph;
	}
	++pass->glyphs;
}

static void draw_pango_close_line(draw_pango_pass* pass, draw_line* line, const bool paragraph_end)
{
	line->glyph_count = (uint32_t)(pass->glyphs - line->glyph_first);
	line->paragraph_end = paragraph_end ? 1 : 0;
	if (pass->write)
	{
		LD_CHECK(pass->lines < pass->out->lines.len);
		pass->out->lines.p[pass->lines] = *line;
	}
	++pass->lines;
}

// The glyphs of one run, in visual order. The pen starts where the run starts in its line, as Pango places it.
static dd_status draw_pango_run(draw_pango_pass* pass, PangoLayoutIter* iter, PangoLayoutRun* run,
                                const PangoRectangle* line_rect)
{
	const draw_pango_geometry* g = pass->geometry;
	draw_face face = 0;
	const dd_status status = draw_pango_face_for_font(pass->st, run->item->analysis.font, &face);
	if (status != DD_OK)
	{
		return status;
	}

	PangoRectangle run_rect;
	pango_layout_iter_get_run_extents(iter, NULL, &run_rect);
	const int64_t baseline = pango_layout_iter_get_baseline(iter);
	const int64_t line_left = draw_pango_align_offset(g->align, g->box_w, line_rect->width);
	int64_t pen = (int64_t)run_rect.x - line_rect->x;

	const PangoGlyphString* glyphs = run->glyphs;
	for (int i = 0; i < glyphs->num_glyphs; ++i)
	{
		const PangoGlyphInfo* info = &glyphs->glyphs[i];
		const int64_t x = pen + info->geometry.x_offset;
		pen += info->geometry.width;

		if (g->box_w > 0 && line_rect->width > g->box_w && pen > g->box_w)
		{
			continue;
		}

		draw_glyph glyph;
		glyph.face = face;
		glyph.glyph = info->glyph;
		glyph.cluster = (uint32_t)(run->item->offset + glyphs->log_clusters[i]);
		glyph.x = (float)(line_left + x) / PANGO_SCALE;
		glyph.y = (float)(g->top + baseline + info->geometry.y_offset) / PANGO_SCALE;
		glyph.advance = (float)info->geometry.width / PANGO_SCALE;
		draw_pango_emit_glyph(pass, glyph);
	}
	return DD_OK;
}

// Walks the lines and runs of a layout in order. Where the box overflows, the first line with text is kept whatever it
// measures, and a later one whose bottom runs past the box's bottom is dropped with every line after it. Empty lines
// never start the drop.
static dd_status draw_pango_walk(draw_pango_pass* pass, PangoLayout* layout)
{
	PangoLayoutIter* iter = pango_layout_get_iter(layout);
	const PangoLayoutLine* line = NULL;
	PangoRectangle line_rect = {0, 0, 0, 0};
	draw_line pending = {0};
	bool is_pending = false;
	bool run_line_seen = false;
	dd_status status = DD_OK;

	do
	{
		const PangoLayoutLine* now = pango_layout_iter_get_line_readonly(iter);
		if (now != line)
		{
			if (is_pending)
			{
				draw_pango_close_line(pass, &pending, now->is_paragraph_start);
			}
			is_pending = false;
			line = now;
			pango_layout_iter_get_line_extents(iter, NULL, &line_rect);

			if (pango_layout_iter_get_run_readonly(iter) != NULL)
			{
				const draw_pango_geometry* g = pass->geometry;
				if (run_line_seen && g->overflows && line_rect.y + line_rect.height > g->box_h)
				{
					break;
				}
				run_line_seen = true;
			}

			pending.glyph_first = (uint32_t)pass->glyphs;
			pending.begin = (uint32_t)now->start_index;
			pending.end = (uint32_t)(now->start_index + now->length);
			pending.top = (float)(pass->geometry->top + line_rect.y) / PANGO_SCALE;
			pending.height = (float)line_rect.height / PANGO_SCALE;
			pending.width = (float)line_rect.width / PANGO_SCALE;
			is_pending = true;
		}

		PangoLayoutRun* run = pango_layout_iter_get_run_readonly(iter);
		if (run != NULL)
		{
			status = draw_pango_run(pass, iter, run, &line_rect);
			if (status != DD_OK)
			{
				break;
			}
		}
	} while (pango_layout_iter_next_run(iter));

	if (status == DD_OK && is_pending)
	{
		draw_pango_close_line(pass, &pending, true);
	}
	pango_layout_iter_free(iter);
	return status;
}

/* ---- Host functions ----------------------------------------------------------------------------------------- */

static draw_face draw_pango_face_open(void* ctx, const draw_face_desc* desc)
{
	draw_pango_state* st = ctx;
	if (st == NULL || desc == NULL || (desc->family.len != 0 && desc->family.p == NULL))
	{
		return 0;
	}

	uint8_t family[DRAW_PANGO_MAX_FAMILY];
	if (!draw_pango_family_list(desc->family, (dd_slice_u8){family, sizeof family}))
	{
		return 0;
	}
	const char* name = (const char*)family;
	int32_t px = draw_pango_pixels(desc->size);
	PangoFontDescription* d = draw_pango_description(name, px, desc->weight, desc->italic);
	const bool icon = st->icons != NULL && draw_pango_desc_icon_family(st->icons, d) != NULL;
	PangoContext* context = icon ? st->icon_context : st->context;
	PangoFont* font = pango_context_load_font(context, d);

	// A cell is the height of a line, not the em: the size is corrected once.
	if (font != NULL && desc->cell_size)
	{
		int32_t height = 0;
		int32_t baseline = 0;
		draw_pango_font_line(font, &height, &baseline);
		if (height > 0 && height != px)
		{
			const double adjusted = round((double)px * px / height);
			px = adjusted < 1.0 ? 1 : adjusted > DRAW_PANGO_MAX_PIXELS ? DRAW_PANGO_MAX_PIXELS : (int32_t)adjusted;
			g_object_unref(font);
			pango_font_description_free(d);
			d = draw_pango_description(name, px, desc->weight, desc->italic);
			font = pango_context_load_font(context, d);
		}
	}

	if (font == NULL)
	{
		pango_font_description_free(d);
		return 0;
	}

	// Fonts the table already holds are the same face: a font is one face however it was named.
	const draw_face known = draw_pango_find_face(st, font);
	if (known != 0)
	{
		g_object_unref(font);
		draw_pango_face* face = draw_pango_face_at(st, known);
		if (face->desc == NULL)
		{
			face->desc = d;
			face->icon = icon;
		}
		else
		{
			pango_font_description_free(d);
		}
		return known;
	}

	draw_face face = 0;
	if (draw_pango_add_face(st, font, d, &face) != DD_OK)
	{
		g_object_unref(font);
		pango_font_description_free(d);
		return 0;
	}
	return face;
}

static dd_status draw_pango_face_metrics(void* ctx, const draw_face face, draw_face_metrics* out)
{
	draw_pango_state* st = ctx;
	if (st == NULL || out == NULL || face == 0 || face > st->face_count)
	{
		return DD_INVALID_ARGUMENT;
	}
	const draw_pango_face* f = draw_pango_face_at(st, face);
	out->line_height = f->line_height;
	out->baseline = f->baseline;
	return DD_OK;
}

// The spans cover the text in order, from its first byte to its end, without gaps, each naming an opened face.
static bool draw_pango_spans_valid(const draw_pango_state* st, const draw_text_request* request)
{
	if (request->spans.len == 0 || request->spans.p == NULL)
	{
		return false;
	}
	uint32_t at = 0;
	for (size_t i = 0; i < request->spans.len; ++i)
	{
		const draw_text_span* span = &request->spans.p[i];
		if (span->begin != at || span->begin > span->end || span->face == 0 || span->face > st->face_count ||
		    st->faces[span->face - 1].desc == NULL)
		{
			return false;
		}
		at = span->end;
	}
	return (size_t)at == request->text.len;
}

static PangoFontDescription* draw_pango_desc(const draw_pango_face* face)
{
	LD_CHECK(face->desc != NULL);
	return face->desc;
}

static void draw_pango_set_spans(draw_pango_state* st, PangoLayout* layout, const draw_text_span_view spans,
                                 const draw_face base)
{
	PangoAttrList* attrs = pango_attr_list_new();
	for (size_t i = 0; i < spans.len; ++i)
	{
		const draw_text_span* span = &spans.p[i];
		if (span->face == base || span->begin == span->end)
		{
			continue;
		}
		PangoAttribute* attribute = pango_attr_font_desc_new(draw_pango_desc(draw_pango_face_at(st, span->face)));
		attribute->start_index = span->begin;
		attribute->end_index = span->end;
		pango_attr_list_insert(attrs, attribute);
	}
	pango_layout_set_attributes(layout, attrs);
	pango_attr_list_unref(attrs);
}

static dd_status draw_pango_layout(void* ctx, const draw_text_request* request, draw_layout_out* out)
{
	draw_pango_state* st = ctx;
	if (st == NULL || request == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if ((request->text.len != 0 && request->text.p == NULL) || request->text.len > INT_MAX ||
	    !draw_pango_valid_utf8(request->text))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!draw_pango_spans_valid(st, request))
	{
		return DD_INVALID_ARGUMENT;
	}

	const draw_face base = request->spans.p[0].face;
	PangoContext* context = st->context;
	for (size_t i = 0; st->icons != NULL && i < request->spans.len; ++i)
	{
		if (draw_pango_face_at(st, request->spans.p[i].face)->icon)
		{
			context = st->icon_context;
			break;
		}
	}
	PangoLayout* layout = pango_layout_new(context);
	pango_layout_set_font_description(layout, draw_pango_desc(draw_pango_face_at(st, base)));
	pango_layout_set_line_spacing(layout, 1.0f);
	pango_layout_set_wrap(layout, PANGO_WRAP_WORD);
	pango_layout_set_text(layout, request->text.len != 0 ? (const char*)request->text.p : "", (int)request->text.len);
	draw_pango_set_spans(st, layout, request->spans, base);

	const bool has_width = request->width > 0 && request->width != INT32_MAX;
	const bool has_height = request->height > 0 && request->height != INT32_MAX;
	const bool wraps = request->wrap && has_width && request->width <= DRAW_PANGO_MAX_PIXELS;
	pango_layout_set_width(layout, wraps ? request->width * PANGO_SCALE : -1);

	PangoRectangle logical;
	pango_layout_get_extents(layout, NULL, &logical);
	const ld_size extent = {(int32_t)ceil((double)logical.width / PANGO_SCALE),
	                        (int32_t)ceil((double)logical.height / PANGO_SCALE)};

	draw_pango_geometry geometry;
	geometry.box_w = has_width ? (int64_t)request->width * PANGO_SCALE : 0;
	geometry.box_h = has_height ? (int64_t)request->height * PANGO_SCALE : 0;
	geometry.overflows = has_height && logical.height > geometry.box_h;
	geometry.top = has_height && !geometry.overflows ? (geometry.box_h - logical.height) / 2 : 0;
	geometry.align = request->align;

	draw_pango_pass count = {st, &geometry, out, false, 0, 0};
	dd_status status = draw_pango_walk(&count, layout);
	if (status == DD_OK)
	{
		out->extent = extent;
		out->glyph_count = count.glyphs;
		out->line_count = count.lines;
		if (count.glyphs > out->glyphs.len || count.lines > out->lines.len)
		{
			status = DD_TOO_SMALL;
		}
		else
		{
			draw_pango_pass write = {st, &geometry, out, true, 0, 0};
			status = draw_pango_walk(&write, layout);
		}
	}

	g_object_unref(layout);
	return status;
}

static size_t draw_pango_char_count(const dd_string text)
{
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (!draw_pango_is_continuation(text.p[i]))
		{
			++n;
		}
	}
	return n;
}

static dd_status draw_pango_breaks(void* ctx, const dd_string text, const dd_slice_u32 out, size_t* count)
{
	draw_pango_state* st = ctx;
	if (st == NULL || count == NULL || (text.len != 0 && text.p == NULL) || (out.len != 0 && out.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (text.len > (size_t)(INT_MAX - 1) || !draw_pango_valid_utf8(text))
	{
		return DD_INVALID_ARGUMENT;
	}

	const size_t chars = draw_pango_char_count(text);
	const dd_arena_mark mark = dd_arena_save(&st->scratch);
	PangoLogAttr* attrs = dd_arena_array(&st->scratch, chars + 1, sizeof *attrs, _Alignof(PangoLogAttr));
	if (attrs == NULL)
	{
		dd_arena_restore(&st->scratch, mark);
		return DD_NO_MEMORY;
	}
	pango_get_log_attrs(text.len != 0 ? (const char*)text.p : "", (int)text.len, 0,
	                    pango_context_get_language(st->context), attrs, (int)(chars + 1));

	// Pango's attributes are per character, so index counts the characters that start before byte i.
	size_t needed = 0;
	size_t index = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (draw_pango_is_continuation(text.p[i]))
		{
			continue;
		}
		if (index != 0 && attrs[index].is_line_break)
		{
			++needed;
		}
		++index;
	}

	const bool fits = needed <= out.len;
	if (fits)
	{
		size_t at = 0;
		index = 0;
		for (size_t i = 0; i < text.len; ++i)
		{
			if (draw_pango_is_continuation(text.p[i]))
			{
				continue;
			}
			if (index != 0 && attrs[index].is_line_break)
			{
				out.p[at++] = (uint32_t)i;
			}
			++index;
		}
	}

	*count = needed;
	dd_arena_restore(&st->scratch, mark);
	return fits ? DD_OK : DD_TOO_SMALL;
}

static dd_status draw_pango_glyph(void* ctx, const draw_face face, const uint32_t glyph, draw_glyph_raster* out)
{
	draw_pango_state* st = ctx;
	if (st == NULL || out == NULL || face == 0 || face > st->face_count)
	{
		return DD_INVALID_ARGUMENT;
	}
	draw_pango_face* f = draw_pango_face_at(st, face);
	out->left = 0;
	out->top = 0;
	out->width = 0;
	out->height = 0;
	out->format = DRAW_GLYPH_COVERAGE;
	if (glyph == PANGO_GLYPH_EMPTY || (glyph & PANGO_GLYPH_UNKNOWN_FLAG) != 0 || f->ft == NULL)
	{
		return DD_OK;
	}
	return draw_pango_rasterise(f, glyph, out);
}

// Whether fontconfig's configuration binds name strongly to the family the pattern gives: a family the configuration
// names on purpose, and not a substitute for it.
static bool draw_pango_strong_family(FcPattern* pattern, const FcChar8* name)
{
	for (int i = 0;; ++i)
	{
		FcValue value = {0};
		FcValueBinding binding = FcValueBindingWeak;
		if (FcPatternGetWithBinding(pattern, FC_FAMILY, i, &value, &binding) != FcResultMatch)
		{
			return false;
		}
		if (binding != FcValueBindingWeak && value.type == FcTypeString && FcStrCmpIgnoreCase(value.u.s, name) == 0)
		{
			return true;
		}
	}
}

// The family fontconfig would draw name with, when the system installs it under that name: written into out, with *len
// its length, zero when there is none. DD_TOO_SMALL, with *len set, when out is short.
static dd_status draw_pango_match_installed(const char* name, const dd_slice_u8 out, size_t* len)
{
	FcPattern* pattern = FcPatternCreate();
	if (pattern == NULL)
	{
		return DD_NO_MEMORY;
	}
	FcPatternAddString(pattern, FC_FAMILY, (const FcChar8*)name);
	FcConfigSubstitute(NULL, pattern, FcMatchPattern);
	FcDefaultSubstitute(pattern);

	FcResult outcome = FcResultNoMatch;
	FcPattern* match = FcFontMatch(NULL, pattern, &outcome);
	dd_string found = {NULL, 0};
	for (int i = 0; match != NULL && found.len == 0; ++i)
	{
		FcChar8* matched = NULL;
		if (FcPatternGetString(match, FC_FAMILY, i, &matched) != FcResultMatch)
		{
			break;
		}
		if (draw_pango_strong_family(pattern, matched))
		{
			found = dd_string_cstr((const char*)matched);
		}
	}

	const dd_status status = draw_pango_put(found, out, len);
	if (match != NULL)
	{
		FcPatternDestroy(match);
	}
	FcPatternDestroy(pattern);
	return status;
}

static dd_status draw_pango_installed_family(void* ctx, const dd_string name, const dd_slice_u8 out, size_t* len)
{
	draw_pango_state* st = ctx;
	if (st == NULL || len == NULL || (name.len != 0 && name.p == NULL) || (out.len != 0 && out.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	*len = 0;
	if (name.len == 0)
	{
		return DD_OK;
	}

	uint8_t text[DRAW_PANGO_MAX_FAMILY];
	if (!draw_pango_c_string(name, (dd_slice_u8){text, sizeof text}))
	{
		return DD_INVALID_ARGUMENT;
	}
	const FcChar8* icon = st->icons != NULL ? draw_pango_icon_family(draw_pango_icon_config(st->icons), text) : NULL;
	if (icon != NULL)
	{
		return draw_pango_put(dd_string_cstr((const char*)icon), out, len);
	}
	return draw_pango_match_installed((const char*)text, out, len);
}

// The CSS generic names the host answers for, as the C literals fontconfig takes; null for any other name.
static const char* draw_pango_generic_name(const dd_string generic)
{
	static const char* const names[] = {"serif",   "sans-serif", "monospace", "cursive",
	                                    "fantasy", "system-ui",  "emoji",     "math"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (dd_string_eq(generic, dd_string_cstr(names[i])))
		{
			return names[i];
		}
	}
	return NULL;
}

static dd_status draw_pango_generic_family(void* ctx, const dd_string generic, const dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	if (len == NULL || (generic.len != 0 && generic.p == NULL) || (out.len != 0 && out.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	*len = 0;
	const char* name = draw_pango_generic_name(generic);
	if (name == NULL)
	{
		return DD_OK;
	}

	FcPattern* pattern = FcPatternCreate();
	if (pattern == NULL)
	{
		return DD_NO_MEMORY;
	}
	FcPatternAddString(pattern, FC_FAMILY, (const FcChar8*)name);
	FcConfigSubstitute(NULL, pattern, FcMatchPattern);
	FcDefaultSubstitute(pattern);

	FcResult outcome = FcResultNoMatch;
	FcPattern* match = FcFontMatch(NULL, pattern, &outcome);
	dd_status status = DD_OK;
	if (match != NULL)
	{
		FcChar8* matched = NULL;
		if (FcPatternGetString(match, FC_FAMILY, 0, &matched) == FcResultMatch && matched != NULL)
		{
			status = draw_pango_put(dd_string_cstr((const char*)matched), out, len);
		}
		FcPatternDestroy(match);
	}
	FcPatternDestroy(pattern);
	return status;
}

// The path the icon font is written to: a file in the user's runtime directory, named by the font's content. False when
// the path does not fit.
static bool draw_pango_icon_path(const dd_view_u8 bytes, char* out, const size_t cap)
{
	const int n = snprintf(out, cap, "%s/libdesktop-icons-%016" PRIx64 ".ttf", g_get_user_runtime_dir(),
	                       draw_pango_hash(bytes));
	return n > 0 && (size_t)n < cap;
}

// Writes the icon font's bytes to path unless a file of that name and size is there already.
static dd_status draw_pango_write_icon(const char* path, const dd_view_u8 bytes)
{
	GStatBuf info;
	if (g_stat(path, &info) == 0 && (int64_t)info.st_size == (int64_t)bytes.len)
	{
		return DD_OK;
	}

	GError* error = NULL;
	if (!g_file_set_contents(path, (const gchar*)bytes.p, (gssize)bytes.len, &error))
	{
		g_error_free(error);
		return DD_IO;
	}
	return DD_OK;
}

static bool draw_pango_icon_registered(const FcFontSet* fonts, const FcChar8* path)
{
	for (int i = 0; fonts != NULL && i < fonts->nfont; ++i)
	{
		FcChar8* file = NULL;
		if (FcPatternGetString(fonts->fonts[i], FC_FILE, 0, &file) == FcResultMatch && FcStrCmp(file, path) == 0)
		{
			return true;
		}
	}
	return false;
}

// Rebuild the private app set without mutating the published one. A collection can contribute several faces per file.
static dd_status draw_pango_icon_replay(FcConfig* config, const FcFontSet* previous)
{
	if (previous == NULL)
	{
		return DD_OK;
	}
	FcStrSet* files = FcStrSetCreate();
	if (files == NULL)
	{
		return DD_NO_MEMORY;
	}
	dd_status status = DD_OK;
	for (int i = 0; i < previous->nfont; ++i)
	{
		FcChar8* file = NULL;
		if (FcPatternGetString(previous->fonts[i], FC_FILE, 0, &file) != FcResultMatch)
		{
			status = DD_UNSUPPORTED;
			break;
		}
		if (!FcStrSetMember(files, file))
		{
			if (!FcStrSetAdd(files, file))
			{
				status = DD_NO_MEMORY;
				break;
			}
			if (!FcConfigAppFontAddFile(config, file))
			{
				status = DD_UNSUPPORTED;
				break;
			}
		}
	}
	FcStrSetDestroy(files);
	return status;
}

static dd_status draw_pango_publish_icon(draw_pango_state* st, const FcChar8* path, const FcChar8* family)
{
	FcFontSet* previous = st->icons != NULL ? FcConfigGetFonts(draw_pango_icon_config(st->icons), FcSetApplication)
	                                        : NULL;
	if (draw_pango_icon_registered(previous, path))
	{
		return DD_OK;
	}
	FcConfig* config = FcInitLoadConfig();
	if (config == NULL)
	{
		return DD_UNSUPPORTED;
	}

	dd_status status = draw_pango_icon_replay(config, previous);
	if (status == DD_OK && (!FcConfigAppFontAddFile(config, path) || draw_pango_icon_family(config, family) == NULL))
	{
		status = DD_UNSUPPORTED;
	}
	PangoFontMap* icon = status == DD_OK ? pango_ft2_font_map_new() : NULL;
	if (icon == NULL)
	{
		FcConfigDestroy(config);
		return status == DD_OK ? DD_UNSUPPORTED : status;
	}
	pango_ft2_font_map_set_resolution(PANGO_FT2_FONT_MAP(icon), 96.0, 96.0);
	pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(icon), config);
	FcConfigDestroy(config);

	PangoFontMap* retired = NULL;
	if (st->icons == NULL)
	{
		draw_pango_icon_map* map = g_object_new(draw_pango_icon_map_get_type(), NULL);
		map->ordinary = g_object_ref(st->font_map);
		map->icon = icon;
		PangoContext* context = pango_font_map_create_context(&map->parent);
		if (context == NULL)
		{
			g_object_unref(map);
			return DD_UNSUPPORTED;
		}
		st->icons = map;
		st->icon_context = context;
	}
	else
	{
		retired = st->icons->icon;
		st->icons->icon = icon;
		++st->icons->revision;
		pango_context_changed(st->icon_context);
	}
	for (size_t i = 0; i < st->face_count; ++i)
	{
		draw_pango_face* face = &st->faces[i];
		face->icon = draw_pango_desc_icon_family(st->icons, face->desc) != NULL;
		if (retired != NULL && face->font != NULL && pango_font_get_font_map(face->font) == retired)
		{
			// Keep the public face's descriptor, metrics and FreeType raster alive, not the retired Pango font.
			g_clear_object(&face->font);
		}
	}
	if (retired != NULL)
	{
		draw_pango_icon_map_drop(retired);
	}
	return DD_OK;
}

// The application's icon font. Bytes must hold a font whose family is the one named, when one is named; they are
// written to a file and added to fontconfig as an application font, as fontconfig has no API for a font held in memory,
// so the caller's bytes need last only for the call. With no bytes, the family must be installed.
static dd_status draw_pango_icon_font(void* ctx, const dd_view_u8 bytes, const dd_string family)
{
	draw_pango_state* st = ctx;
	uint8_t name[DRAW_PANGO_MAX_FAMILY];
	if (st == NULL || (family.len != 0 && family.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (family.len != 0 && !draw_pango_c_string(family, (dd_slice_u8){name, sizeof name}))
	{
		return DD_INVALID_ARGUMENT;
	}

	if (bytes.len == 0)
	{
		if (family.len == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		size_t installed = 0;
		const dd_status status = draw_pango_installed_family(ctx, family, (dd_slice_u8){NULL, 0}, &installed);
		if (status != DD_OK && status != DD_TOO_SMALL)
		{
			return status;
		}
		return installed != 0 ? DD_OK : DD_NOT_FOUND;
	}
	if (bytes.p == NULL || bytes.len > LONG_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}

	FT_Face face = NULL;
	if (FT_New_Memory_Face(st->ft, bytes.p, (FT_Long)bytes.len, 0, &face) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	FcPattern* pattern = FcFreeTypeQueryFace(face, NULL, 0, NULL);
	FT_Done_Face(face);
	if (pattern == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	FcChar8* read = NULL;
	const bool named = FcPatternGetString(pattern, FC_FAMILY, 0, &read) == FcResultMatch && read != NULL && *read != 0;
	const bool matches = family.len == 0 || (named && FcStrCmpIgnoreCase(read, (const FcChar8*)name) == 0);
	uint8_t actual[DRAW_PANGO_MAX_FAMILY];
	const bool fits = named &&
	                  draw_pango_c_string(dd_string_cstr((const char*)read), (dd_slice_u8){actual, sizeof actual});
	FcPatternDestroy(pattern);
	if (!named || !matches)
	{
		return DD_NOT_FOUND;
	}
	if (!fits)
	{
		return DD_UNSUPPORTED;
	}

	char path[DRAW_PANGO_MAX_PATH];
	if (!draw_pango_icon_path(bytes, path, sizeof path))
	{
		return DD_IO;
	}
	const dd_status written = draw_pango_write_icon(path, bytes);
	if (written != DD_OK)
	{
		return written;
	}

	return draw_pango_publish_icon(st, (const FcChar8*)path, actual);
}

/* ---- The host ----------------------------------------------------------------------------------------------- */

// fontconfig's process-wide state stays: pango_fc_font_map_shutdown and FcFini each make fontconfig build it again, and
// the process may still use fontconfig.
static void draw_pango_state_free(draw_pango_state* st)
{
	for (size_t i = 0; i < st->face_count; ++i)
	{
		draw_pango_face* face = &st->faces[i];
		if (face->ft != NULL)
		{
			FT_Done_Face(face->ft);
		}
		if (face->desc != NULL)
		{
			pango_font_description_free(face->desc);
		}
		if (face->font != NULL)
		{
			g_object_unref(face->font);
		}
	}
	dd_arena_free(&st->scratch);
	if (st->context != NULL)
	{
		g_object_unref(st->context);
	}
	if (st->icons != NULL)
	{
		g_object_unref(st->icon_context);
		g_object_unref(st->icons);
	}
	if (st->font_map != NULL)
	{
		g_object_unref(st->font_map);
	}
	if (st->ft != NULL)
	{
		FT_Done_FreeType(st->ft);
	}
	dd_free(st->alloc, st, sizeof *st);
}

dd_status draw_pango_host_create(const dd_allocator* alloc, draw_text_host* host)
{
	if (alloc == NULL || host == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	draw_pango_state* st = (draw_pango_state*)dd_alloc(alloc, sizeof *st);
	if (st == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(st, 0, sizeof *st);
	st->alloc = alloc;

	FT_Library ft = NULL;
	if (FT_Init_FreeType(&ft) != 0)
	{
		dd_free(alloc, st, sizeof *st);
		return DD_UNSUPPORTED;
	}
	st->ft = ft;
	dd_arena_init_growable(&st->scratch, alloc, 0);

	st->font_map = pango_ft2_font_map_new();
	if (st->font_map != NULL)
	{
		pango_ft2_font_map_set_resolution(PANGO_FT2_FONT_MAP(st->font_map), 96.0, 96.0);
		st->context = pango_font_map_create_context(st->font_map);
	}
	if (st->context == NULL)
	{
		draw_pango_state_free(st);
		return DD_UNSUPPORTED;
	}

	host->ctx = st;
	host->face_open = draw_pango_face_open;
	host->face_metrics = draw_pango_face_metrics;
	host->layout = draw_pango_layout;
	host->breaks = draw_pango_breaks;
	host->glyph = draw_pango_glyph;
	host->installed_family = draw_pango_installed_family;
	host->generic_family = draw_pango_generic_family;
	host->icon_font = draw_pango_icon_font;
	return DD_OK;
}

void draw_pango_host_destroy(draw_text_host* host, const dd_allocator* alloc)
{
	if (host == NULL || host->ctx == NULL)
	{
		return;
	}
	LD_CHECK(((draw_pango_state*)host->ctx)->alloc == alloc);
	draw_pango_state_free(host->ctx);
	*host = (draw_text_host){0};
}
