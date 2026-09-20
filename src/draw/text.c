// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's text layer - the cache of two generations, fonts, layouts, measuring, minimum widths, caret and hit
// tests, the layouts table and glyph quads. The cache is one block whose parts its budget sizes; it copies everything
// out through its scratch, so a generation retired in the middle of a call never invalidates what the call still holds.

#include "libdesktop/draw/text.h"

#include "text_place.h"

#include <string.h>

enum
{
	TEXT_GENERATIONS = 2,
	TEXT_ALIGN = 16,
	TEXT_FAMILY_MAX = 255,
	TEXT_MAX_FONTS = 4096,
	TEXT_MAX_ENTRIES = 1048576,
	TEXT_MAX_ARENA = 1073741824
};

typedef struct text_font
{
	uint8_t family[TEXT_FAMILY_MAX + 1];
	uint32_t family_len;
	float size;
	int32_t weight;
	bool italic;
	bool cell_size;
	bool exact_size;
	bool face_tried;
	draw_face face;
	bool metrics_known;
	draw_face_metrics metrics;
} text_font;

// A request as a key: its runs, text, style and box. The runs and text it holds are in the generation's arena.
typedef struct text_request
{
	draw_text_run_view runs;
	dd_string text;
	draw_text_style style;
	int32_t width;
	int32_t height;
} text_request;

typedef struct text_memo
{
	bool used;
	uint64_t key;
	text_request request;
	draw_text_layout layout;
	bool min_known;
	int32_t min_width;
} text_memo;

struct draw_text_cache
{
	const draw_text_host* host;
	void* owned_block; // the block create took, which the cache's alignment may have moved it into
	size_t owned_size;
	bool owned;
	uint32_t font_cap;
	uint32_t font_count;
	text_font* fonts;
	uint32_t entries;
	text_memo* table[TEXT_GENERATIONS];
	uint32_t count[TEXT_GENERATIONS];
	dd_slice_u8 region[TEXT_GENERATIONS];
	dd_arena arena[TEXT_GENERATIONS];
	uint32_t gen;
	// The scratch a host's layout writes into, its breaks, and the spans of a request.
	draw_glyph_slice glyphs;
	draw_line_slice lines;
	dd_slice_u32 breaks;
	draw_text_span* spans;
	uint32_t run_cap;
};

// The regions of a cache block, in bytes from its aligned start.
typedef struct text_plan
{
	size_t head;
	size_t fonts;
	size_t tables;
	size_t glyphs;
	size_t lines;
	size_t breaks;
	size_t spans;
	size_t arena;
	size_t total;
} text_plan;

static size_t text_round(const size_t n)
{
	return (n + (TEXT_ALIGN - 1)) & ~(size_t)(TEXT_ALIGN - 1);
}

static bool text_power_of_two(const uint32_t v)
{
	return v != 0 && (v & (v - 1)) == 0;
}

static dd_status text_check(const draw_text_cache_config* config, draw_text_cache_config* valid)
{
	if (config == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*valid = *config;
	if (valid->fonts == 0 || valid->fonts > TEXT_MAX_FONTS)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!text_power_of_two(valid->entries) || valid->entries < 16 || valid->entries > TEXT_MAX_ENTRIES)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (valid->arena_bytes < 1024 || valid->arena_bytes > TEXT_MAX_ARENA)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (valid->scratch_glyphs == 0 || valid->scratch_lines == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	return DD_OK;
}

// One region of count records of size bytes, rounded to the block's alignment and added to *total.
static bool text_plan_part(size_t count, size_t size, size_t* part, size_t* total)
{
	size_t bytes;
	if (!dd_mul_size(count, size, &bytes) || !dd_align_size(bytes, TEXT_ALIGN, part) ||
	    !dd_add_size(*total, *part, total))
	{
		return false;
	}
	return true;
}

// The plan of a block for valid config. False when the sizes do not fit.
static bool text_plan_of(const draw_text_cache_config* valid, text_plan* plan)
{
	size_t total = 0;
	size_t generations;
	memset(plan, 0, sizeof *plan);
	if (!dd_mul_size((size_t)valid->entries, TEXT_GENERATIONS, &generations) ||
	    !text_plan_part(1, sizeof(struct draw_text_cache), &plan->head, &total) ||
	    !text_plan_part(valid->fonts, sizeof(text_font), &plan->fonts, &total) ||
	    !text_plan_part(generations, sizeof(text_memo), &plan->tables, &total) ||
	    !text_plan_part(valid->scratch_glyphs, sizeof(draw_glyph), &plan->glyphs, &total) ||
	    !text_plan_part(valid->scratch_lines, sizeof(draw_line), &plan->lines, &total) ||
	    !text_plan_part(valid->scratch_glyphs, sizeof(uint32_t), &plan->breaks, &total) ||
	    !text_plan_part(valid->scratch_glyphs, sizeof(draw_text_span), &plan->spans, &total) ||
	    !text_plan_part(TEXT_GENERATIONS, text_round(valid->arena_bytes), &plan->arena, &total) ||
	    !dd_add_size(total, TEXT_ALIGN, &total))
	{
		return false;
	}
	plan->total = total;
	return true;
}

size_t draw_text_cache_size(const draw_text_cache_config* config)
{
	draw_text_cache_config valid;
	text_plan plan;
	if (text_check(config, &valid) != DD_OK || !text_plan_of(&valid, &plan))
	{
		return 0;
	}
	return plan.total;
}

// Makes the cache in an aligned block of at least plan.total bytes.
static void text_carve(draw_text_cache* c, const text_plan* plan, const draw_text_cache_config* valid,
                       const dd_slice_u8 block)
{
	size_t at = plan->head;
	const size_t table_bytes = (size_t)valid->entries * sizeof(text_memo);
	const size_t arena_bytes = text_round(valid->arena_bytes);
	memset(c, 0, sizeof *c);
	c->fonts = (text_font*)(void*)ld_slice_u8_sub(block, at, plan->fonts).p;
	c->font_cap = valid->fonts;
	memset(c->fonts, 0, plan->fonts);
	at += plan->fonts;
	for (size_t g = 0; g < TEXT_GENERATIONS; ++g)
	{
		c->table[g] = (text_memo*)(void*)ld_slice_u8_sub(block, at + g * table_bytes, table_bytes).p;
	}
	memset(ld_slice_u8_sub(block, at, plan->tables).p, 0, plan->tables);
	at += plan->tables;
	c->glyphs.p = (draw_glyph*)(void*)ld_slice_u8_sub(block, at, plan->glyphs).p;
	c->glyphs.len = valid->scratch_glyphs;
	at += plan->glyphs;
	c->lines.p = (draw_line*)(void*)ld_slice_u8_sub(block, at, plan->lines).p;
	c->lines.len = valid->scratch_lines;
	at += plan->lines;
	c->breaks.p = (uint32_t*)(void*)ld_slice_u8_sub(block, at, plan->breaks).p;
	c->breaks.len = valid->scratch_glyphs;
	at += plan->breaks;
	c->spans = (draw_text_span*)(void*)ld_slice_u8_sub(block, at, plan->spans).p;
	c->run_cap = valid->scratch_glyphs;
	at += plan->spans;
	for (size_t g = 0; g < TEXT_GENERATIONS; ++g)
	{
		c->region[g] = ld_slice_u8_sub(block, at + g * arena_bytes, arena_bytes);
		dd_arena_init(&c->arena[g], c->region[g]);
	}
	c->entries = valid->entries;
	c->gen = 0;
}

static dd_status text_setup(const dd_slice_u8 block, const draw_text_host* host, const draw_text_cache_config* valid,
                            draw_text_cache** out)
{
	text_plan plan;
	const uintptr_t addr = (uintptr_t)block.p;
	const size_t pad = (size_t)((TEXT_ALIGN - (addr & (TEXT_ALIGN - 1))) & (TEXT_ALIGN - 1));
	draw_text_cache* c = NULL;
	dd_slice_u8 aligned;
	if (!text_plan_of(valid, &plan) || block.len < plan.total)
	{
		return DD_INVALID_ARGUMENT;
	}
	aligned = ld_slice_u8_sub(block, pad, block.len - pad);
	// The cache is carved at aligned.p, so a null one is refused before anything is written through it.
	if (aligned.p == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	c = (draw_text_cache*)(void*)aligned.p;
	text_carve(c, &plan, valid, aligned);
	c->host = host;
	*out = c;
	return DD_OK;
}

dd_status draw_text_cache_init(const dd_slice_u8 block, const draw_text_host* host,
                               const draw_text_cache_config* config, draw_text_cache** out)
{
	draw_text_cache_config valid;
	dd_status status;
	if (out == NULL || host == NULL || block.p == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	status = text_check(config, &valid);
	if (status != DD_OK)
	{
		return status;
	}
	return text_setup(block, host, &valid, out);
}

dd_status draw_text_cache_create(const draw_text_host* host, const draw_text_cache_config* config,
                                 const dd_allocator* alloc, draw_text_cache** out)
{
	draw_text_cache_config valid;
	text_plan plan;
	draw_text_cache* cache = NULL;
	uint8_t* block;
	dd_status status;
	if (out == NULL || host == NULL || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	status = text_check(config, &valid);
	if (status != DD_OK)
	{
		return status;
	}
	if (!text_plan_of(&valid, &plan))
	{
		return DD_INVALID_ARGUMENT;
	}
	block = (uint8_t*)dd_alloc(alloc, plan.total);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = text_setup(ld_slice_u8_make(block, plan.total), host, &valid, &cache);
	if (status != DD_OK)
	{
		dd_free(alloc, block, plan.total);
		return status;
	}
	cache->owned_block = block;
	cache->owned_size = plan.total;
	cache->owned = true;
	*out = cache;
	return DD_OK;
}

void draw_text_cache_destroy(draw_text_cache* cache, const dd_allocator* alloc)
{
	if (cache == NULL || !cache->owned)
	{
		return;
	}
	dd_free(alloc, cache->owned_block, cache->owned_size);
}

// ---- Hashing and content --------------------------------------------------------------------------------------------

static uint64_t text_mix(uint64_t h, const uint64_t word)
{
	h ^= word;
	h *= UINT64_C(0x100000001b3);
	return h;
}

static uint64_t text_bits_of(const float v)
{
	uint32_t bits = 0;
	memcpy(&bits, &v, sizeof bits);
	return bits;
}

static uint64_t text_key_of(const text_request* r)
{
	uint64_t h = UINT64_C(0xcbf29ce484222325);
	for (size_t i = 0; i < r->runs.len; ++i)
	{
		h = text_mix(h, r->runs.p[i].begin);
		h = text_mix(h, r->runs.p[i].end);
		h = text_mix(h, r->runs.p[i].font);
	}
	for (size_t i = 0; i < r->text.len; ++i)
	{
		h = text_mix(h, r->text.p[i]);
	}
	h = text_mix(h, (uint64_t)r->style);
	h = text_mix(h, (uint64_t)(uint32_t)r->width);
	h = text_mix(h, (uint64_t)(uint32_t)r->height);
	return h;
}

static uint64_t text_content_hash(draw_glyph_view glyphs, draw_line_view lines, const ld_size extent)
{
	uint64_t h = UINT64_C(0xcbf29ce484222325);
	h = text_mix(h, (uint64_t)(uint32_t)extent.width);
	h = text_mix(h, (uint64_t)(uint32_t)extent.height);
	for (size_t i = 0; i < glyphs.len; ++i)
	{
		h = text_mix(h, glyphs.p[i].face);
		h = text_mix(h, glyphs.p[i].glyph);
		h = text_mix(h, glyphs.p[i].cluster);
		h = text_mix(h, text_bits_of(glyphs.p[i].x));
		h = text_mix(h, text_bits_of(glyphs.p[i].y));
		h = text_mix(h, text_bits_of(glyphs.p[i].advance));
	}
	for (size_t i = 0; i < lines.len; ++i)
	{
		h = text_mix(h, lines.p[i].glyph_first);
		h = text_mix(h, lines.p[i].glyph_count);
		h = text_mix(h, lines.p[i].begin);
		h = text_mix(h, lines.p[i].end);
		h = text_mix(h, text_bits_of(lines.p[i].top));
		h = text_mix(h, text_bits_of(lines.p[i].height));
		h = text_mix(h, text_bits_of(lines.p[i].width));
		h = text_mix(h, lines.p[i].paragraph_end);
	}
	return h;
}

// Rounds half up, as the placement of glyphs does, held to the place limit; zero for a value that is not finite.
static int32_t text_round_half_up(const float v)
{
	int64_t i;
	return draw_text_place_round(v, &i) ? (int32_t)i : 0;
}

static int32_t text_ceil(const float v)
{
	int32_t i = (int32_t)v;
	if ((float)i < v)
	{
		++i;
	}
	return i;
}

// ---- Fonts ----------------------------------------------------------------------------------------------------------

static text_font* text_font_of(draw_text_cache* c, const draw_font font)
{
	if (font == 0 || font > c->font_count)
	{
		return NULL;
	}
	return &c->fonts[font - 1];
}

static draw_face text_face_of(draw_text_cache* c, text_font* f)
{
	if (!f->face_tried)
	{
		draw_face_desc desc;
		f->face_tried = true;
		desc.family = ld_string_make(f->family, f->family_len);
		desc.size = f->size;
		desc.weight = f->weight;
		desc.italic = f->italic;
		desc.cell_size = f->cell_size;
		desc.exact_size = f->exact_size;
		f->face = c->host->face_open(c->host->ctx, &desc);
	}
	return f->face;
}

static dd_status text_metrics_of(draw_text_cache* c, text_font* f, draw_face_metrics* out)
{
	const draw_face face = text_face_of(c, f);
	if (face == 0)
	{
		return DD_UNSUPPORTED;
	}
	if (!f->metrics_known)
	{
		const dd_status status = c->host->face_metrics(c->host->ctx, face, &f->metrics);
		if (status != DD_OK)
		{
			return status;
		}
		f->metrics_known = true;
	}
	*out = f->metrics;
	return DD_OK;
}

dd_status draw_font_make(draw_text_cache* cache, const draw_font_desc* desc, draw_font* out)
{
	text_font f;
	if (cache == NULL || desc == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = 0;
	if (desc->family.len > TEXT_FAMILY_MAX || (desc->family.len != 0 && desc->family.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!(desc->size > 0.0f) || desc->size > 1000000.0f)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(&f, 0, sizeof f);
	if (desc->family.len != 0)
	{
		memcpy(f.family, desc->family.p, desc->family.len);
	}
	f.family_len = (uint32_t)desc->family.len;
	f.size = desc->size;
	f.weight = desc->weight > 0 ? desc->weight : 400;
	f.italic = desc->italic;
	f.cell_size = desc->cell_size;
	f.exact_size = desc->exact_size;
	for (uint32_t i = 0; i < cache->font_count; ++i)
	{
		const text_font* g = &cache->fonts[i];
		if (g->family_len == f.family_len && memcmp(g->family, f.family, f.family_len) == 0 && g->size == f.size &&
		    g->weight == f.weight && g->italic == f.italic && g->cell_size == f.cell_size &&
		    g->exact_size == f.exact_size)
		{
			*out = i + 1;
			return DD_OK;
		}
	}
	if (cache->font_count >= cache->font_cap)
	{
		return DD_LIMIT;
	}
	cache->fonts[cache->font_count] = f;
	++cache->font_count;
	*out = cache->font_count;
	return DD_OK;
}

dd_status draw_font_metrics(draw_text_cache* cache, const draw_font font, draw_font_info* out)
{
	text_font* f;
	draw_face_metrics m;
	ld_size zero_size;
	dd_status status;
	if (cache == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	f = text_font_of(cache, font);
	if (f == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	status = text_metrics_of(cache, f, &m);
	if (status != DD_OK)
	{
		return status;
	}
	out->height = m.line_height;
	out->ascent = m.baseline < 0 ? 0 : (m.baseline > m.line_height ? m.line_height : m.baseline);
	out->descent = m.line_height - out->ascent;
	out->x_height = m.line_height;
	out->avg_char_width = 0;
	status = draw_text_measure(cache, font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr("0"), INT32_MAX, 0, &zero_size);
	if (status == DD_OK)
	{
		out->avg_char_width = zero_size.width;
	}
	return DD_OK;
}

static uint8_t text_lower(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool text_is_generic(const dd_string name)
{
	static const char* const generics[] = {"serif",   "sans-serif", "monospace", "cursive",
	                                       "fantasy", "system-ui",  "emoji",     "math"};
	for (size_t i = 0; i < sizeof generics / sizeof generics[0]; ++i)
	{
		const dd_string g = dd_string_cstr(generics[i]);
		size_t k = 0;
		if (name.len != g.len)
		{
			continue;
		}
		while (k < g.len && text_lower(name.p[k]) == g.p[k])
		{
			++k;
		}
		if (k == g.len)
		{
			return true;
		}
	}
	return false;
}

// The family a name answers to, written into out: a generic name's face of its kind, else the installed name. A
// generic name reaches the host in lower case, as the host's contract has it, whatever case the caller wrote.
static dd_status text_family_answer(draw_text_cache* c, const dd_string name, bool generic, const dd_slice_u8 out,
                                    size_t* len)
{
	uint8_t lower[16];
	if (!generic)
	{
		return c->host->installed_family(c->host->ctx, name, out, len);
	}
	LD_CHECK(name.len <= sizeof lower);
	for (size_t k = 0; k < name.len; ++k)
	{
		lower[k] = text_lower(name.p[k]);
	}
	return c->host->generic_family(c->host->ctx, ld_string_make(lower, name.len), out, len);
}

dd_status draw_font_family_installed(draw_text_cache* cache, const dd_string family, bool* out)
{
	uint8_t buffer[TEXT_FAMILY_MAX + 1];
	size_t len = 0;
	dd_status status;
	if (cache == NULL || out == NULL || (family.len != 0 && family.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = false;
	if (family.len == 0)
	{
		return DD_OK;
	}
	status = text_family_answer(cache, family, text_is_generic(family), ld_slice_u8_make(buffer, sizeof buffer), &len);
	if (status == DD_TOO_SMALL)
	{
		len = 1;
	}
	else if (status != DD_OK)
	{
		return status;
	}
	*out = len != 0;
	return DD_OK;
}

static bool text_is_space(const uint8_t c)
{
	return c == ' ' || c == '\t';
}

dd_status draw_font_family_resolve(draw_text_cache* cache, const dd_string families, const dd_slice_u8 out, size_t* len)
{
	uint8_t buffer[TEXT_FAMILY_MAX + 1];
	size_t start = 0;
	bool found = false;
	size_t answer_len = 0;
	dd_status status;
	if (cache == NULL || len == NULL || (families.len != 0 && families.p == NULL) || (out.len != 0 && out.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	*len = 0;
	while (!found && start <= families.len)
	{
		size_t end = start;
		uint8_t quote = 0;
		size_t from;
		size_t to;
		bool quoted = false;
		for (; end < families.len; ++end)
		{
			const uint8_t ch = families.p[end];
			if (quote != 0)
			{
				if (ch == quote)
				{
					quote = 0;
				}
			}
			else if (ch == '"' || ch == '\'')
			{
				quote = ch;
			}
			else if (ch == ',')
			{
				break;
			}
		}
		from = start;
		to = end;
		while (from < to && text_is_space(families.p[from]))
		{
			++from;
		}
		while (to > from && text_is_space(families.p[to - 1]))
		{
			--to;
		}
		if (to - from >= 2 && (families.p[from] == '"' || families.p[from] == '\'') &&
		    families.p[to - 1] == families.p[from])
		{
			quoted = true;
			++from;
			--to;
		}
		if (to > from)
		{
			const dd_string name = ld_string_make(families.p + from, to - from);
			const bool generic = !quoted && text_is_generic(name);
			if (name.len <= TEXT_FAMILY_MAX)
			{
				status = text_family_answer(cache, name, generic, ld_slice_u8_make(buffer, sizeof buffer), &answer_len);
				if (status != DD_OK && status != DD_TOO_SMALL)
				{
					return status;
				}
				if (answer_len != 0 && answer_len <= sizeof buffer)
				{
					found = true;
				}
			}
		}
		if (found)
		{
			break;
		}
		start = end + 1;
	}
	if (!found)
	{
		status = cache->host->generic_family(cache->host->ctx, dd_string_cstr("sans-serif"),
		                                     ld_slice_u8_make(buffer, sizeof buffer), &answer_len);
		if (status != DD_OK)
		{
			return status;
		}
	}
	*len = answer_len;
	if (out.len < answer_len)
	{
		return DD_TOO_SMALL;
	}
	if (answer_len != 0)
	{
		memcpy(out.p, buffer, answer_len);
	}
	return DD_OK;
}

// ---- The cache of two generations -----------------------------------------------------------------------------------

// A layout's glyphs and lines, its extent and its hash: the cache's own copy, or the host's output in scratch.
typedef struct text_view
{
	draw_glyph_view glyphs;
	draw_line_view lines;
	ld_size extent;
	uint64_t hash;
} text_view;

static bool text_memo_has_room(const draw_text_cache* c, const uint32_t g)
{
	return (uint64_t)c->count[g] * 4u < (uint64_t)c->entries * 3u;
}

static bool text_request_equal(const text_request* a, const text_request* b)
{
	if (a->style != b->style || a->width != b->width || a->height != b->height || a->runs.len != b->runs.len ||
	    !dd_string_eq(a->text, b->text))
	{
		return false;
	}
	for (size_t r = 0; r < a->runs.len; ++r)
	{
		if (a->runs.p[r].begin != b->runs.p[r].begin || a->runs.p[r].end != b->runs.p[r].end ||
		    a->runs.p[r].font != b->runs.p[r].font)
		{
			return false;
		}
	}
	return true;
}

static uint32_t text_slot_of(const uint64_t key, const uint32_t mask)
{
	return (uint32_t)(key ^ (key >> 29)) & mask;
}

static text_memo* text_memo_find(draw_text_cache* c, const uint32_t g, const uint64_t key, const text_request* request)
{
	const uint32_t mask = c->entries - 1;
	uint32_t i = text_slot_of(key, mask);
	for (uint32_t probes = 0; probes < c->entries; ++probes)
	{
		text_memo* e = &c->table[g][i];
		if (!e->used)
		{
			return NULL;
		}
		if (e->key == key && text_request_equal(&e->request, request))
		{
			return e;
		}
		i = (i + 1) & mask;
	}
	return NULL;
}

// Retires the older generation whole and makes it the newer, empty.
static void text_memo_rotate(draw_text_cache* c)
{
	const uint32_t next = c->gen ^ 1u;
	memset(c->table[next], 0, (size_t)c->entries * sizeof(text_memo));
	c->count[next] = 0;
	dd_arena_init(&c->arena[next], c->region[next]);
	c->gen = next;
}

// Forgets every layout and measurement in both generations, for a change they were all made under.
static void text_memo_clear_all(draw_text_cache* c)
{
	for (uint32_t g = 0; g < TEXT_GENERATIONS; ++g)
	{
		memset(c->table[g], 0, (size_t)c->entries * sizeof(text_memo));
		c->count[g] = 0;
		dd_arena_init(&c->arena[g], c->region[g]);
	}
}

dd_status draw_text_icon_font(draw_text_cache* cache, const dd_view_u8 bytes, const dd_string family)
{
	dd_status status;
	if (cache == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (cache->host->icon_font == NULL)
	{
		return DD_UNSUPPORTED;
	}
	status = cache->host->icon_font(cache->host->ctx, bytes, family);
	if (status != DD_OK)
	{
		return status;
	}
	// Each font reopens its face on next use, and the layouts made from the old faces are forgotten.
	for (uint32_t i = 0; i < cache->font_count; ++i)
	{
		cache->fonts[i].face_tried = false;
		cache->fonts[i].face = 0;
		cache->fonts[i].metrics_known = false;
	}
	text_memo_clear_all(cache);
	return DD_OK;
}

// A copy of count records of size bytes into a, or an empty one; null, with ok false, when a refuses it.
static void* text_copy_into(dd_arena* a, const void* from, size_t count, size_t size, size_t align, bool* ok)
{
	size_t bytes;
	void* to;
	if (!*ok || count == 0)
	{
		return NULL;
	}
	if (!dd_mul_size(count, size, &bytes))
	{
		*ok = false;
		return NULL;
	}
	to = dd_arena_alloc_uninit(a, bytes, align);
	if (to == NULL)
	{
		*ok = false;
		return NULL;
	}
	memcpy(to, from, bytes);
	return to;
}

// Stores a layout in the newer generation, copying its request and its data into that generation's arena. Retires the
// older generation once when the newer is full. Null when the layout cannot be kept at all.
static text_memo* text_memo_store(draw_text_cache* c, const uint64_t key, const text_request* request,
                                  const text_view* view)
{
	for (int32_t attempt = 0; attempt < 2; ++attempt)
	{
		const uint32_t g = c->gen;
		if (text_memo_has_room(c, g))
		{
			dd_arena* a = &c->arena[g];
			const dd_arena_mark mark = dd_arena_save(a);
			bool ok = true;
			const draw_text_run* rc = (const draw_text_run*)text_copy_into(a, request->runs.p, request->runs.len,
			                                                               sizeof(draw_text_run),
			                                                               _Alignof(draw_text_run), &ok);
			const uint8_t* tc = (const uint8_t*)text_copy_into(a, request->text.p, request->text.len, 1, 1, &ok);
			const draw_glyph* gc = (const draw_glyph*)text_copy_into(a, view->glyphs.p, view->glyphs.len,
			                                                         sizeof(draw_glyph), _Alignof(draw_glyph), &ok);
			const draw_line* lc = (const draw_line*)text_copy_into(a, view->lines.p, view->lines.len, sizeof(draw_line),
			                                                       _Alignof(draw_line), &ok);
			if (ok)
			{
				const uint32_t mask = c->entries - 1;
				uint32_t i = text_slot_of(key, mask);
				text_memo* e;
				while (c->table[g][i].used)
				{
					i = (i + 1) & mask;
				}
				e = &c->table[g][i];
				memset(e, 0, sizeof *e);
				e->used = true;
				e->key = key;
				e->request = *request;
				e->request.runs.p = rc;
				e->request.text = ld_string_make(tc, request->text.len);
				e->layout.hash = view->hash;
				e->layout.extent = view->extent;
				e->layout.glyphs.p = gc;
				e->layout.glyphs.len = view->glyphs.len;
				e->layout.lines.p = lc;
				e->layout.lines.len = view->lines.len;
				++c->count[g];
				return e;
			}
			dd_arena_restore(a, mark);
		}
		if (attempt == 0)
		{
			text_memo_rotate(c);
		}
	}
	return NULL;
}

// Lays a request out through the host, its runs as spans each in its font's face, into the cache's scratch.
static dd_status text_host_layout(draw_text_cache* c, const text_request* r, text_view* view)
{
	draw_text_request request;
	draw_layout_out out;
	dd_status status;
	if (r->runs.len > c->run_cap)
	{
		return DD_LIMIT;
	}
	for (size_t i = 0; i < r->runs.len; ++i)
	{
		text_font* f = text_font_of(c, r->runs.p[i].font);
		const draw_face face = f != NULL ? text_face_of(c, f) : 0;
		if (face == 0)
		{
			return DD_UNSUPPORTED;
		}
		c->spans[i].begin = r->runs.p[i].begin;
		c->spans[i].end = r->runs.p[i].end;
		c->spans[i].face = face;
	}
	memset(&request, 0, sizeof request);
	request.text = r->text;
	request.spans.p = c->spans;
	request.spans.len = r->runs.len;
	request.width = r->width;
	request.height = r->height;
	request.wrap = false;
	request.align = DRAW_ALIGN_LEFT;
	switch (r->style)
	{
	case DRAW_TEXT_NONE:
	case DRAW_TEXT_SINGLE_LINE: break;
	case DRAW_TEXT_SINGLE_LINE_CENTRE: request.align = DRAW_ALIGN_CENTRE; break;
	case DRAW_TEXT_SINGLE_LINE_FAR: request.align = DRAW_ALIGN_RIGHT; break;
	case DRAW_TEXT_MULTILINE: request.wrap = true; break;
	case DRAW_TEXT_MULTILINE_CENTRE:
		request.wrap = true;
		request.align = DRAW_ALIGN_CENTRE;
		break;
	}
	memset(&out, 0, sizeof out);
	out.glyphs = c->glyphs;
	out.lines = c->lines;
	status = c->host->layout(c->host->ctx, &request, &out);
	if (status == DD_TOO_SMALL)
	{
		return DD_LIMIT;
	}
	if (status != DD_OK)
	{
		return status;
	}
	LD_CHECK(out.glyph_count <= c->glyphs.len && out.line_count <= c->lines.len);
	view->glyphs.p = c->glyphs.p;
	view->glyphs.len = out.glyph_count;
	view->lines.p = c->lines.p;
	view->lines.len = out.line_count;
	view->extent = out.extent;
	view->hash = text_content_hash(view->glyphs, view->lines, out.extent);
	return DD_OK;
}

static void text_view_of_memo(const text_memo* e, text_view* view)
{
	view->glyphs = e->layout.glyphs;
	view->lines = e->layout.lines;
	view->extent = e->layout.extent;
	view->hash = e->layout.hash;
}

static bool text_single_line(const draw_text_style style)
{
	return style != DRAW_TEXT_MULTILINE && style != DRAW_TEXT_MULTILINE_CENTRE;
}

// Normalises equivalent request keys so callers that pass 0, <= 0, INT32_MAX or DRAW_TEXT_NONE hit one entry.
static text_request text_canonical(const text_request* raw)
{
	text_request r = *raw;
	if (r.width <= 0)
	{
		r.width = INT32_MAX;
	}
	if (r.height <= 0 || r.height == INT32_MAX)
	{
		r.height = 0;
	}
	if (r.style == DRAW_TEXT_NONE)
	{
		r.style = DRAW_TEXT_SINGLE_LINE;
	}
	if (text_single_line(r.style) && r.width == INT32_MAX)
	{
		r.style = DRAW_TEXT_SINGLE_LINE;
	}
	return r;
}

// The view of a layout: the cache's own copy when it has one, else the host's output in scratch, copied in on a miss.
static dd_status text_layout_for(draw_text_cache* c, const text_request* request, text_view* view)
{
	const text_request canon = text_canonical(request);
	const uint64_t key = text_key_of(&canon);
	dd_status status;
	text_memo* e = text_memo_find(c, c->gen, key, &canon);
	if (e != NULL)
	{
		text_view_of_memo(e, view);
		return DD_OK;
	}
	e = text_memo_find(c, c->gen ^ 1u, key, &canon);
	if (e != NULL)
	{
		// The older generation's entry is read into scratch before any store can retire it.
		const bool min_known = e->min_known;
		const int32_t min_width = e->min_width;
		text_view copy;
		text_memo* promoted;
		if (e->layout.glyphs.len > c->glyphs.len || e->layout.lines.len > c->lines.len)
		{
			return DD_LIMIT;
		}
		if (e->layout.glyphs.len != 0)
		{
			memcpy(c->glyphs.p, e->layout.glyphs.p, e->layout.glyphs.len * sizeof(draw_glyph));
		}
		if (e->layout.lines.len != 0)
		{
			memcpy(c->lines.p, e->layout.lines.p, e->layout.lines.len * sizeof(draw_line));
		}
		copy.glyphs.p = c->glyphs.p;
		copy.glyphs.len = e->layout.glyphs.len;
		copy.lines.p = c->lines.p;
		copy.lines.len = e->layout.lines.len;
		copy.extent = e->layout.extent;
		copy.hash = e->layout.hash;
		*view = copy;
		promoted = text_memo_store(c, key, &canon, &copy); // a layout the cache cannot keep is laid out again next time
		if (promoted != NULL && min_known)
		{
			promoted->min_known = true;
			promoted->min_width = min_width;
		}
		return DD_OK;
	}
	status = text_host_layout(c, &canon, view);
	if (status != DD_OK)
	{
		return status;
	}
	(void)text_memo_store(c, key, &canon, view); // a layout the cache cannot keep is laid out again next time
	return DD_OK;
}

static bool text_runs_valid(draw_text_cache* c, const draw_text_run_view runs, const dd_string text)
{
	size_t at = 0;
	if (runs.len == 0)
	{
		return text.len == 0;
	}
	if (runs.p == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < runs.len; ++i)
	{
		const draw_text_run* r = &runs.p[i];
		if (r->begin != at || r->end < r->begin || r->end > text.len || text_font_of(c, r->font) == NULL)
		{
			return false;
		}
		at = r->end;
	}
	return at == text.len;
}

// A request of text in one font.
static text_request text_request_of(const draw_text_run* run, const dd_string text, const draw_text_style style,
                                    const int32_t width, const int32_t height)
{
	text_request r;
	r.runs.p = run;
	r.runs.len = 1;
	r.text = text;
	r.style = style;
	r.width = width;
	r.height = height;
	return r;
}

// ---- Measuring ------------------------------------------------------------------------------------------------------

dd_status draw_text_measure(draw_text_cache* cache, const draw_font font, const draw_text_style style,
                            const dd_string text, const int32_t width, const int32_t height, ld_size* out)
{
	draw_text_run run;
	text_request request;
	text_view view;
	dd_status status;
	if (cache == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	out->width = 0;
	out->height = 0;
	if (text.len == 0)
	{
		return DD_OK;
	}
	if (text.p == NULL || text_font_of(cache, font) == NULL || text.len > UINT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	run.begin = 0;
	run.end = (uint32_t)text.len;
	run.font = font;
	request = text_request_of(&run, text, style, width, height);
	status = text_layout_for(cache, &request, &view);
	if (status != DD_OK)
	{
		return status;
	}
	*out = view.extent;
	return DD_OK;
}

// The widest run between break opportunities of the unwrapped layout, a trailing space left out.
static int32_t text_min_content(const dd_string text, const text_view* view, dd_view_u32 breaks)
{
	float best = 0.0f;
	float seg = 0.0f;
	float trail = 0.0f;
	size_t bi = 0;
	for (size_t li = 0; li < view->lines.len; ++li)
	{
		const draw_line* line = &view->lines.p[li];
		const float ended = seg - trail;
		if (ended > best)
		{
			best = ended;
		}
		seg = 0.0f;
		trail = 0.0f;
		for (size_t k = line->glyph_first; k < (size_t)line->glyph_first + line->glyph_count; ++k)
		{
			const draw_glyph* g = &view->glyphs.p[k];
			while (bi < breaks.len && breaks.p[bi] <= g->cluster)
			{
				const float closed = seg - trail;
				if (closed > best)
				{
					best = closed;
				}
				seg = 0.0f;
				trail = 0.0f;
				++bi;
			}
			seg += g->advance;
			if (g->cluster < text.len && text.p[g->cluster] == ' ')
			{
				trail += g->advance;
			}
			else
			{
				trail = 0.0f;
			}
		}
	}
	if (seg - trail > best)
	{
		best = seg - trail;
	}
	return text_ceil(best);
}

dd_status draw_text_min_width(draw_text_cache* cache, const draw_font font, const draw_text_style style,
                              const dd_string text, int32_t* out)
{
	draw_text_run run;
	text_request request;
	text_view view;
	text_memo* e;
	size_t nb = 0;
	dd_status status;
	if (cache == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = 0;
	if (text.len == 0)
	{
		return DD_OK;
	}
	if (text.p == NULL || text_font_of(cache, font) == NULL || text.len > UINT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (text_single_line(style))
	{
		ld_size natural;
		status = draw_text_measure(cache, font, style, text, INT32_MAX, 0, &natural);
		*out = natural.width;
		return status;
	}

	// The unwrapped layout, which the multiline styles share with the single line's, supplies the glyphs.
	run.begin = 0;
	run.end = (uint32_t)text.len;
	run.font = font;
	request = text_request_of(&run, text, DRAW_TEXT_SINGLE_LINE, INT32_MAX, 0);
	status = text_layout_for(cache, &request, &view);
	if (status != DD_OK)
	{
		return status;
	}
	e = text_memo_find(cache, cache->gen, text_key_of(&request), &request);
	if (e != NULL && e->min_known)
	{
		*out = e->min_width;
		return DD_OK;
	}
	status = cache->host->breaks(cache->host->ctx, text, cache->breaks, &nb);
	if (status == DD_TOO_SMALL)
	{
		return DD_LIMIT;
	}
	if (status != DD_OK)
	{
		return status;
	}
	LD_CHECK(nb <= cache->breaks.len);
	*out = text_min_content(text, &view, ld_view_u32_make(cache->breaks.p, nb));
	if (e != NULL)
	{
		e->min_known = true;
		e->min_width = *out;
	}
	return DD_OK;
}

// ---- Layouts --------------------------------------------------------------------------------------------------------

// Copies a view into arena: the layout's record and its glyph and line arrays, all of which the arena holds.
static dd_status text_layout_copy(dd_arena* arena, const text_view* view, const draw_text_layout** out)
{
	draw_text_layout* layout;
	draw_glyph* glyphs = NULL;
	draw_line* lines = NULL;
	layout = (draw_text_layout*)dd_arena_alloc(arena, sizeof *layout, _Alignof(draw_text_layout));
	if (layout == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (view->glyphs.len != 0)
	{
		size_t bytes;
		if (!dd_mul_size(view->glyphs.len, sizeof *glyphs, &bytes))
		{
			return DD_LIMIT;
		}
		glyphs = (draw_glyph*)dd_arena_alloc_uninit(arena, bytes, _Alignof(draw_glyph));
		if (glyphs == NULL)
		{
			return DD_NO_MEMORY;
		}
		memcpy(glyphs, view->glyphs.p, bytes);
	}
	if (view->lines.len != 0)
	{
		size_t bytes;
		if (!dd_mul_size(view->lines.len, sizeof *lines, &bytes))
		{
			return DD_LIMIT;
		}
		lines = (draw_line*)dd_arena_alloc_uninit(arena, bytes, _Alignof(draw_line));
		if (lines == NULL)
		{
			return DD_NO_MEMORY;
		}
		memcpy(lines, view->lines.p, bytes);
	}
	layout->hash = view->hash;
	layout->extent = view->extent;
	layout->glyphs.p = glyphs;
	layout->glyphs.len = view->glyphs.len;
	layout->lines.p = lines;
	layout->lines.len = view->lines.len;
	*out = layout;
	return DD_OK;
}

static dd_status text_build(draw_text_cache* cache, dd_arena* arena, const draw_text_run_view runs,
                            const draw_text_style style, const dd_string text, const int32_t width,
                            const int32_t height, const draw_text_layout** out)
{
	text_view view;
	dd_status status;
	memset(&view, 0, sizeof view);
	if (cache == NULL || arena == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = NULL;
	if (text.len > UINT32_MAX || !text_runs_valid(cache, runs, text))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (text.len != 0)
	{
		text_request request;
		request.runs = runs;
		request.text = text;
		request.style = style;
		request.width = width;
		request.height = height;
		status = text_layout_for(cache, &request, &view);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return text_layout_copy(arena, &view, out);
}

dd_status draw_text_layout_build(draw_text_cache* cache, dd_arena* arena, const draw_font font,
                                 const draw_text_style style, const dd_string text, const int32_t width,
                                 const int32_t height, const draw_text_layout** out)
{
	draw_text_run run;
	draw_text_run_view runs;
	if (cache == NULL || text.len > UINT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	run.begin = 0;
	run.end = (uint32_t)text.len;
	run.font = font;
	runs.p = text.len != 0 ? &run : NULL;
	runs.len = text.len != 0 ? 1 : 0;
	return text_build(cache, arena, runs, style, text, width, height, out);
}

dd_status draw_text_layout_build_runs(draw_text_cache* cache, dd_arena* arena, const draw_text_run_view runs,
                                      const draw_text_style style, const dd_string text, const int32_t width,
                                      const int32_t height, const draw_text_layout** out)
{
	return text_build(cache, arena, runs, style, text, width, height, out);
}

// ---- Carets and hit tests -------------------------------------------------------------------------------------------

// The line that holds offset: the first whose end it does not pass, else the last.
static size_t text_line_of_offset(const draw_text_layout* layout, const uint32_t offset)
{
	for (size_t i = 0; i < layout->lines.len; ++i)
	{
		if (offset <= layout->lines.p[i].end)
		{
			return i;
		}
	}
	return layout->lines.len - 1;
}

static int32_t text_caret_x(const draw_text_layout* layout, const uint32_t offset)
{
	const draw_line* line;
	const draw_glyph* first;
	const draw_glyph* last;
	float start;
	float x = 0.0f;
	bool found = false;
	if (layout->lines.len == 0)
	{
		return 0;
	}
	line = &layout->lines.p[text_line_of_offset(layout, offset)];
	if (line->glyph_count == 0)
	{
		return 0;
	}
	first = &layout->glyphs.p[line->glyph_first];
	last = &layout->glyphs.p[(size_t)line->glyph_first + line->glyph_count - 1];
	start = first->x;
	for (size_t k = line->glyph_first; k < (size_t)line->glyph_first + line->glyph_count; ++k)
	{
		if (layout->glyphs.p[k].cluster >= offset)
		{
			x = layout->glyphs.p[k].x - start;
			found = true;
			break;
		}
	}
	if (!found)
	{
		x = last->x + last->advance - start;
	}
	return text_round_half_up(x);
}

dd_status draw_text_caret_xs(const draw_text_layout* layout, const dd_view_u32 offsets, const dd_slice_i32 out)
{
	if (layout == NULL || out.len != offsets.len)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 0; i < offsets.len; ++i)
	{
		out.p[i] = text_caret_x(layout, offsets.p[i]);
	}
	return DD_OK;
}

dd_status draw_text_hit(const draw_text_layout* layout, const ld_pointf point, uint32_t* offset)
{
	size_t li = 0;
	const draw_line* line;
	float best_distance = 0.0f;
	uint32_t best;
	bool have = false;
	if (layout == NULL || offset == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*offset = 0;
	if (layout->lines.len == 0)
	{
		return DD_OK;
	}
	if (!(point.y < layout->lines.p[0].top))
	{
		li = layout->lines.len - 1;
		for (size_t i = 0; i < layout->lines.len; ++i)
		{
			if (point.y < layout->lines.p[i].top + layout->lines.p[i].height)
			{
				li = i;
				break;
			}
		}
	}
	line = &layout->lines.p[li];
	best = line->begin;
	if (line->glyph_count == 0)
	{
		*offset = best;
		return DD_OK;
	}

	// Candidates: the start of each cluster on the line, and the line's end. The earlier wins a tie.
	for (size_t k = line->glyph_first; k <= (size_t)line->glyph_first + line->glyph_count; ++k)
	{
		uint32_t candidate;
		float cx;
		float d;
		if (k < (size_t)line->glyph_first + line->glyph_count)
		{
			candidate = layout->glyphs.p[k].cluster;
			cx = layout->glyphs.p[k].x;
		}
		else
		{
			const draw_glyph* last = &layout->glyphs.p[(size_t)line->glyph_first + line->glyph_count - 1];
			candidate = line->end;
			cx = last->x + last->advance;
		}
		d = cx - point.x;
		if (d < 0.0f)
		{
			d = -d;
		}
		if (!have || d < best_distance)
		{
			have = true;
			best_distance = d;
			best = candidate;
		}
	}
	if (line->paragraph_end == 0 && best == line->end && line->glyph_count >= 1)
	{
		best = layout->glyphs.p[(size_t)line->glyph_first + line->glyph_count - 1].cluster;
	}
	*offset = best;
	return DD_OK;
}

// ---- The layouts table ----------------------------------------------------------------------------------------------

void draw_text_layouts_clear(draw_text_layouts* table)
{
	if (table == NULL)
	{
		return;
	}
	table->items.p = NULL;
	table->items.len = 0;
	table->count = 0;
	++table->generation;
	if (table->generation == 0)
	{
		table->generation = 1;
	}
}

dd_status draw_text_layouts_add(draw_text_layouts* table, dd_arena* arena, const draw_text_layout* layout,
                                draw_text_layout_ref* out)
{
	uint32_t index;
	if (table == NULL || arena == NULL || layout == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (table->generation == 0)
	{
		table->generation = 1;
	}
	if (!dd_size_to_u32(table->count, &index) || index == UINT32_MAX)
	{
		return DD_LIMIT;
	}
	if (table->count == table->items.len)
	{
		const size_t cap = table->items.len != 0 ? table->items.len * 2 : 8;
		size_t old_bytes;
		size_t new_bytes;
		const draw_text_layout** items;
		if (!dd_mul_size(table->items.len, sizeof(const draw_text_layout*), &old_bytes) ||
		    !dd_mul_size(cap, sizeof(const draw_text_layout*), &new_bytes))
		{
			return DD_LIMIT;
		}
		items = (const draw_text_layout**)dd_arena_grow(arena, (void*)table->items.p, old_bytes, new_bytes,
		                                                _Alignof(const draw_text_layout*));
		if (items == NULL)
		{
			return DD_NO_MEMORY;
		}
		table->items.p = items;
		table->items.len = cap;
	}
	table->items.p[table->count] = layout;
	out->index = index;
	out->generation = table->generation;
	++table->count;
	return DD_OK;
}

const draw_text_layout* draw_text_layouts_get(const draw_text_layouts* table, const draw_text_layout_ref ref)
{
	if (table == NULL || ref.generation == 0 || ref.generation != table->generation || ref.index >= table->count)
	{
		return NULL;
	}
	return table->items.p[ref.index];
}

bool draw_text_layouts_equal(const draw_text_layouts* table_a, const draw_text_layout_ref ref_a,
                             const draw_text_layouts* table_b, const draw_text_layout_ref ref_b)
{
	const draw_text_layout* a = draw_text_layouts_get(table_a, ref_a);
	const draw_text_layout* b = draw_text_layouts_get(table_b, ref_b);
	return a != NULL && b != NULL && a->hash == b->hash;
}

// ---- Glyph quads and the atlas --------------------------------------------------------------------------------------

dd_status draw_text_resolve(draw_atlas* atlas, const draw_text_layout* layout)
{
	dd_status result = DD_OK;
	if (atlas == NULL || layout == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t k = 0; k < layout->glyphs.len; ++k)
	{
		draw_atlas_slot slot;
		const dd_status status = draw_atlas_resolve(atlas, layout->glyphs.p[k].face, layout->glyphs.p[k].glyph, &slot);
		if (status == DD_LIMIT)
		{
			result = DD_LIMIT;
		}
	}
	return result;
}

static draw_color text_colour_for(const uint32_t cluster, const draw_color base, const draw_highlight_view highlights)
{
	for (size_t i = 0; i < highlights.len; ++i)
	{
		const draw_text_highlight* h = &highlights.p[i];
		if ((uint64_t)cluster >= (uint64_t)h->offset && (uint64_t)cluster < (uint64_t)h->offset + h->length)
		{
			return h->colour;
		}
	}
	return base;
}

dd_status draw_text_glyph_quads(const draw_text_layout* layout, const draw_atlas* atlas, const ld_point origin,
                                const draw_color colour, const draw_highlight_view highlights,
                                const draw_glyph_quad_slice out, size_t* count)
{
	size_t n = 0;
	if (layout == NULL || atlas == NULL || count == NULL || (out.len != 0 && out.p == NULL) ||
	    (highlights.len != 0 && highlights.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	*count = 0;
	const bool single_pass = out.len >= layout->glyphs.len;
	for (int32_t pass = single_pass ? 1 : 0; pass < 2; ++pass)
	{
		n = 0;
		for (size_t k = 0; k < layout->glyphs.len; ++k)
		{
			const draw_glyph* g = &layout->glyphs.p[k];
			draw_atlas_slot slot;
			ld_rect box;
			if (draw_atlas_find(atlas, g->face, g->glyph, &slot) != DD_OK ||
			    !draw_text_place_glyph(g, &slot, origin, &box))
			{
				continue;
			}
			if (pass == 1)
			{
				draw_glyph_quad q;
				q.dst = box;
				q.src = slot.rect;
				q.colour = text_colour_for(g->cluster, colour, highlights);
				q.format = slot.format;
				q.page = slot.page;
				out.p[n] = q;
			}
			++n;
		}
		if (pass == 0 && n > out.len)
		{
			*count = n;
			return DD_TOO_SMALL;
		}
	}
	*count = n;
	return DD_OK;
}
