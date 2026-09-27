// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_TILES, Diffractor's item grid: records in tiles of one size, as many across as the width holds, under
// their sections' headings, each drawn from a template - the built-in tile's picture over its title - whose picture is
// asked of the view by key, a texture or pending until the view calls ui_changed. Its minimap stands in for the scroll
// bar: a compact guide about half the old bar's width, the content at its true proportions so that a short list's map
// ends early, each section's label centred on a faint band across it, and a window over what shows that a press or a
// drag moves. The grid itself - selection, keys, the band, rename, drops - is the engine's (items.c).

#include "items.h"

#include <math.h>
#include <string.h>

enum
{
	ZOOM_LEAST = 25,
	ZOOM_MOST = 400
};

static const float picture_share = 0.75f; /* a built-in tile's picture, as a share of its width */

/* ---- Geometry ------------------------------------------------------------------------------------------------- */

static float zoom_of(const ui_tiles_state* s)
{
	return s->zoom > 0.0f ? ui_clampf(s->zoom, (float)ZOOM_LEAST, (float)ZOOM_MOST) / 100.0f : 1.0f;
}

static double ui_maxd(double a, double b)
{
	return a > b ? a : b;
}

static bool title_headings(const ui_def* d)
{
	return d != NULL && (d->flags & UI_TILE_TITLE_HEADINGS) != 0;
}

static float adaptive_map_width(ui_ctx* c, ui_tiles_state* s, float width)
{
	const ui_binding* b = &s->items.binding;
	const ui_template* t = b->template_count != 0 ? b->templates : NULL;
	const float tile = t != NULL && t->width > 0 ? (float)t->width : (float)c->theme->metrics.tile;
	const float columns = floorf(width / (ui_maxf(16.0f, tile * zoom_of(s)) + 4.0f));
	const uint32_t font = ui_font(c, UI_FACE_BODY);
	float label;
	if (s->map_font != 0 && s->map_font == font)
	{
		label = s->map_label;
	}
	else
	{
		const float measured = ceilf(ui_text_size(c, UI_FACE_BODY, (dd_string)DD_STR("88888"), INFINITY, false).width);
		label = ui_clampf(measured, 1.0f, 48.0f);
		s->map_font = font;
		s->map_label = label;
	}
	return ui_maxf(ui_minf(48.0f, ui_maxf(label, floorf(width / 20.0f))), ui_minf(96.0f, 2.0f * columns));
}

/* ui_tiles_state.rows_barred */
enum
{
	ROWS_BARRED = 1,
	ROWS_BARRED_FITS = 2 /* they fit in the barred width, but the full one was tried and overflows */
};

/* Frees any cached justified-rows buffer owned by s. */
static void rows_free(ui_tiles_state* s)
{
	if (s->rows_mem != NULL && s->rows_alloc != NULL)
	{
		s->rows_alloc->free(s->rows_alloc->ctx, s->rows_mem, s->rows_mem_size);
	}
	s->rows_mem = NULL;
	s->rows_mem_size = 0;
	s->rows_alloc = NULL;
	s->row_count = 0;
	s->row_section_count = 0;
	s->row_record_count = 0;
	s->rows_extent = 0.0f;
	s->rows_valid = 0;
	s->rows_barred = 0;
	s->details_fit_valid = false;
}

static float detail_band_height(const ui_ctx* c, const ui_tiles_details* spec)
{
	return (float)(spec->height != 0 ? spec->height : c->theme->metrics.row);
}

static bool detail_fit_alloc_needed(const ui_section* sec)
{
	return sec->details != NULL && (sec->details->flags & UI_TILES_DETAILS_WEIGHTED) == 0 && sec->count != 0;
}

static bool detail_fit_needed(const ui_section* sec)
{
	return detail_fit_alloc_needed(sec) && (sec->flags & UI_SECTION_COLLAPSED) == 0;
}

static void cancel_details(ui_ctx* c, ui_tiles_state* s)
{
	if (s->details_pressed != 0)
	{
		s->details_pressed = 0;
		s->details_resizing = false;
		ui_ctx_release_capture(c);
		ui_ctx_dirty(c);
	}
}

static void detail_fit(ui_ctx* c, const ui_binding* b, const ui_section* sec, const ui_template* t, float* widths)
{
	const ui_tiles_details* spec = sec->details;
	bool measure = false;
	for (uint32_t i = 0; i < spec->count; ++i)
	{
		const ui_tiles_detail_column* col = &spec->columns[i];
		widths[i] = 0.0f;
		if (col->width == 0 && (col->flags & UI_TILES_DETAIL_FILL) == 0)
		{
			const dd_string label = ui_items_field_label(c, &b->fields[col->field - 1]);
			const float arrow = (col->flags & UI_TILES_DETAIL_SORT) != 0 ? (float)c->theme->metrics.icon : 0.0f;
			widths[i] = ui_text_size(c, UI_FACE_BODY, label, INFINITY, false).width + arrow + (float)t->def[0].gap;
			measure = true;
		}
	}
	if (measure)
	{
		const uint32_t end = sec->first + sec->count;
		for (uint32_t i = sec->first; i < end; ++i)
		{
			ui_template_fit_columns(c, t, b, ui_items_record(b, i), spec, widths);
		}
	}
}

static double tile_aspect(const ui_field* field, const uint8_t* record)
{
	uint32_t wh[2];
	if (field == NULL || field->type != UI_TYPE_WH32 || record == NULL)
	{
		return 0.0;
	}
	memcpy(wh, record + field->at, sizeof wh);
	return wh[0] != 0 && wh[1] != 0 ? (double)wh[0] / (double)wh[1] : 0.0;
}

static double row_aspect(const ui_field* aspect_f, bool has_aspect, const ui_binding* b, uint32_t position)
{
	return has_aspect ? tile_aspect(aspect_f, ui_items_record(b, position)) : 0.0;
}

/* A tile's width in a row of height cy: its picture's shape, or the nominal width without one. */
static double tile_width(double aspect, double cy, double nominal)
{
	return aspect > 0.0 ? ui_maxd(20.0, aspect * cy) : nominal;
}

/* Builds or reuses the justified-rows layout for width and stores its pointers in g. Answers whether the cached layout
   served, unchanged. */
static bool rows_at(ui_ctx* c, ui_tiles_state* s, float width, float gap, ui_items_geo* g)
{
	const ui_metrics* m = &c->theme->metrics;
	const ui_binding* b = &s->items.binding;
	const float zoom = zoom_of(s);
	const ui_template* t = b->templates != NULL && b->template_count != 0 ? &b->templates[0] : NULL;
	const uint32_t total_records = (b->records != NULL && b->fields != NULL) ? ui_binding_count(b) : 0u;
	const uint32_t sec_count = b->section_count != 0 ? b->section_count : 1u;
	const ui_field* aspect_f = ui_binding_field(b, UI_USE_ASPECT, 0);
	const bool has_aspect = aspect_f != NULL && aspect_f->type == UI_TYPE_WH32;
	float tile = (float)m->tile * zoom;
	double cy = 0.0;
	ui_items_row_section* row_sections;
	ui_items_cell* row_cells;
	ui_items_row* rows;
	size_t sections_bytes;
	size_t cells_bytes;
	size_t rows_bytes;
	const size_t fit_count = s->details_fit_count;
	const draw_font fit_font = fit_count != 0 ? ui_font(c, UI_FACE_BODY) : 0;
	size_t fit_bytes;
	size_t total_bytes;
	uint8_t* mem = NULL;
	bool cached = false;
	float* fits;

	if (t != NULL && t->width > 0)
	{
		tile = (float)t->width * zoom;
	}
	if (t != NULL && t->height > 0)
	{
		cy = (double)t->height * (double)zoom;
	}
	tile = ui_maxf(tile, 16.0f);
	if (cy <= 0.0)
	{
		cy = (double)tile;
	}

	g->inset = gap;
	g->pad = gap;
	g->gap_x = gap;
	g->gap_y = gap;
	g->section_gap = gap;
	g->width = width;
	g->columns = 1;
	g->cell_width = tile;
	g->cell_height = (float)cy;

	if (!dd_mul_size(sec_count, sizeof(ui_items_row_section), &sections_bytes) ||
	    !dd_mul_size(total_records, sizeof(ui_items_cell), &cells_bytes) ||
	    !dd_mul_size(total_records, sizeof(ui_items_row), &rows_bytes) ||
	    !dd_mul_size(fit_count, sizeof(float), &fit_bytes) || !dd_add_size(sections_bytes, cells_bytes, &total_bytes) ||
	    !dd_add_size(total_bytes, rows_bytes, &total_bytes) || !dd_add_size(total_bytes, fit_bytes, &total_bytes))
	{
		g->rows_extent = 2.0f * gap;
		return false;
	}

	const bool fit_current = fit_count == 0 || (s->details_fit_valid && s->details_fit_font == fit_font &&
	                                            s->details_fit_scale == c->scale && s->details_fit_icon == m->icon);
	if (s->rows_valid != 0 && fit_current && s->rows_mem != NULL && s->rows_width == width && s->rows_zoom == zoom &&
	    s->rows_generation == b->generation && s->row_record_count == total_records &&
	    s->row_section_count == sec_count && s->rows_heading == g->heading)
	{
		uint8_t* base = (uint8_t*)s->rows_mem;
		g->row_sections = (const ui_items_row_section*)base;
		g->row_cells = total_records != 0 ? (const ui_items_cell*)(base + sections_bytes) : NULL;
		g->rows = s->row_count != 0 ? (const ui_items_row*)(base + sections_bytes + cells_bytes) : NULL;
		g->detail_fits = fit_count != 0 ? (const float*)(base + sections_bytes + cells_bytes + rows_bytes) : NULL;
		g->row_count = s->row_count;
		g->row_section_count = s->row_section_count;
		g->rows_extent = s->rows_extent;
		return true;
	}

	if (c->scratch != NULL && c->scratch->alloc != NULL)
	{
		if (s->rows_mem != NULL && s->rows_mem_size >= total_bytes && s->rows_alloc == c->scratch->alloc)
		{
			mem = (uint8_t*)s->rows_mem;
			cached = true;
		}
		else
		{
			rows_free(s);
			mem = (uint8_t*)c->scratch->alloc->alloc(c->scratch->alloc->ctx, total_bytes);
			if (mem != NULL)
			{
				s->rows_mem = mem;
				s->rows_mem_size = total_bytes;
				s->rows_alloc = c->scratch->alloc;
				cached = true;
			}
		}
	}
	if (mem == NULL && c->scratch != NULL)
	{
		mem = (uint8_t*)dd_arena_alloc_uninit(c->scratch, total_bytes, 8);
	}
	if (mem == NULL)
	{
		g->row_sections = NULL;
		g->row_cells = NULL;
		g->rows = NULL;
		g->row_count = 0;
		g->row_section_count = 0;
		g->rows_extent = 2.0f * gap;
		return false;
	}

	row_sections = (ui_items_row_section*)mem;
	row_cells = (ui_items_cell*)(mem + sections_bytes);
	rows = (ui_items_row*)(mem + sections_bytes + cells_bytes);
	fits = fit_count != 0 ? (float*)(mem + sections_bytes + cells_bytes + rows_bytes) : NULL;

	{
		static const double crop_tolerance = 0.05;
		const double avail_cx = ui_maxd(0.0, (double)width - 2.0 * (double)gap);
		const double default_cols = ui_maxd(1.0, avail_cx / cy);
		const double nominal_default = ui_maxd(20.0, avail_cx / default_cols);
		const double cy_min = cy * 0.77;
		double y = (double)gap;
		uint32_t row_count = 0;
		uint32_t sec_idx;
		size_t fit_at = 0;

		for (sec_idx = 0; sec_idx < sec_count; ++sec_idx)
		{
			uint32_t sec_first = 0;
			uint32_t sec_len = total_records;
			bool closed = false;
			bool headed = false;
			const ui_template* detail = NULL;
			const ui_section* sec = NULL;
			uint32_t sec_tag = UINT32_MAX;
			double prev_cy_line = 0.0;
			uint32_t n;
			uint32_t sec_end;

			if (b->section_count != 0)
			{
				sec = &b->sections[sec_idx];
				sec_first = sec->first;
				sec_len = sec->count;
				closed = (sec->flags & UI_SECTION_COLLAPSED) != 0;
				headed = g->heading > 0.0f;
				sec_tag = sec_idx;
				if (sec->detail_template != 0)
				{
					detail = &b->templates[sec->detail_template - 1u];
				}
			}

			row_sections[sec_idx].top = (float)y;
			row_sections[sec_idx].first_row = row_count;
			row_sections[sec_idx].detail_fit = SIZE_MAX;
			if (headed)
			{
				y += (double)g->heading;
			}

			n = sec_first;
			sec_end = sec_first + sec_len;
			if (detail != NULL && !closed)
			{
				const float height = (float)(detail->height > 0 ? detail->height : m->row);
				if (sec->details != NULL && sec_len != 0)
				{
					y += (double)detail_band_height(c, sec->details);
					if (detail_fit_needed(sec) && fits != NULL && fit_at + sec->details->count <= fit_count)
					{
						row_sections[sec_idx].detail_fit = fit_at;
						if (!cached || !s->details_fit_valid || !fit_current)
						{
							detail_fit(c, b, sec, detail, fits + fit_at);
						}
						fit_at += sec->details->count;
					}
				}
				for (; n < sec_end; ++n)
				{
					row_cells[n] = (ui_items_cell){gap, (float)avail_cx, 0.0f};
					rows[row_count++] = (ui_items_row){.first = n,
					                                   .count = 1,
					                                   .section = sec_tag,
					                                   .y = (float)y,
					                                   .height = height};
					y += (double)height;
				}
			}
			while (!closed && n < sec_end)
			{
				double x = 0.0;
				uint32_t col_count = 0;
				const uint32_t line_start = n;

				/* A row takes as many tiles as fit, however many that is. */
				while (n < sec_end)
				{
					const double aspect = has_aspect ? tile_aspect(aspect_f, ui_items_record(b, n)) : 0.0;
					const double cx = aspect > 0.0 ? ui_maxd(20.0, aspect * cy) : nominal_default;
					if (col_count < 1u || x + cx / 1.5 <= avail_cx)
					{
						col_count += 1u;
						n += 1u;
						x += cx;
					}
					else
					{
						break;
					}
				}

				if (col_count > 0u)
				{
					const bool is_end_break = n == sec_end;
					const double gaps_cx = (double)gap * (double)(col_count - 1u);
					double elastic_aspect = 0.0;
					double fixed_cx = 0.0;
					double elastic_cx;
					double cy_fit;
					double cy_max;
					double cy_line;
					double total_width = 0.0;
					double shrink = 1.0;
					bool shrunk = false;
					double x_gap = (double)gap;
					double xx = (double)gap;
					float row_y;
					float row_h;
					uint32_t nn;

					for (nn = 0; nn < col_count; ++nn)
					{
						const double aspect = row_aspect(aspect_f, has_aspect, b, line_start + nn);
						if (aspect > 0.0)
						{
							elastic_aspect += aspect;
						}
						else
						{
							fixed_cx += nominal_default;
						}
					}

					elastic_cx = ui_maxd(0.0, avail_cx - gaps_cx - fixed_cx);
					cy_fit = elastic_aspect > 0.0 ? elastic_cx / elastic_aspect : cy;
					cy_max = is_end_break && prev_cy_line > 0.0 ? prev_cy_line : cy * 1.33;
					cy_line = ui_clampd(cy_fit, cy_min, cy_min > cy_max ? cy_min : cy_max);
					if (cy_line > cy_fit && elastic_cx > 0.0)
					{
						const double tol = cy_fit / (1.0 - crop_tolerance);
						cy_line = ui_maxd(20.0, tol < cy_line ? tol : cy_line);
					}

					for (nn = 0; nn < col_count; ++nn)
					{
						total_width += tile_width(row_aspect(aspect_f, has_aspect, b, line_start + nn), cy_line,
						                          nominal_default);
					}

					if (total_width > avail_cx - gaps_cx && total_width > 0.0)
					{
						const double avail_tiles = ui_maxd(0.0, avail_cx - gaps_cx);
						shrink = avail_tiles / total_width;
						shrunk = true;
					}
					else if (!is_end_break && col_count > 1u)
					{
						x_gap = ui_clampd((avail_cx - total_width) / (double)(col_count - 1u), (double)gap,
						                  (double)gap * 5.5);
					}

					row_y = (float)floor(y + 0.5);
					row_h = ui_maxf(1.0f, (float)floor(cy_line + 0.5));
					for (nn = 0; nn < col_count; ++nn)
					{
						const double aspect = row_aspect(aspect_f, has_aspect, b, line_start + nn);
						double dst = tile_width(aspect, cy_line, nominal_default);
						float x0;
						float x1;
						if (shrunk)
						{
							dst *= shrink;
						}
						x0 = (float)floor(xx + 0.5);
						x1 = (float)floor(xx + dst + 0.5);
						row_cells[line_start + nn].x = x0;
						row_cells[line_start + nn].width = ui_maxf(1.0f, x1 - x0);
						row_cells[line_start + nn].aspect = (float)aspect;
						xx += dst + x_gap;
					}
					rows[row_count].first = line_start;
					rows[row_count].count = col_count;
					rows[row_count].section = sec_tag;
					rows[row_count].y = row_y;
					rows[row_count].height = row_h;
					row_count += 1u;
					y = (double)row_y + (double)row_h + (double)gap;
					prev_cy_line = cy_line;
				}
			}

			row_sections[sec_idx].row_count = row_count - row_sections[sec_idx].first_row;
			if (sec_idx + 1u < sec_count)
			{
				y += (double)gap;
			}
			row_sections[sec_idx].bottom = (float)y;
		}

		g->row_sections = row_sections;
		g->detail_fits = fits;
		g->row_cells = total_records != 0 ? row_cells : NULL;
		g->rows = row_count != 0 ? rows : NULL;
		g->row_count = row_count;
		g->row_section_count = sec_count;
		g->rows_extent = (float)y + gap;
		if (cached)
		{
			s->row_count = row_count;
			s->row_section_count = sec_count;
			s->row_record_count = total_records;
			s->rows_generation = b->generation;
			s->rows_width = width;
			s->rows_zoom = zoom;
			s->rows_heading = g->heading;
			s->rows_extent = g->rows_extent;
			s->rows_valid = 1;
			s->details_fit_valid = true;
			s->details_fit_font = fit_font;
			s->details_fit_scale = c->scale;
			s->details_fit_icon = m->icon;
		}
	}
	return false;
}

/* The grid at a content width: its columns and its cells. */
static void grid_at(ui_ctx* c, const ui_tiles_state* s, float width, float gap, ui_items_geo* g)
{
	const ui_metrics* m = &c->theme->metrics;
	const ui_binding* b = &s->items.binding;
	const float zoom = zoom_of(s);
	const ui_template* t = b->templates != NULL && b->template_count != 0 ? &b->templates[0] : NULL;
	float tile = (float)m->tile * zoom;
	float height = 0.0f;
	uint32_t columns;
	if (t != NULL && t->width > 0)
	{
		tile = (float)t->width * zoom;
	}
	if (t != NULL && t->height > 0)
	{
		height = (float)t->height * zoom;
	}
	tile = ui_maxf(tile, 16.0f);
	columns = width - gap > tile + gap ? (uint32_t)((width - gap) / (tile + gap)) : 1u;
	if (columns == 0)
	{
		columns = 1;
	}
	g->columns = columns;
	g->gap_x = gap;
	g->gap_y = gap;
	g->inset = gap;
	g->pad = gap;
	g->cell_width = ui_maxf(1.0f, (width - gap * (float)(columns + 1)) / (float)columns);
	if (height <= 0.0f)
	{
		height = floorf(g->cell_width * picture_share) + ui_text_line_height(c, UI_FACE_SMALL) + 12.0f;
	}
	g->cell_height = height;
	g->section_gap = gap;
	g->width = width;
}

/* The tiles' geometry within their bounds: the map's room, or the bar's where the content is taller than the room. */
static void strip_geo(ui_tiles_state* s, float gap, ui_items_geo* g)
{
	const ui_binding* b = g->binding;
	const uint32_t count = ui_binding_count(b);
	const uint32_t focus = ui_items_find(&s->items, s->items.focus);
	if (focus != UINT32_MAX)
	{
		s->items.focus_at = focus;
	}
	const ui_template* t = b->template_count != 0 ? b->templates : NULL;
	const float aspect = t != NULL && t->width > 0 && t->height > 0 ? (float)t->width / (float)t->height : 1.0f;
	g->centered_strip = true;
	g->center_column = focus != UINT32_MAX ? focus : 0;
	g->columns = count != 0 ? count : 1;
	g->width = g->area.width;
	g->pad = ui_minf(gap, g->area.height * 0.25f);
	g->gap_x = ui_minf(gap, g->width * 0.125f);
	g->cell_height = g->area.height - 2.0f * g->pad;
	/* Preserve a usable target for both adjacent records even with a tall rail or a narrow viewport. */
	const float room = count > 1 ? (g->width - 2.0f * g->gap_x) / 3.0f : g->width;
	g->cell_width = ui_maxf(1.0f, ui_minf(g->cell_height * aspect, room));
	/* Give painting, hit testing and the visible range the same whole-cell viewport. */
	const float pitch = g->cell_width + g->gap_x;
	const float side = ui_maxf(0.0f, (g->width - g->cell_width) * 0.5f);
	const float margin = g->cell_width < room ? fmodf(side, pitch) : 0.0f;
	g->area.x += margin;
	g->area.width -= 2.0f * margin;
	g->width = g->area.width;
	g->inset = side - margin;
}

static void tiles_geo(ui_ctx* c, const ui_def* d, ui_tiles_state* s, ui_items_geo* g)
{
	const ld_rectf bounds = s->control.bounds;
	const float bar = (float)c->theme->metrics.scroll_bar;
	const float gap = (float)(d != NULL && d->gap != 0 ? d->gap : c->theme->metrics.tile_gap);
	const bool justified = d != NULL && (d->style & UI_TILES_JUSTIFIED) != 0;
	const bool adaptive = s->minimap == UI_TILES_MINIMAP_ADAPTIVE;
	const float overflow_bar = adaptive ? adaptive_map_width(c, s, bounds.width) : bar;
	const bool scroll_bar = adaptive || s->minimap == UI_TILES_MINIMAP_NONE;
	memset(g, 0, sizeof *g);
	g->binding = &s->items.binding;
	g->items = &s->items;
	g->mode = justified ? UI_ITEMS_ROWS : UI_ITEMS_GRID;
	g->area = bounds;
	if (d != NULL && d->style == UI_TILES_STRIP)
	{
		strip_geo(s, gap, g);
		return;
	}
	if (g->binding->section_count != 0)
	{
		g->heading = title_headings(d) ? ui_text_line_height(c, UI_FACE_TITLE) + 48.0f
		                               : (float)c->theme->metrics.section;
	}
	if (s->minimap != UI_TILES_MINIMAP_NONE && !adaptive)
	{
		g->area.width = ui_maxf(0.0f, bounds.width - floorf((float)c->theme->metrics.minimap * 0.5f));
	}
	if (justified)
	{
		const float full = g->area.width;
		const bool can_inset = scroll_bar && overflow_bar > 0.0f && full > overflow_bar;
		/* Try the barred width first whenever the previous layout used it for this viewport, even across a rebuild,
		   so a list taller than its room is not laid out twice. */
		const uint8_t barred = s->rows_barred;
		const bool was_barred = can_inset && barred != 0 && s->rows_full_width == full &&
		                        s->rows_area_height == g->area.height;
		uint8_t outcome = ROWS_BARRED;
		if (was_barred)
		{
			const bool current = rows_at(c, s, full - overflow_bar, gap, g);
			if (current && barred == ROWS_BARRED_FITS)
			{
				outcome = ROWS_BARRED_FITS;
			}
			else if (ui_items_extent(g) <= g->area.height)
			{
				(void)rows_at(c, s, full, gap, g);
				if (ui_items_extent(g) > g->area.height)
				{
					(void)rows_at(c, s, full - overflow_bar, gap, g);
					outcome = ROWS_BARRED_FITS;
				}
			}
		}
		else
		{
			(void)rows_at(c, s, full, gap, g);
			if (can_inset && ui_items_extent(g) > g->area.height)
			{
				(void)rows_at(c, s, full - overflow_bar, gap, g);
			}
		}
		s->rows_full_width = full;
		s->rows_area_height = g->area.height;
		s->rows_barred = g->width < full ? outcome : 0u;
	}
	else
	{
		grid_at(c, s, g->area.width, gap, g);
		if (scroll_bar && overflow_bar > 0.0f && ui_items_extent(g) > g->area.height && g->area.width > overflow_bar)
		{
			grid_at(c, s, g->area.width - overflow_bar, gap, g);
		}
	}
	if (adaptive)
	{
		g->area.width = g->width;
	}
	g->offset = ui_scroller_offset(&s->items.scroll);
}

static ld_rectf map_rect(const ui_items_call* k)
{
	const ld_rectf b = k->control->bounds;
	return ui_rectf(b.x + k->geo.area.width, b.y, b.width - k->geo.area.width, b.height);
}

static ld_rectf caption_rect(ui_ctx* c, ld_rectf cell)
{
	const float h = ui_minf(cell.height, ui_text_line_height(c, UI_FACE_SMALL) + 4.0f);
	return ui_rectf(cell.x, cell.y + cell.height - h, cell.width, h);
}

static const ui_template* tiles_detail(const ui_items_call* k, uint32_t section)
{
	const ui_binding* b = &k->items->binding;
	if ((k->d->style & UI_TILES_JUSTIFIED) != 0 && section < b->section_count)
	{
		const uint32_t detail = b->sections[section].detail_template;
		return detail != 0 ? &b->templates[detail - 1u] : NULL;
	}
	return NULL;
}

typedef struct detail_columns
{
	const ui_section* section;
	ld_rectf band;
	ld_rectf visible;
	float x;
	float pad;
	float widths[UI_TEMPLATE_ROWS];
	uint32_t fill;
} detail_columns;

static const ui_tiles_details* detail_spec(const ui_items_call* k, uint32_t i)
{
	const ui_items_geo* g = &k->geo;
	return i < g->row_section_count && i < g->binding->section_count && g->row_sections[i].row_count != 0
	           ? g->binding->sections[i].details
	           : NULL;
}

static bool detail_geometry(const ui_items_call* k, uint32_t i, detail_columns* out)
{
	const ui_items_geo* g = &k->geo;
	const ui_tiles_details* spec = detail_spec(k, i);
	if (spec == NULL)
	{
		return false;
	}
	const ui_template* detail = tiles_detail(k, i);
	if (detail == NULL)
	{
		return false;
	}
	const ui_items_row_section* rows = &g->row_sections[i];
	const ui_items_row* first = &g->rows[rows->first_row];
	const ui_items_row* last = &g->rows[rows->first_row + rows->row_count - 1u];
	const ui_items_cell* cell = &g->row_cells[first->first];
	const ui_def* root = detail->def;
	const ui_tiles_state* s = k->self;
	const float height = detail_band_height(k->c, spec);
	const float inset = (float)(root->pad + root->pad_x);
	const float room = ui_maxf(0.0f, cell->width - 2.0f * inset);
	float top = first->y - height;
	memset(out, 0, sizeof *out);
	out->section = &g->binding->sections[i];
	out->fill = UINT32_MAX;
	if ((spec->flags & UI_TILES_DETAILS_PINNED) != 0)
	{
		top = ui_clampf(g->offset.y, top, ui_maxf(top, last->y + last->height - height));
	}
	out->band = ui_items_to_view(g, ui_rectf(cell->x, top, cell->width, height));
	out->visible = ld_rectf_intersect(out->band, g->area);
	out->x = out->band.x + inset;
	out->pad = (float)root->gap * 0.5f;
	if ((spec->flags & UI_TILES_DETAILS_WEIGHTED) != 0)
	{
		uint32_t total = spec->columns[0].weight;
		uint32_t count = 1;
		float needs = (float)spec->columns[0].min_width;
		for (; count < spec->count; ++count)
		{
			needs += (float)spec->columns[count].min_width;
			if (needs > room)
			{
				break;
			}
			total += spec->columns[count].weight;
		}
		uint32_t weight = 0;
		float used = 0.0f;
		for (uint32_t col = 0; col < count; ++col)
		{
			weight += spec->columns[col].weight;
			const float end = col + 1 == count ? room : floorf(room * (float)weight / (float)total);
			out->widths[col] = end - used;
			used = end;
		}
	}
	else
	{
		float fill = 0.0f;
		for (uint32_t col = 0; col < spec->count; ++col)
		{
			if ((spec->columns[col].flags & UI_TILES_DETAIL_FILL) != 0)
			{
				out->fill = col;
				fill = ui_minf(room, (float)spec->columns[col].min_width);
			}
		}
		float left = room - fill;
		const float* fit = g->detail_fits != NULL && rows->detail_fit != SIZE_MAX ? g->detail_fits + rows->detail_fit
		                                                                          : NULL;
		for (uint32_t col = 0; col < spec->count; ++col)
		{
			const ui_tiles_detail_column* desc = &spec->columns[col];
			if (col != out->fill)
			{
				const float wanted = s->details_resizing && s->details_pressed == desc->key
				                         ? s->details_preview
				                         : (desc->width != 0 ? (float)desc->width
				                                             : (fit != NULL ? ceilf(fit[col]) : 0.0f));
				out->widths[col] = ui_minf(left, ui_maxf((float)desc->min_width, wanted));
				left -= out->widths[col];
			}
		}
		if (out->fill != UINT32_MAX)
		{
			out->widths[out->fill] = left + fill;
		}
	}
	return true;
}

static uint32_t detail_section_at(const ui_items_geo* g, float y)
{
	uint32_t first = 0;
	uint32_t end = g->row_section_count;
	while (first < end)
	{
		const uint32_t mid = first + (end - first) / 2u;
		if (g->row_sections[mid].bottom <= y)
		{
			first = mid + 1u;
		}
		else
		{
			end = mid;
		}
	}
	return first;
}

static ld_rectf detail_cell(const detail_columns* cols, uint32_t column, float x)
{
	return ui_rectf(x, cols->band.y, cols->widths[column], cols->band.height);
}

typedef bool detail_visit_fn(void* ctx, const detail_columns* columns);

static void details_visit(const ui_items_call* k, detail_visit_fn* visit, void* ctx)
{
	const ui_items_geo* g = &k->geo;
	const float bottom = g->offset.y + g->area.height;
	for (uint32_t i = detail_section_at(g, g->offset.y); i < g->row_section_count && g->row_sections[i].top < bottom;
	     ++i)
	{
		detail_columns cols;
		if (detail_geometry(k, i, &cols) && cols.visible.width > 0.0f && cols.visible.height > 0.0f &&
		    !visit(ctx, &cols))
		{
			break;
		}
	}
}

/* Which column a divider grows, on the side away from the column that gives up its room. */
static uint32_t detail_divider(const detail_columns* cols, uint32_t left, uint32_t right)
{
	if (cols->fill == UINT32_MAX)
	{
		return UINT32_MAX;
	}
	const uint32_t col = right <= cols->fill ? left : right;
	return (cols->section->details->columns[col].flags & UI_TILES_DETAIL_RESIZE) != 0 ? col : UINT32_MAX;
}

static uint32_t detail_hit(const detail_columns* cols, float at, bool* resize)
{
	float x = cols->x;
	uint32_t left = UINT32_MAX;
	uint32_t hit = UINT32_MAX;
	*resize = false;
	for (uint32_t col = 0; col < cols->section->details->count; ++col)
	{
		const float w = cols->widths[col];
		if (w <= 0.0f)
		{
			continue;
		}
		if (left != UINT32_MAX && fabsf(at - x) <= 4.0f)
		{
			const uint32_t divider = detail_divider(cols, left, col);
			if (divider != UINT32_MAX)
			{
				*resize = true;
				return divider;
			}
		}
		if (at >= x && at < x + w)
		{
			hit = col;
		}
		x += w;
		left = col;
	}
	return hit;
}

/* Where a tile's title lies: its overlay or its template's title row. */
static ld_rectf tiles_title(const ui_items_call* k, uint32_t position, ld_rectf cell)
{
	const ui_binding* b = &k->items->binding;
	const uint32_t section = ui_binding_section(b, position);
	const ui_template* detail = tiles_detail(k, section);
	const ui_template* t = detail != NULL ? detail : ui_template_choose(b, position, ui_template_tile());
	ld_rectf out;
	if (detail == NULL && (k->d->flags & UI_TILE_CAPTIONS) != 0)
	{
		out = caption_rect(k->c, cell);
		out.x += 3.0f;
		out.width = ui_maxf(0.0f, out.width - 6.0f);
		return out;
	}
	detail_columns cols;
	const uint8_t* record = ui_items_record(b, position);
	if (detail_geometry(k, section, &cols))
	{
		const ui_template_columns columns = {cols.section->details, cols.widths};
		if (ui_template_find_columns(k->c, t, b, record, cell, UI_USE_TITLE, &columns, &out))
		{
			return out;
		}
	}
	else if (ui_template_find(k->c, t, b, record, cell, UI_USE_TITLE, &out))
	{
		return out;
	}
	return ui_rectf(cell.x, cell.y + cell.height - ui_text_line_height(k->c, UI_FACE_SMALL) - 4.0f, cell.width,
	                ui_text_line_height(k->c, UI_FACE_SMALL));
}

static void tiles_call(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_tiles_state* s, ui_items_call* k)
{
	memset(k, 0, sizeof *k);
	k->c = c;
	k->input = input;
	k->d = d;
	k->control = &s->control;
	k->items = &s->items;
	k->kind = UI_TILES;
	k->role = UI_ROLE_LIST_ITEM;
	k->title = tiles_title;
	k->self = s;
	k->no_bar = s->minimap != 0 || d->style == UI_TILES_STRIP;
	k->gallery_selection = s->gallery_selection;
	k->stop_at_ends = s->stop_at_ends;
	k->selection_pin = s->selection_pin;
	tiles_geo(c, d, s, &k->geo);
}

static ld_rectf heading_title_box(const ui_items_call* k, const ui_section* sec, ld_rectf rect)
{
	const ui_metrics* m = &k->c->theme->metrics;
	const float pad = title_headings(k->d) ? 16.0f : (float)m->pad_x;
	const float start = pad + (ui_items_section_heading_key(k, sec) != 0 ? (float)(m->icon + m->gap) : 0.0f);
	return ui_rectf(rect.x + start, rect.y, ui_maxf(0.0f, rect.width - start - pad), rect.height);
}

/* Share the heading's action bounds between drawing, pointer input and snapshots. */
static ld_rectf heading_actions(const ui_items_call* k, const ui_section* sec, ld_rectf rect,
                                ld_rectf boxes[UI_SECTION_ACTIONS])
{
	const ui_metrics* m = &k->c->theme->metrics;
	const bool title = title_headings(k->d);
	const float margin = title ? 8.0f : 0.0f;
	float right = rect.x + rect.width - margin;
	const float left = heading_title_box(k, sec, rect).x;
	const float button = title ? ui_minf((float)m->section, rect.height) : rect.height;
	const float y = rect.y + (rect.height - button) * 0.5f;
	ld_rectf heading = rect;
	memset(boxes, 0, sizeof(*boxes) * UI_SECTION_ACTIONS);
	for (uint32_t i = UI_SECTION_ACTIONS; i > 0; --i)
	{
		const ui_section_action* a = &sec->actions[i - 1u];
		if (a->key != 0 && a->icon != 0 && right - button >= left)
		{
			right -= button;
			boxes[i - 1u] = ui_rectf(right, y, button, button);
		}
	}
	heading.width = ui_maxf(0.0f, right - rect.x);
	for (uint32_t i = 0; i < UI_SECTION_ACTIONS; ++i)
	{
		const ui_section_action* a = &sec->actions[i];
		if (a->key != 0 && a->icon == 0)
		{
			if (title)
			{
				const ld_rectf box = heading_title_box(k, sec, heading);
				const float width = ui_text_size(k->c, UI_FACE_TITLE, a->name, INFINITY, false).width;
				const float height = ui_minf(ui_text_line_height(k->c, UI_FACE_TITLE) + 8.0f, rect.height);
				boxes[i] = ui_rectf(box.x, rect.y + (rect.height - height) * 0.5f, ui_minf(width + 4.0f, box.width),
				                    height);
			}
			else
			{
				uint8_t store[24];
				ld_string_buf count = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
				ld_string_buf_add_u64(&count, sec->count);
				right -= (float)(m->pad_x + m->gap) +
				         ui_text_size(k->c, UI_FACE_SMALL, ld_string_buf_text(&count), INFINITY, false).width;
				const float width = ui_text_size(k->c, UI_FACE_BODY, a->name, INFINITY, false).width;
				boxes[i] = ui_rectf(left, rect.y, ui_maxf(0.0f, ui_minf(width + 4.0f, right - left)), rect.height);
			}
			break;
		}
	}
	return heading;
}

static const ui_section_action* heading_action_at(const ui_items_call* k, ui_items_spot spot, ld_pointf at,
                                                  ld_rectf* bounds)
{
	const ui_binding* b = &k->items->binding;
	if (spot.kind == UI_ITEMS_SPOT_HEADING && spot.section < b->section_count)
	{
		const ui_section* sec = &b->sections[spot.section];
		ld_rectf boxes[UI_SECTION_ACTIONS];
		(void)heading_actions(k, sec, ui_items_to_view(&k->geo, spot.rect), boxes);
		for (uint32_t i = 0; i < UI_SECTION_ACTIONS; ++i)
		{
			if (sec->actions[i].key != 0 && boxes[i].width > 0.0f && ld_rectf_contains(boxes[i], at))
			{
				*bounds = boxes[i];
				return &sec->actions[i];
			}
		}
	}
	return NULL;
}

static void tiles_section_snapshot(const ui_items_call* k, ui_snapshot_ctx* sc, const ui_items_spot* spot)
{
	const ui_tiles_state* s = (const ui_tiles_state*)k->self;
	if (spot->section >= k->items->binding.section_count)
	{
		return;
	}
	const ui_section* sec = &k->items->binding.sections[spot->section];
	ld_rectf boxes[UI_SECTION_ACTIONS];
	(void)heading_actions(k, sec, ui_items_to_view(&k->geo, spot->rect), boxes);
	for (uint32_t i = 0; i < UI_SECTION_ACTIONS; ++i)
	{
		const ui_section_action* a = &sec->actions[i];
		const ld_rectf bounds = ld_rectf_intersect(boxes[i], k->geo.area);
		if (a->key != 0 && bounds.width > 0.0f && bounds.height > 0.0f)
		{
			const bool disabled = (a->flags & UI_SECTION_ACTION_DISABLED) != 0;
			const bool focused = s->action_focus == a->key && ui_ctx_focused(k->c);
			ui_snapshot_entry e = {.key = a->key,
			                       .role = a->icon != 0 ? UI_ROLE_BUTTON : UI_ROLE_LINK,
			                       .name = a->name,
			                       .bounds = bounds,
			                       .actions = disabled ? 0 : UI_CAN_PRESS,
			                       .state = disabled ? UI_STATE_DISABLED : UI_STATE_FOCUSABLE};
			if (focused)
			{
				e.state |= UI_STATE_FOCUSED;
			}
			if ((a->flags & UI_SECTION_ACTION_CHECKABLE) != 0)
			{
				e.state |= UI_STATE_CHECKABLE;
				if ((a->flags & UI_SECTION_ACTION_CHECKED) != 0)
				{
					e.state |= UI_STATE_CHECKED;
				}
			}
			(void)ui_snapshot_add(sc, &e);
		}
	}
}

static void paint_heading_actions(ui_paint* p, const ui_items_call* k, const ui_items_spot* spot, ld_rectf rect,
                                  ui_items_heading h)
{
	const ui_tiles_state* s = (const ui_tiles_state*)k->self;
	const ui_theme* t = k->c->theme;
	const bool title = title_headings(k->d);
	const ui_section* sec = &k->items->binding.sections[spot->section];
	ld_rectf boxes[UI_SECTION_ACTIONS];
	const ld_rectf heading = heading_actions(k, sec, rect, boxes);
	for (uint32_t i = 0; i < UI_SECTION_ACTIONS; ++i)
	{
		if (sec->actions[i].key != 0 && sec->actions[i].icon == 0 && boxes[i].width > 0.0f)
		{
			h.title = (dd_string){0};
		}
	}
	ui_paint_rect(p, rect, t->section);
	if (title)
	{
		const ld_rectf box = heading_title_box(k, sec, heading);
		if (h.closable)
		{
			const float side = (float)t->metrics.icon;
			ui_paint_chevron(p,
			                 ui_rectf(box.x - side - (float)t->metrics.gap, box.y + (box.height - side) * 0.5f, side,
			                          side),
			                 h.closed ? UI_RIGHT : UI_BOTTOM, t->section_text);
		}
		ui_items_paint_line(p, box, UI_FACE_TITLE, h.title, t->section_text, UI_JUSTIFY_START);
	}
	else
	{
		ui_items_paint_heading(p, k, heading, &h);
	}
	for (uint32_t i = 0; i < UI_SECTION_ACTIONS; ++i)
	{
		const ui_section_action* a = &sec->actions[i];
		const ld_rectf box = boxes[i];
		if (a->key == 0 || box.width <= 0.0f)
		{
			continue;
		}
		const bool disabled = (a->flags & UI_SECTION_ACTION_DISABLED) != 0;
		const bool checked = (a->flags & UI_SECTION_ACTION_CHECKED) != 0;
		const bool hot = s->action_hot == a->key && ui_ctx_hot(k->c);
		const ld_rectf inner = ui_rectf_inset(box, 2.0f);
		if (!disabled && (hot || checked))
		{
			ui_paint_round(p, inner, (float)t->metrics.radius,
			               s->action_pressed == a->key || checked ? t->button_pressed : t->button_hover);
		}
		if (a->icon != 0)
		{
			ui_paint_icon(p, box, a->icon, UI_FACE_ICONS, disabled ? t->text_muted : t->section_text);
		}
		else
		{
			ui_items_paint_line(p, box, title ? UI_FACE_TITLE : UI_FACE_BODY, a->name,
			                    hot && !disabled ? t->accent : t->section_text, UI_JUSTIFY_START);
		}
		if (s->action_focus == a->key && ui_ctx_focused(k->c))
		{
			ui_paint_focus_ring(p, inner, (float)t->metrics.radius);
		}
	}
}

/* ---- The minimap ---------------------------------------------------------------------------------------------- */

ui_color ui_tiles_title_color(const ui_theme* theme, const ui_binding* b, const uint8_t* record, ui_color fallback)
{
	const ui_field* field = ui_binding_field(b, UI_USE_COLOR, 0);
	const ui_color tint = field != NULL && record != NULL ? (ui_color)ui_field_u64(field, record) : 0;
	if (tint == 0)
	{
		return fallback;
	}
	return theme->dark ? tint : draw_color32_darken(tint, 0.55f);
}

/* How the content maps onto the minimap: across at its width, down at the same scale - the content's true proportion -
   held to the room, so that a short list's map ends early. */
typedef struct map_scale
{
	ld_rectf map; /* where the map lies, in the view's dips */
	float x;      /* map dips to a content dip */
	float y;
	float height;  /* the map's drawn height */
	float content; /* the content's height */
} map_scale;

static map_scale map_of(const ui_items_call* k)
{
	map_scale m;
	m.map = map_rect(k);
	m.content = (float)k->items->scroll.content.height;
	m.x = k->geo.width > 0.0f ? m.map.width / k->geo.width : 0.0f;
	m.height = ui_minf(m.map.height, m.content * m.x);
	m.y = m.content > 0.0f ? m.height / m.content : 0.0f;
	return m;
}

typedef struct map_walk
{
	ui_paint* p;
	map_scale m;
	ui_color ink;
	ui_color band;
} map_walk;

/* A content rectangle on the map, at least a dip each way, the dip at its left and the one below it kept clear where it
   is large enough to spare them, so that entries side by side and rows never run together. */
static ld_rectf map_block(const map_scale* m, ld_rectf r)
{
	float x = m->map.x + r.x * m->x;
	float y = m->map.y + r.y * m->y;
	float w = r.width * m->x;
	float h = r.height * m->y;
	if (w >= 2.0f)
	{
		x += 1.0f;
		w -= 1.0f;
	}
	else
	{
		w = 1.0f;
	}
	if (h >= 2.0f)
	{
		h -= 1.0f;
	}
	else
	{
		h = 1.0f;
	}
	return ui_rectf(x, y, w, ui_minf(h, m->map.y + m->height - y));
}

/* Group rows that are too small to draw individually. Paint in map coordinates so work is bounded by its height. */
static void map_dense_rows(map_walk* w, ld_rectf r)
{
	const ld_rectf block = map_block(&w->m, r);
	const ui_color soft = ui_items_fade(w->ink, 0.5f);
	for (float y = 0.0f; y < block.height; y += 2.0f)
	{
		ui_paint_rect(w->p, ui_rectf(block.x, block.y + y, block.width, ui_minf(1.0f, block.height - y)), w->ink);
		if (y + 1.0f < block.height)
		{
			ui_paint_rect(w->p,
			              ui_rectf(block.x, block.y + y + 1.0f, block.width, ui_minf(1.0f, block.height - y - 1.0f)),
			              soft);
		}
	}
}

/* A cell each where cells have room on the map, a row each where rows do, or bands when the rows are compressed. */
static void map_section(map_walk* w, const ui_items_geo* g, uint32_t count, float rows_top)
{
	const map_scale* m = &w->m;
	const uint32_t columns = g->columns != 0 ? g->columns : 1;
	const uint32_t rows = count / columns + (count % columns != 0 ? 1u : 0u);
	const float pitch = g->cell_height + g->gap_y;
	const float across = g->cell_width + g->gap_x;
	const uint32_t full = count / columns;
	const uint32_t rest = count % columns;
	uint32_t r;
	if (rows == 0)
	{
		return;
	}
	if (pitch * m->y >= 2.0f)
	{
		const float top = m->map.y;
		for (r = 0; r < rows; ++r)
		{
			const float y = rows_top + (float)r * pitch;
			const uint32_t in_row = r < full ? columns : rest;
			if (m->map.y + y * m->y >= top + m->height)
			{
				break;
			}
			if (across * m->x >= 3.0f)
			{
				uint32_t col;
				for (col = 0; col < in_row; ++col)
				{
					const ld_rectf cell = ui_rectf(g->inset + (float)col * across, y, g->cell_width, g->cell_height);
					ui_paint_rect(w->p, map_block(m, cell), w->ink);
				}
			}
			else
			{
				ui_paint_rect(w->p,
				              map_block(m, ui_rectf(g->inset, y, (float)in_row * across - g->gap_x, g->cell_height)),
				              w->ink);
			}
		}
		return;
	}
	if (full != 0)
	{
		const ld_rectf block = ui_rectf(g->inset, rows_top, (float)columns * across - g->gap_x, (float)full * pitch);
		map_dense_rows(w, block);
	}
	if (rest != 0)
	{
		ui_paint_rect(w->p,
		              map_block(m, ui_rectf(g->inset, rows_top + (float)full * pitch, (float)rest * across - g->gap_x,
		                                    g->cell_height)),
		              w->ink);
	}
}

static float map_grid_end(const ui_items_geo* g, float rows_top, uint32_t count, bool closed, bool last)
{
	const uint32_t columns = g->columns != 0 ? g->columns : 1;
	const uint32_t rows = closed ? 0 : count / columns + (count % columns != 0 ? 1u : 0u);
	return rows_top + (float)rows * (g->cell_height + g->gap_y) + (last ? 0.0f : g->section_gap);
}

/* Find the logical section under the pointer, not the enlarged heading ink of a compressed band. */
static uint64_t map_tooltip_at(const ui_items_call* k, const map_scale* m, ld_pointf at, ld_rectf* area)
{
	const ui_items_geo* g = &k->geo;
	const ui_binding* b = g->binding;
	const float y = at.y;
	float top = g->pad;
	float bottom = top;
	uint32_t i = 0;
	*area = m->map;
	if (m->y <= 0.0f || !ld_rectf_contains(m->map, at) || y >= m->map.y + m->height || b->section_count == 0)
	{
		return 0;
	}
	if (g->mode == UI_ITEMS_ROWS)
	{
		uint32_t hi = g->row_section_count;
		while (i < hi)
		{
			const uint32_t mid = i + (hi - i) / 2u;
			if (y >= m->map.y + g->row_sections[mid].bottom * m->y)
			{
				i = mid + 1u;
			}
			else
			{
				hi = mid;
			}
		}
		if (i >= g->row_section_count)
		{
			return 0;
		}
		top = g->row_sections[i].top;
		bottom = g->row_sections[i].bottom;
	}
	else
	{
		for (; i < b->section_count; ++i)
		{
			const ui_section* sec = &b->sections[i];
			bottom = map_grid_end(g, top + g->heading, sec->count, (sec->flags & UI_SECTION_COLLAPSED) != 0,
			                      i + 1u == b->section_count);
			if (y < m->map.y + bottom * m->y)
			{
				break;
			}
			top = bottom;
		}
	}
	const float lo = m->map.y + top * m->y;
	const float hi = ui_minf(m->map.y + bottom * m->y, m->map.y + m->height);
	if (i >= b->section_count || y < lo || y >= hi || b->sections[i].key == 0)
	{
		return 0;
	}
	*area = ui_rectf(m->map.x, lo, m->map.width, hi - lo);
	return b->sections[i].key;
}

static void map_tooltip_changed(ui_ctx* c, const ui_def* d, ui_tiles_state* s)
{
	ld_rectf was;
	const uint64_t key = ui_ctx_tooltip_subject(c, UI_TOOLTIP_MINIMAP_SECTION, &was);
	if (key != 0)
	{
		ui_items_call k;
		ld_rectf area;
		tiles_call(c, NULL, d, s, &k);
		const map_scale m = map_of(&k);
		const ld_pointf at = ui_pointf(was.x + was.width * 0.5f, was.y + was.height * 0.5f);
		if (s->minimap == UI_TILES_MINIMAP_NONE || m.content != ui_items_extent(&k.geo) ||
		    map_tooltip_at(&k, &m, at, &area) != key || area.x != was.x || area.y != was.y || area.width != was.width ||
		    area.height != was.height)
		{
			ui_ctx_tooltip_cancel(c, UI_TOOLTIP_MINIMAP_SECTION);
		}
	}
}

static void map_selection(map_walk* w, ui_items_call* k)
{
	const ui_items* items = k->items;
	const ui_binding* b = &items->binding;
	uint32_t left = items->selected;
	if (!k->gallery_selection || left == 0)
	{
		return;
	}
	const uint32_t count = ui_binding_count(b);
	/* The usual single selection needs only its cached position, even on a very dense map. */
	const bool single = left == 1 && items->focus_at < count && ui_items_selected(items, b, items->focus_at);
	const ui_items_geo* g = &k->geo;
	const bool in_rows = g->mode == UI_ITEMS_ROWS && !single;
	uint32_t row = 0;
	uint32_t seen = UINT32_MAX;
	bool marked = false; /* the row's pixel already has its stripe */
	float last_y = -1.0f;
	for (uint32_t i = single ? items->focus_at : 0; i < count && left != 0; ++i)
	{
		if (!ui_items_selected(items, b, i))
		{
			continue;
		}
		--left;
		if (in_rows)
		{
			while (row < g->row_count && i >= g->rows[row].first + g->rows[row].count)
			{
				++row;
			}
			if (row == g->row_count)
			{
				break;
			}
			if (row != seen)
			{
				const ld_rectf line = map_block(&w->m, ui_rectf(0.0f, g->rows[row].y, 1.0f, g->rows[row].height));
				seen = row;
				marked = line.height < 2.0f && floorf(line.y) == last_y;
			}
			if (marked)
			{
				continue;
			}
		}
		ld_rectf cell;
		if (ui_items_rect(&k->geo, i, &cell))
		{
			ld_rectf mark = map_block(&w->m, cell);
			if (mark.height < 2.0f)
			{
				/* When rows share a pixel, one stripe represents all selections at that height. */
				mark.x = w->m.map.x;
				mark.width = w->m.map.width;
				mark.y = floorf(mark.y);
				if (mark.y == last_y)
				{
					continue;
				}
				last_y = mark.y;
				marked = in_rows;
				mark.height = ui_minf(2.0f, w->m.map.y + w->m.height - mark.y);
			}
			ui_paint_rect(w->p, mark, k->c->theme->accent);
		}
	}
}

static void paint_map(ui_paint* p, ui_items_call* k)
{
	const ui_theme* t = k->c->theme;
	const ui_binding* b = &k->items->binding;
	const ui_items_geo* g = &k->geo;
	const uint32_t sections = b->section_count != 0 ? b->section_count : 1;
	const float line = ui_text_line_height(k->c, UI_FACE_SMALL);
	map_walk w;
	float top = g->pad;
	uint32_t i;
	w.p = p;
	w.m = map_of(k);
	w.ink = ui_items_fade(t->text_muted, 0.55f);
	w.band = ui_items_fade(t->text, 0.12f);
	ui_paint_part(p, ui_items_part(UI_ITEMS_PART_MAP, 0), w.m.map);
	if (w.m.height <= 0.0f || w.m.map.width <= 0.0f)
	{
		return;
	}
	ui_paint_rect(p, ui_rectf(w.m.map.x, w.m.map.y, w.m.map.width, w.m.height), t->minimap);
	if (g->mode == UI_ITEMS_ROWS)
	{
		for (i = 0; i < g->row_section_count; ++i)
		{
			const ui_items_row_section* sec = &g->row_sections[i];
			const bool closed = b->section_count != 0 && (b->sections[i].flags & UI_SECTION_COLLAPSED) != 0;
			const float rows_top = sec->top + g->heading;
			const uint32_t first = b->section_count != 0 ? b->sections[i].first : 0;
			const uint32_t count = b->section_count != 0 ? b->sections[i].count : ui_binding_count(b);
			const ui_color tint = count != 0 ? ui_tiles_title_color(t, b, ui_items_record(b, first), 0) : 0;
			w.ink = ui_items_fade(tint != 0 ? tint : t->text_muted, 0.55f);
			w.band = tint != 0 ? ui_items_fade(tint, 0.30f) : ui_items_fade(t->text, 0.12f);
			if (!closed && sec->row_count != 0)
			{
				const float avg_pitch = (sec->bottom - rows_top) / (float)sec->row_count;
				if (avg_pitch * w.m.y >= 2.0f)
				{
					uint32_t r;
					for (r = 0; r < sec->row_count; ++r)
					{
						const ui_items_row* row = &g->rows[sec->first_row + r];
						const ui_items_cell* first_c = &g->row_cells[row->first];
						const ui_items_cell* last_c = &g->row_cells[row->first + row->count - 1u];
						const float row_w = (last_c->x + last_c->width) - first_c->x;
						if (w.m.map.y + row->y * w.m.y >= w.m.map.y + w.m.height)
						{
							break;
						}
						if (row_w * w.m.x >= (float)row->count * 3.0f)
						{
							uint32_t col;
							for (col = 0; col < row->count; ++col)
							{
								const ui_items_cell* cell = &g->row_cells[row->first + col];
								const ui_color ink =
									tint != 0
										? ui_items_fade(ui_tiles_title_color(t, b, ui_items_record(b, row->first + col),
								                                             tint),
								                        0.55f)
										: w.ink;
								ui_paint_rect(p, map_block(&w.m, ui_rectf(cell->x, row->y, cell->width, row->height)),
								              ink);
							}
						}
						else
						{
							ui_paint_rect(p, map_block(&w.m, ui_rectf(first_c->x, row->y, row_w, row->height)), w.ink);
						}
					}
				}
				else
				{
					const float block_h = ui_maxf(1.0f, sec->bottom - rows_top -
					                                        (i + 1u < g->row_section_count ? g->section_gap : 0.0f));
					map_dense_rows(&w,
					               ui_rectf(g->inset, rows_top, ui_maxf(1.0f, g->width - 2.0f * g->inset), block_h));
				}
			}
			if (b->section_count != 0)
			{
				const float y = w.m.map.y + sec->top * w.m.y;
				const float extent = (sec->bottom - sec->top) * w.m.y;
				const dd_string title = b->sections[i].title;
				const float band = ui_maxf(1.0f, ui_minf(line, extent));
				ui_paint_rect(p, ui_rectf(w.m.map.x, y, w.m.map.width, band), w.band);
				if (title.len != 0 && extent > line)
				{
					ui_items_paint_line(p, ui_rectf(w.m.map.x + 2.0f, y, ui_maxf(0.0f, w.m.map.width - 4.0f), line),
					                    UI_FACE_SMALL, title, ui_items_fade(t->text, 0.85f), UI_JUSTIFY_CENTRE);
				}
			}
		}
	}
	else
	{
		for (i = 0; i < sections; ++i)
		{
			const uint32_t count = b->section_count != 0 ? b->sections[i].count : ui_binding_count(b);
			const bool closed = b->section_count != 0 && (b->sections[i].flags & UI_SECTION_COLLAPSED) != 0;
			const float rows_top = top + g->heading;
			const float bottom = map_grid_end(g, rows_top, count, closed, i + 1u == sections);
			if (!closed)
			{
				map_section(&w, g, count, rows_top);
			}
			if (b->section_count != 0)
			{
				const float y = w.m.map.y + top * w.m.y;
				const float extent = (bottom - top) * w.m.y;
				const dd_string title = b->sections[i].title;
				const float band = ui_maxf(1.0f, ui_minf(line, extent));
				ui_paint_rect(p, ui_rectf(w.m.map.x, y, w.m.map.width, band), w.band);
				if (title.len != 0 && extent > line)
				{
					ui_items_paint_line(p, ui_rectf(w.m.map.x + 2.0f, y, ui_maxf(0.0f, w.m.map.width - 4.0f), line),
					                    UI_FACE_SMALL, title, ui_items_fade(t->text, 0.85f), UI_JUSTIFY_CENTRE);
				}
			}
			top = bottom;
		}
	}
	{
		map_selection(&w, k);
		const ld_rectf view = ui_rectf(w.m.map.x, w.m.map.y + g->offset.y * w.m.y, w.m.map.width,
		                               ui_maxf(2.0f, g->area.height * w.m.y));
		const ui_tiles_state* s = (const ui_tiles_state*)k->self;
		const ld_rectf shown = ui_rectf(view.x, view.y, view.width,
		                                ui_minf(view.height, w.m.map.y + w.m.height - view.y));
		ui_paint_part(p, ui_items_part(UI_ITEMS_PART_MAP_VIEW, 0), w.m.map);
		ui_paint_rect(p, shown, ui_items_fade(t->text, s->minimap_drag != 0 ? 0.28f : 0.14f));
		ui_paint_border(p, shown, 1.0f, 0.0f, ui_items_fade(t->text, s->minimap_drag != 0 ? 0.6f : 0.42f));
	}
}

/* Scrolls so that what shows is centred on the map's point y, in the view's dips. */
static void map_scroll(ui_items_call* k, float y)
{
	const map_scale m = map_of(k);
	float target;
	if (m.y <= 0.0f)
	{
		return;
	}
	target = (y - m.map.y) / m.y - k->geo.area.height * 0.5f;
	if (ui_scroller_by(&k->items->scroll, ui_pointf(0.0f, target - (float)k->items->scroll.offset.y)))
	{
		k->geo.offset = ui_scroller_offset(&k->items->scroll);
		ui_ctx_dirty(k->c);
		ui_items_range(k);
	}
}

/* ---- The operations ------------------------------------------------------------------------------------------- */

static const char* tiles_check(const ui_check* k)
{
	if (k->in_template)
	{
		return "UI_TILES cannot be a template's row";
	}
	if (k->defs[k->row].style != UI_TILES_STRIP &&
	    (k->defs[k->row].style & ~(UI_TILES_JUSTIFIED | UI_TILES_MINIMAP_TOOLTIP)) != 0)
	{
		return "UI_TILES style out of range";
	}
	return NULL;
}

static void tiles_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_tiles_state* s = (ui_tiles_state*)state;
	ui_items_call k;
	tiles_call(c, NULL, d, s, &k);
	ui_items_init(&k);
}

static void tiles_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void tiles_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const float tile = (float)c->theme->metrics.tile;
	(void)d;
	(void)state;
	out->width = isinf(avail.width) ? tile * 3.0f : avail.width;
	out->height = isinf(avail.height) ? tile * 2.0f : avail.height;
}

static void tiles_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_ctx* c = ui_layout_base(l);
	ui_tiles_state* s = (ui_tiles_state*)state;
	ui_items_call k;
	float extent;
	(void)bounds;
	ui_ctx_tooltip_cancel(c, UI_TOOLTIP_MINIMAP_SECTION);
	tiles_call(c, NULL, d, s, &k);
	if (s->details_pressed != 0 &&
	    (s->details_start_scale != c->scale || s->details_start_area.x != k.geo.area.x ||
	     s->details_start_area.y != k.geo.area.y || s->details_start_area.width != k.geo.area.width ||
	     s->details_start_area.height != k.geo.area.height))
	{
		cancel_details(c, s);
	}
	k.layout = l;
	extent = ui_items_extent(&k.geo);
	ui_scroller_set(&s->items.scroll, ui_sizef(k.geo.width, extent), ui_sizef(k.geo.area.width, k.geo.area.height),
	                UI_AXIS_Y);
	k.geo.offset = ui_scroller_offset(&s->items.scroll);
	s->tile = ui_sizef(k.geo.cell_width, k.geo.cell_height);
	s->columns = k.geo.columns;
	s->items.stale = 0;
	ui_items_range(&k);
}

typedef struct tiles_walk
{
	ui_paint* p;
	ui_items_call* k;
	const ui_field* aspect;
	float radius;
	bool captions;
	bool detail;
	uint32_t section;
	detail_columns cols;
} tiles_walk;

static ld_rectf tiles_pin_box(const ui_items_call* k, ld_rectf rect)
{
	const float side = ui_minf((float)k->c->theme->metrics.icon + 4.0f, ui_minf(rect.width, rect.height) - 4.0f);
	return ui_rectf(rect.x + rect.width - side - 2.0f, rect.y + 2.0f, side, side);
}

static ld_rectf tiles_check_box(ld_rectf rect)
{
	const float side = ui_minf(16.0f, ui_minf(rect.width, rect.height) - 4.0f);
	return ui_rectf(rect.x + 2.0f, rect.y + 2.0f, side, side);
}

static bool tiles_show_checkboxes(const ui_items_call* k)
{
	return k->gallery_selection && k->items->selected > 1;
}

static bool tiles_visit(void* ctx, const ui_items_spot* spot)
{
	tiles_walk* w = (tiles_walk*)ctx;
	ui_items_call* k = w->k;
	const ui_binding* b = &k->items->binding;
	const ld_rectf rect = ui_items_to_view(&k->geo, spot->rect);
	if (spot->kind == UI_ITEMS_SPOT_HEADING)
	{
		uint8_t store[128];
		ld_string_buf text = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
		const ui_items_heading h = ui_items_heading_at(k, spot, &text);
		ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_HEADING, spot->section), rect);
		paint_heading_actions(w->p, k, spot, rect, h);
		return true;
	}
	{
		const uint8_t* record = ui_items_record(b, spot->position);
		const uint64_t key = ui_record_key(b, record);
		const uint8_t state = ui_record_state(b, record);
		const ui_items_look look = ui_items_look_of(k, state, key);
		const uint8_t shown = look.selected ? (uint8_t)(state | UI_ITEM_SELECTED) : state;
		const ui_template* detail = tiles_detail(k, spot->section);
		const bool captions = w->captions && detail == NULL;
		ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_RECORD, key), rect);
		ui_items_look background = look;
		if (captions)
		{
			background.border = 0;
			background.focused = false;
		}
		ui_items_paint_ground(w->p, k, &background, rect, w->radius);
		if (w->section != spot->section)
		{
			w->section = spot->section;
			w->detail = detail_geometry(k, spot->section, &w->cols);
		}
		if (w->detail)
		{
			const ui_template_columns columns = {w->cols.section->details, w->cols.widths};
			ui_template_paint_columns(w->p, detail, b, record, key, rect, shown, &columns);
		}
		else
		{
			ui_template_paint(w->p, detail != NULL ? detail : ui_template_choose(b, spot->position, ui_template_tile()),
			                  b, record, key, rect, shown);
		}
		if (k->items->renaming == key)
		{
			ui_items_paint_rename(w->p, k, spot->position, rect);
		}
		else if (captions && (look.selected || look.focused || (key == k->items->hot && ui_ctx_hot(k->c)) ||
		                      tile_aspect(w->aspect, record) == 0.0))
		{
			const dd_string title = ui_items_title(k->c, b, spot->position);
			if (title.len != 0)
			{
				const ld_rectf box = caption_rect(k->c, rect);
				const ui_theme* theme = k->c->theme;
				ui_paint_rect(w->p, box, look.selected ? look.ground : theme->tooltip);
				const ui_color ink = look.selected ? look.text
				                                   : ui_tiles_title_color(theme, b, record, theme->tooltip_text);
				ui_items_paint_line(w->p, box, UI_FACE_SMALL, title, ink, UI_JUSTIFY_CENTRE);
			}
		}
		if (captions)
		{
			/* Full-bleed pictures cover any outlines drawn with the background. */
			if (look.border != 0)
			{
				ui_paint_border(w->p, rect, 2.0f, w->radius, look.border);
			}
			else if (look.focused)
			{
				ui_paint_focus_ring(w->p, rect, w->radius);
			}
			else if (look.selected)
			{
				ui_paint_border(w->p, rect, 2.0f, w->radius, k->c->theme->accent);
			}
		}
		if (tiles_show_checkboxes(k))
		{
			const ui_theme* theme = k->c->theme;
			const ld_rectf box = tiles_check_box(rect);
			if (box.width > 0.0f)
			{
				ui_paint_round(w->p, box, 2.0f, look.selected ? theme->accent : theme->tooltip);
				ui_paint_border(w->p, box, 1.0f, 2.0f, theme->tooltip_text);
				if (look.selected)
				{
					const ld_pointf a = ui_pointf(box.x + box.width * 0.22f, box.y + box.height * 0.52f);
					const ld_pointf elbow = ui_pointf(box.x + box.width * 0.43f, box.y + box.height * 0.72f);
					const ld_pointf c = ui_pointf(box.x + box.width * 0.79f, box.y + box.height * 0.28f);
					ui_paint_line(w->p, a, elbow, 1.5f, theme->tooltip_text);
					ui_paint_line(w->p, elbow, c, 1.5f, theme->tooltip_text);
				}
			}
		}
		const ui_tiles_state* tiles = k->self;
		if (tiles->selection_pin_icon != 0 && key != 0 && key == tiles->selection_pin)
		{
			const ui_theme* theme = k->c->theme;
			const ld_rectf badge = tiles_pin_box(k, rect);
			ui_paint_round(w->p, badge, w->radius, tiles->action_hot == key ? theme->button_hover : theme->tooltip);
			ui_paint_icon(w->p, badge, tiles->selection_pin_icon, UI_FACE_ICONS, theme->tooltip_text);
		}
	}
	return true;
}

static bool paint_details(void* ctx, const detail_columns* cols)
{
	tiles_walk* w = ctx;
	const ui_tiles_details* spec = cols->section->details;
	const ui_binding* b = w->k->geo.binding;
	const ui_theme* theme = w->k->c->theme;
	const ui_tiles_state* s = w->k->self;
	float x = cols->x;
	uint32_t left = UINT32_MAX;
	ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_HEADER, cols->section->key), cols->visible);
	ui_paint_rect(w->p, cols->visible, theme->header);
	for (uint32_t i = 0; i < spec->count; ++i)
	{
		const ui_tiles_detail_column* col = &spec->columns[i];
		const ui_field* field = &b->fields[col->field - 1];
		const ld_rectf cell = detail_cell(cols, i, x);
		x += cell.width;
		if (cell.width <= 0.0f)
		{
			continue;
		}
		const ld_rectf clip = ld_rectf_intersect(cell, cols->visible);
		if (clip.width > 0.0f && clip.height > 0.0f && ui_paint_clip_push(w->p, clip))
		{
			if (!s->details_resizing && s->details_pressed == col->key)
			{
				ui_paint_rect(w->p, clip, theme->button_hover);
			}
			ui_items_paint_column_header(w->p, cell, cols->pad, ui_items_field_label(w->k->c, field),
			                             (field->flags & UI_FIELD_RIGHT) != 0, spec->sort_field == col->field,
			                             spec->descending != 0);
			if (left != UINT32_MAX)
			{
				const uint32_t divider = detail_divider(cols, left, i);
				if (divider != UINT32_MAX)
				{
					const bool active = s->details_resizing && s->details_pressed == spec->columns[divider].key;
					ui_paint_rect(w->p, ui_rectf(cell.x, cell.y, 1.0f, cell.height),
					              active ? theme->accent : theme->divider);
				}
			}
			ui_paint_clip_pop(w->p);
		}
		left = i;
	}
	return true;
}

static void tiles_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_tiles_state* s = (ui_tiles_state*)state;
	ui_items_call k;
	tiles_walk w;
	bool clipped;
	tiles_call(c, NULL, d, s, &k);
	ui_items_check_base(&s->items.binding);
	w.p = p;
	w.k = &k;
	w.captions = (d->flags & UI_TILE_CAPTIONS) != 0;
	w.aspect = w.captions ? ui_binding_field(&s->items.binding, UI_USE_ASPECT, 0) : NULL;
	w.radius = (float)c->theme->metrics.radius;
	w.section = UINT32_MAX;
	w.detail = false;
	clipped = ui_paint_clip_push(p, k.geo.area);
	ui_items_visit(&k.geo, ui_rectf(k.geo.offset.x, k.geo.offset.y, k.geo.area.width, k.geo.area.height), tiles_visit,
	               &w);
	ui_items_paint_band(p, &k);
	details_visit(&k, paint_details, &w);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
	if (s->minimap != 0 && !k.geo.centered_strip)
	{
		if (map_rect(&k).width > 0.0f)
		{
			paint_map(p, &k);
		}
	}
	else if (!k.geo.centered_strip)
	{
		ui_paint_part(p, ui_items_part(UI_ITEMS_PART_BAR, 0), k.geo.area);
		ui_scroller_paint(p, &s->items.scroll, k.geo.area);
	}
}

/* Zooms the tiles by factor, keeping the keyboard's record in view; the view hears UI_EV_VIEW. */
static void tiles_zoom(ui_items_call* k, ui_tiles_state* s, float factor)
{
	const float was = s->zoom > 0.0f ? s->zoom : 100.0f;
	const float now = ui_clampf(factor > 0.0f ? was * factor : 100.0f, (float)ZOOM_LEAST, (float)ZOOM_MOST);
	if (now == was)
	{
		return;
	}
	cancel_details(k->c, s);
	ui_ctx_tooltip_cancel(k->c, UI_TOOLTIP_MINIMAP_SECTION);
	s->zoom = now;
	tiles_geo(k->c, k->d, s, &k->geo);
	ui_scroller_set(&s->items.scroll, ui_sizef(k->geo.width, ui_items_extent(&k->geo)),
	                ui_sizef(k->geo.area.width, k->geo.area.height), UI_AXIS_Y);
	k->geo.offset = ui_scroller_offset(&s->items.scroll);
	if (s->items.focus != 0)
	{
		ui_items_reveal(k, s->items.focus);
	}
	ui_ctx_relayout(k->c);
	ui_ctx_dirty(k->c);
	if (k->input != NULL)
	{
		(void)ui_emit_number(k->input, UI_EV_VIEW, 0, (double)now);
	}
}

typedef struct heading_keys
{
	const ui_items_call* k;
	uint64_t focus;
	uint64_t first;
	uint64_t next;
	bool found;
} heading_keys;

static bool heading_key_visit(void* ctx, const ui_items_spot* spot)
{
	heading_keys* keys = (heading_keys*)ctx;
	const ui_items_call* k = keys->k;
	if (spot->kind == UI_ITEMS_SPOT_HEADING)
	{
		const ui_section* sec = &k->items->binding.sections[spot->section];
		ld_rectf boxes[UI_SECTION_ACTIONS];
		(void)heading_actions(k, sec, ui_items_to_view(&k->geo, spot->rect), boxes);
		for (uint32_t i = 0; i < UI_SECTION_ACTIONS; ++i)
		{
			const ui_section_action* a = &sec->actions[i];
			if (a->key == 0 || (a->flags & UI_SECTION_ACTION_DISABLED) != 0 || boxes[i].width <= 0.0f ||
			    !ld_rectf_intersects(k->geo.area, boxes[i]))
			{
				continue;
			}
			if (keys->first == 0)
			{
				keys->first = a->key;
			}
			if (keys->found)
			{
				keys->next = a->key;
				return false;
			}
			keys->found = keys->focus == a->key;
		}
	}
	return true;
}

typedef struct heading_press
{
	const ui_items_call* k;
	uint64_t key;
	ld_pointf at;
} heading_press;

static bool heading_press_visit(void* ctx, const ui_items_spot* spot)
{
	heading_press* press = (heading_press*)ctx;
	const ui_items_call* k = press->k;
	if (spot->kind == UI_ITEMS_SPOT_HEADING)
	{
		const ui_section* sec = &k->items->binding.sections[spot->section];
		ld_rectf boxes[UI_SECTION_ACTIONS];
		(void)heading_actions(k, sec, ui_items_to_view(&k->geo, spot->rect), boxes);
		for (uint32_t i = 0; i < UI_SECTION_ACTIONS; ++i)
		{
			if (sec->actions[i].key == press->key && boxes[i].width > 0.0f)
			{
				press->at = (ld_pointf){boxes[i].x, boxes[i].y + boxes[i].height};
				return false;
			}
		}
	}
	return true;
}

/* The point says where a menu the press opens belongs: below the action, or at the control's corner when it is not
   showing. */
static void press_heading_action(ui_items_call* k, uint64_t key)
{
	heading_press press = {.k = k, .key = key, .at = {k->geo.area.x, k->geo.area.y}};
	ui_items_visit(&k->geo, ui_rectf(k->geo.offset.x, k->geo.offset.y, k->geo.area.width, k->geo.area.height),
	               heading_press_visit, &press);
	const ui_event ev = {.type = UI_EV_PRESS, .item = key, .in.point = press.at};
	(void)ui_emit_event(k->input, &ev);
}

static bool tiles_action_keys(ui_items_call* k, ui_tiles_state* s, const ui_input* in)
{
	const bool cycle = in->key == UI_KEY_DOWN && in->mods == UI_MOD_ALT;
	const bool press = (in->key == UI_KEY_ENTER || in->key == UI_KEY_SPACE) && in->mods == 0;
	if (cycle || (press && s->action_focus != 0))
	{
		heading_keys keys = {.k = k, .focus = s->action_focus};
		ui_items_visit(&k->geo, ui_rectf(k->geo.offset.x, k->geo.offset.y, k->geo.area.width, k->geo.area.height),
		               heading_key_visit, &keys);
		if (cycle && keys.first != 0)
		{
			s->action_focus = keys.next != 0 ? keys.next : keys.first;
			ui_ctx_dirty(k->c);
			return true;
		}
		if (press && keys.found)
		{
			press_heading_action(k, s->action_focus);
			return true;
		}
	}
	if (s->action_focus != 0)
	{
		s->action_focus = 0;
		ui_ctx_dirty(k->c);
		return in->key == UI_KEY_ESCAPE;
	}
	return false;
}

static bool tiles_heading_input(ui_items_call* k, ui_tiles_state* s, const ui_input* in, const ui_items_spot* hit)
{
	const uint16_t kind = in->kind;
	ui_input_ctx* ic = k->input;
	if (kind != UI_IN_POINTER_MOVE && kind != UI_IN_POINTER_LEAVE && kind != UI_IN_POINTER_DOWN &&
	    kind != UI_IN_POINTER_UP && kind != UI_IN_CAPTURE_LOST)
	{
		return false;
	}
	if (s->action_pressed == 0 && ui_input_captured(ic))
	{
		return false;
	}
	ld_rectf bounds = {0};
	const ui_section_action* a = NULL;
	ui_section_action pin = {0};
	if (kind != UI_IN_POINTER_LEAVE && kind != UI_IN_CAPTURE_LOST && ld_rectf_contains(k->geo.area, in->at))
	{
		const ui_items_spot spot = hit != NULL ? *hit : ui_items_hit(&k->geo, ui_items_to_content(&k->geo, in->at));
		a = heading_action_at(k, spot, in->at, &bounds);
		if (spot.kind == UI_ITEMS_SPOT_RECORD && s->selection_pin != 0 && s->selection_pin_icon != 0 &&
		    ui_items_key(&s->items.binding, spot.position) == s->selection_pin)
		{
			bounds = tiles_pin_box(k, ui_items_to_view(&k->geo, spot.rect));
			if (ld_rectf_contains(bounds, in->at))
			{
				pin.key = s->selection_pin;
				a = &pin;
			}
		}
	}
	const uint64_t hot = a != NULL && (a->flags & UI_SECTION_ACTION_DISABLED) == 0 ? a->key : 0;
	if (hot != s->action_hot)
	{
		s->action_hot = hot;
		ui_ctx_dirty(k->c);
	}
	if (kind == UI_IN_POINTER_MOVE && hot != 0)
	{
		s->items.hot = 0;
		ui_input_cursor(ic, UI_CURSOR_LINK);
		ui_input_tooltip(ic, hot, bounds);
		return true;
	}
	if (kind == UI_IN_POINTER_DOWN)
	{
		if (s->action_focus != 0)
		{
			s->action_focus = 0;
			ui_ctx_dirty(k->c);
		}
		if (a != NULL && in->button == UI_POINTER_LEFT)
		{
			if (hot != 0)
			{
				s->action_pressed = hot;
				ui_input_focus(ic);
				ui_input_capture(ic);
				ui_ctx_dirty(k->c);
			}
			return true;
		}
	}
	if (s->action_pressed != 0 && (kind == UI_IN_POINTER_UP || kind == UI_IN_CAPTURE_LOST))
	{
		if (kind == UI_IN_POINTER_UP && in->button != UI_POINTER_LEFT)
		{
			return true;
		}
		const uint64_t pressed = s->action_pressed;
		s->action_pressed = 0;
		if (ui_input_captured(ic))
		{
			ui_input_release(ic);
		}
		ui_ctx_dirty(k->c);
		if (kind == UI_IN_POINTER_UP && hot == pressed)
		{
			press_heading_action(k, pressed);
		}
		return true;
	}
	return s->action_pressed != 0;
}

static void detail_sort(ui_input_ctx* ic, const ui_section* sec, const ui_tiles_detail_column* col)
{
	const ui_tiles_details* spec = sec->details;
	const ui_event ev = {.type = UI_EV_SORT,
	                     .item = sec->key,
	                     .in.sort = {col->field - 1,
	                                 spec->sort_field == col->field
	                                     ? (uint32_t)(spec->descending == 0)
	                                     : (uint32_t)((col->flags & UI_TILES_DETAIL_FIRST_DESCENDING) != 0)}};
	(void)ui_emit_event(ic, &ev);
}

static void detail_resize(ui_input_ctx* ic, uint64_t section, uint32_t field, uint32_t width)
{
	const ui_event ev = {.type = UI_EV_COLUMN_RESIZE, .item = section, .in.column_resize = {field, width}};
	(void)ui_emit_event(ic, &ev);
}

static bool tiles_details_input(ui_items_call* k, ui_tiles_state* s, const ui_input* in)
{
	ui_input_ctx* ic = k->input;
	const uint16_t kind = in->kind;
	const bool key_cancel = kind == UI_IN_KEY_DOWN && in->key == UI_KEY_ESCAPE;
	detail_columns cols = {0};
	bool divide = false;
	const ui_tiles_detail_column* col = NULL;
	bool band = false;
	if ((kind == UI_IN_POINTER_MOVE || kind == UI_IN_POINTER_DOWN || kind == UI_IN_POINTER_UP) &&
	    ld_rectf_contains(k->geo.area, in->at))
	{
		const ld_pointf at = ui_items_to_content(&k->geo, in->at);
		const uint32_t section = detail_section_at(&k->geo, at.y);
		band = detail_geometry(k, section, &cols) && ld_rectf_contains(cols.visible, in->at);
		if (band)
		{
			const uint32_t hit = detail_hit(&cols, in->at.x, &divide);
			if (hit != UINT32_MAX)
			{
				col = &cols.section->details->columns[hit];
			}
		}
	}
	if (s->details_pressed != 0)
	{
		if (kind == UI_IN_POINTER_MOVE && s->details_resizing)
		{
			const float delta = in->at.x - s->details_start_x;
			s->details_preview = ui_clampf(s->details_start_width + (s->details_reverse ? -delta : delta),
			                               s->details_min_width, s->details_max_width);
			ui_input_cursor(ic, UI_CURSOR_SIZE_H);
			ui_ctx_dirty(k->c);
		}
		if (kind == UI_IN_POINTER_UP && in->button != UI_POINTER_LEFT)
		{
			return true;
		}
		if (kind == UI_IN_POINTER_UP || kind == UI_IN_CAPTURE_LOST || key_cancel)
		{
			const uint64_t pressed = s->details_pressed;
			const bool resize = s->details_resizing;
			const bool moved = fabsf(s->details_preview - s->details_start_width) >= 0.5f;
			const uint32_t width = (uint32_t)ui_clampf(roundf(s->details_preview), 1.0f, (float)UINT16_MAX);
			const uint64_t section = s->details_section;
			const uint32_t field = s->details_field;
			cancel_details(k->c, s);
			if (kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT)
			{
				if (resize && moved)
				{
					detail_resize(ic, section, field, width);
				}
				else if (!resize && !divide && col != NULL && col->key == pressed)
				{
					detail_sort(ic, cols.section, col);
				}
			}
			return true;
		}
		return kind == UI_IN_POINTER_MOVE || kind == UI_IN_POINTER_DOWN || kind == UI_IN_WHEEL;
	}
	if (!band || ui_input_captured(ic) || s->items.renaming != 0)
	{
		return false;
	}
	if (kind == UI_IN_POINTER_UP && in->button == UI_POINTER_RIGHT)
	{
		ui_event e = {.type = UI_EV_CONTEXT, .item = cols.section->key, .in.point = in->at};
		(void)ui_emit_event(ic, &e);
		return true;
	}
	if (kind == UI_IN_POINTER_MOVE)
	{
		if (s->items.hot != 0 || s->action_hot != 0)
		{
			s->items.hot = 0;
			s->action_hot = 0;
			ui_ctx_dirty(k->c);
		}
		ui_input_cursor(ic, divide ? UI_CURSOR_SIZE_H : UI_CURSOR_ARROW);
		if ((k->d->flags & UI_POINTER) != 0)
		{
			ui_event e = {.type = UI_EV_POINTER, .in.input = *in};
			e.in.input.item_fraction = 0.0f;
			(void)ui_emit_event(ic, &e);
		}
	}
	if (kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT && col != NULL &&
	    (divide || (col->flags & UI_TILES_DETAIL_SORT) != 0))
	{
		const uint32_t i = (uint32_t)(col - cols.section->details->columns);
		if (divide && in->clicks >= 2)
		{
			detail_resize(ic, cols.section->key, col->field - 1, 0);
			return true;
		}
		s->details_pressed = col->key;
		s->details_start_area = k->geo.area;
		s->details_start_scale = k->c->scale;
		s->details_resizing = divide;
		if (divide)
		{
			const float min = (float)cols.section->details->columns[cols.fill].min_width;
			s->details_section = cols.section->key;
			s->details_field = col->field - 1;
			s->details_start_x = in->at.x;
			s->details_start_width = cols.widths[i];
			s->details_preview = s->details_start_width;
			s->details_reverse = i > cols.fill;
			s->details_min_width = ui_minf((float)col->min_width, s->details_start_width);
			s->details_max_width = s->details_start_width + ui_maxf(0.0f, cols.widths[cols.fill] - min);
		}
		ui_input_capture(ic);
		ui_ctx_dirty(k->c);
		ui_input_focus(ic);
	}
	return true;
}

static bool tiles_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_tiles_state* s = (ui_tiles_state*)state;
	ui_items_call k;
	ui_items_spot cached_spot;
	bool has_spot = false;
	memset(&cached_spot, 0, sizeof cached_spot);
	tiles_call(c, ic, d, s, &k);
	if (tiles_details_input(&k, s, in))
	{
		return true;
	}
	if ((in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_DOWN || in->kind == UI_IN_POINTER_UP) &&
	    ld_rectf_contains(k.geo.area, in->at))
	{
		cached_spot = ui_items_hit(&k.geo, ui_items_to_content(&k.geo, in->at));
		has_spot = true;
	}
	if ((d->flags & UI_POINTER) != 0 && (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_LEAVE ||
	                                     in->kind == UI_IN_POINTER_DOWN || in->kind == UI_IN_WHEEL))
	{
		ui_event e = {.type = UI_EV_POINTER, .in.input = *in};
		e.in.input.item_fraction = 0.0f;
		if (in->kind == UI_IN_POINTER_MOVE && !ui_input_captured(ic) && has_spot &&
		    (s->minimap == 0 || !ld_rectf_contains(map_rect(&k), in->at)))
		{
			const ld_pointf at = ui_items_to_content(&k.geo, in->at);
			if (cached_spot.kind == UI_ITEMS_SPOT_RECORD && cached_spot.rect.width > 0.0f)
			{
				e.item = ui_items_key(&s->items.binding, cached_spot.position);
				e.in.input.item_fraction = ui_clampf((at.x - cached_spot.rect.x) / cached_spot.rect.width, 0.0f, 1.0f);
			}
		}
		(void)ui_emit_event(ic, &e);
	}
	if (s->minimap != 0 && !k.geo.centered_strip)
	{
		const ld_rectf map = map_rect(&k);
		if (map.width > 0.0f && in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT &&
		    ld_rectf_contains(map, in->at))
		{
			s->minimap_drag = 1;
			ui_input_capture(ic);
			map_scroll(&k, in->at.y);
			return true;
		}
		if (s->minimap_drag != 0)
		{
			if (in->kind == UI_IN_POINTER_MOVE)
			{
				map_scroll(&k, in->at.y);
				return true;
			}
			if (in->kind == UI_IN_POINTER_UP && in->button != UI_POINTER_LEFT)
			{
				return true;
			}
			if (in->kind == UI_IN_POINTER_UP || in->kind == UI_IN_CAPTURE_LOST)
			{
				s->minimap_drag = 0;
				if (ui_input_captured(ic))
				{
					ui_input_release(ic);
				}
				ui_ctx_dirty(c);
				return true;
			}
		}
		if (in->kind == UI_IN_POINTER_MOVE && (d->style & UI_TILES_MINIMAP_TOOLTIP) != 0 && !ui_input_captured(ic) &&
		    ld_rectf_contains(map, in->at))
		{
			const map_scale m = map_of(&k);
			ld_rectf area;
			const uint64_t key = map_tooltip_at(&k, &m, in->at, &area);
			ui_input_tooltip_part(ic, key, UI_TOOLTIP_MINIMAP_SECTION, area);
		}
	}
	if (!k.geo.centered_strip && in->kind == UI_IN_WHEEL && (in->mods & UI_MOD_CTRL) != 0)
	{
		const float turn = in->delta.y != 0.0f ? in->delta.y : in->delta.x;
		if (turn != 0.0f)
		{
			tiles_zoom(&k, s, turn < 0.0f ? 1.1f : 1.0f / 1.1f);
		}
		return true;
	}
	if (!k.geo.centered_strip && in->kind == UI_IN_ZOOM && in->delta.x > 0.0f)
	{
		tiles_zoom(&k, s, in->delta.x);
		return true;
	}
	if (s->items.renaming == 0 && ((in->kind == UI_IN_KEY_DOWN && tiles_action_keys(&k, s, in)) ||
	                               tiles_heading_input(&k, s, in, has_spot ? &cached_spot : NULL)))
	{
		return true;
	}
	if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT && s->items.renaming == 0 && has_spot)
	{
		const ui_items_spot spot = cached_spot;
		const bool first_on_checkbox = s->checkbox_click != 0;
		s->checkbox_click = 0;
		if (k.gallery_selection && spot.kind == UI_ITEMS_SPOT_RECORD &&
		    (in->clicks < 2 ? tiles_show_checkboxes(&k) : first_on_checkbox) &&
		    ld_rectf_contains(tiles_check_box(ui_items_to_view(&k.geo, spot.rect)), in->at))
		{
			ui_input_focus(ic);
			if (in->clicks < 2)
			{
				s->checkbox_click = 1;
				ui_items_click(&k, spot.position, UI_MOD_CTRL);
			}
			return true;
		}
		if (spot.kind == UI_ITEMS_SPOT_HEADING)
		{
			uint8_t store[128];
			ld_string_buf text = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
			const ui_items_heading h = ui_items_heading_at(&k, &spot, &text);
			ui_input_focus(ic);
			if (h.closable)
			{
				(void)ui_emit(ic, (uint16_t)(h.closed ? UI_EV_EXPAND : UI_EV_COLLAPSE), h.key);
			}
			return true;
		}
	}
	return ui_items_input(&k, in);
}

static bool tiles_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_tiles_state* s = (ui_tiles_state*)state;
	ui_items_call k;
	tiles_call(c, ic, d, s, &k);
	if (!k.geo.centered_strip && s->items.renaming == 0 &&
	    (command == UI_CMD_ZOOM_IN || command == UI_CMD_ZOOM_OUT || command == UI_CMD_ZOOM_RESET))
	{
		if (run)
		{
			tiles_zoom(&k, s, command == UI_CMD_ZOOM_IN ? 1.25f : (command == UI_CMD_ZOOM_OUT ? 0.8f : 0.0f));
		}
		return true;
	}
	return ui_items_command(&k, command, run);
}

static bool tiles_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	ui_tiles_state* s = (ui_tiles_state*)state;
	ui_items_call k;
	if (!(s->gallery_selection && s->items.drag == UI_DRAG_BAND) && s->items.rename_at <= 0.0)
	{
		return false;
	}
	tiles_call(c, NULL, d, s, &k);
	return ui_items_tick(&k, now);
}

static dd_status tiles_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_tiles_state* s = (ui_tiles_state*)state;
	size_t fit_count = 0;
	if (bound->kind == UI_BOUND_RECORDS)
	{
		const ui_binding* b = &bound->as.records;
		if (d->style == UI_TILES_STRIP && b->section_count != 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		for (uint32_t i = 0; i < b->section_count; ++i)
		{
			const ui_section* sec = &b->sections[i];
			if (detail_fit_alloc_needed(sec) && !dd_add_size(fit_count, sec->details->count, &fit_count))
			{
				return DD_LIMIT;
			}
		}
	}
	const dd_status status = ui_items_bind(c, &s->items, s->gallery_selection, bound);
	if (status != DD_OK)
	{
		return status;
	}
	s->rows_valid = 0;
	s->details_fit_count = fit_count;
	s->details_fit_valid = false;
	cancel_details(c, s);
	ui_ctx_tooltip_cancel(c, UI_TOOLTIP_MINIMAP_SECTION);
	return DD_OK;
}

/* One record of a details section changed: its cells measured and the section's columns widened to hold them, in
   place - not every record of the section measured again. False where the fits are not laid out to widen. */
static bool detail_refit(ui_ctx* c, ui_tiles_state* s, uint32_t sec_idx, uint32_t pos)
{
	const ui_binding* b = &s->items.binding;
	const ui_section* sec = &b->sections[sec_idx];
	const ui_template* t = &b->templates[sec->detail_template - 1u];
	const size_t sections_bytes = (size_t)s->row_section_count * sizeof(ui_items_row_section);
	const size_t cells_bytes = (size_t)s->row_record_count * sizeof(ui_items_cell);
	const size_t rows_bytes = (size_t)s->row_record_count * sizeof(ui_items_row);
	const ui_items_row_section* sections = (const ui_items_row_section*)s->rows_mem;
	float* fits;
	size_t at;
	if (!s->details_fit_valid || s->details_fit_count == 0 || sec_idx >= s->row_section_count)
	{
		return false;
	}
	at = sections[sec_idx].detail_fit;
	if (at == SIZE_MAX || at + sec->details->count > s->details_fit_count)
	{
		return false;
	}
	fits = (float*)((uint8_t*)s->rows_mem + sections_bytes + cells_bytes + rows_bytes) + at;
	ui_template_fit_columns(c, t, b, ui_items_record(b, pos), sec->details, fits);
	return true;
}

static void tiles_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_tiles_state* s = (ui_tiles_state*)state;
	bool layout_dirty = key == 0;
	if (key == 0 && s->gallery_selection)
	{
		ui_items_sync_selection(&s->items);
	}
	if (key == 0)
	{
		ui_items_forget(&s->items);
		s->details_fit_valid = false;
		if (d->style == UI_TILES_STRIP)
		{
			ui_ctx_relayout(c);
		}
	}
	else if (s->rows_valid != 0 && s->rows_mem != NULL && (d->style & UI_TILES_JUSTIFIED) != 0)
	{
		const ui_binding* b = &s->items.binding;
		const uint32_t pos = ui_items_find(&s->items, key);
		if (pos == UINT32_MAX || pos >= s->row_record_count)
		{
			layout_dirty = true;
		}
		else
		{
			const uint32_t sec_idx = ui_binding_section(b, pos);
			const ui_section* sec = sec_idx < b->section_count ? &b->sections[sec_idx] : NULL;
			if (sec != NULL && sec->detail_template != 0)
			{
				if (detail_fit_needed(sec) && !detail_refit(c, s, sec_idx, pos))
				{
					s->details_fit_valid = false;
					layout_dirty = true;
				}
			}
			else
			{
				const ui_field* aspect_f = ui_binding_field(b, UI_USE_ASPECT, 0);
				if (aspect_f != NULL && aspect_f->type == UI_TYPE_WH32)
				{
					const size_t sections_bytes = (size_t)s->row_section_count * sizeof(ui_items_row_section);
					const ui_items_cell* cells = (const ui_items_cell*)((const uint8_t*)s->rows_mem + sections_bytes);
					const float cur = (float)tile_aspect(aspect_f, ui_items_record(b, pos));
					if (cur != cells[pos].aspect)
					{
						layout_dirty = true;
					}
				}
			}
		}
	}
	if (layout_dirty)
	{
		s->rows_valid = 0;
	}
	if ((d->style & UI_TILES_MINIMAP_TOOLTIP) != 0)
	{
		map_tooltip_changed(c, d, s);
	}
	ui_ctx_dirty(c);
}

static void tiles_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)c;
	(void)d;
	rows_free((ui_tiles_state*)state);
	ui_items_close(&((ui_tiles_state*)state)->items);
}

/* The application wrote the selection's bits: counted again and drawn, the layout and its fits kept. */
static void tiles_selection(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	ui_items_sync_selection(&((ui_tiles_state*)state)->items);
	ui_ctx_dirty(c);
}

static void tiles_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_items_call k;
	tiles_call(c, NULL, d, (ui_tiles_state*)state, &k);
	ui_items_reveal(&k, key);
}

typedef struct detail_snapshot
{
	const ui_items_call* k;
	ui_snapshot_ctx* sc;
} detail_snapshot;

static bool snapshot_details(void* ctx, const detail_columns* cols)
{
	const detail_snapshot* snap = ctx;
	const ui_tiles_details* spec = cols->section->details;
	const ui_binding* b = snap->k->geo.binding;
	float x = cols->x;
	for (uint32_t i = 0; i < spec->count; ++i)
	{
		const ui_tiles_detail_column* col = &spec->columns[i];
		const ld_rectf r = ld_rectf_intersect(detail_cell(cols, i, x), cols->visible);
		x += cols->widths[i];
		if (r.width > 0.0f && r.height > 0.0f)
		{
			const ui_snapshot_entry e = {
				.key = col->key,
				.role = UI_ROLE_COLUMN_HEADER,
				.name = ui_items_field_label(snap->k->c, &b->fields[col->field - 1]),
				.bounds = r,
				.value = (double)col->field,
				.state = spec->sort_field == col->field ? UI_STATE_SELECTED : 0,
				.actions = (col->flags & UI_TILES_DETAIL_SORT) != 0 ? UI_CAN_PRESS : 0,
			};
			if (!ui_snapshot_add(snap->sc, &e))
			{
				return false;
			}
		}
	}
	return true;
}

static void tiles_record_snapshot(const ui_items_call* k, uint32_t position, ui_snapshot_entry* entry)
{
	const uint32_t i = ui_binding_section(k->geo.binding, position);
	detail_columns cols;
	if (detail_geometry(k, i, &cols) && ld_rectf_intersects(entry->bounds, cols.visible))
	{
		const float bottom = entry->bounds.y + entry->bounds.height;
		entry->bounds.y = cols.visible.y + cols.visible.height;
		entry->bounds.height = ui_maxf(0.0f, bottom - entry->bounds.y);
		if (entry->bounds.height == 0.0f)
		{
			entry->state |= UI_STATE_OFFSCREEN;
		}
	}
}

static void tiles_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_items_call k;
	tiles_call(ui_snapshot_base(sc), NULL, d, (ui_tiles_state*)state, &k);
	k.section_snapshot = tiles_section_snapshot;
	k.entry = tiles_record_snapshot;
	detail_snapshot snap = {&k, sc};
	details_visit(&k, snapshot_details, &snap);
	ui_items_snapshot(&k, sc, node);
}

typedef struct detail_press
{
	uint64_t key;
	const ui_section* sec;
	const ui_tiles_detail_column* col;
} detail_press;

static bool find_detail_press(void* ctx, const detail_columns* cols)
{
	detail_press* press = ctx;
	const ui_tiles_details* spec = cols->section->details;
	float x = cols->x;
	for (uint32_t i = 0; i < spec->count; ++i)
	{
		const ui_tiles_detail_column* col = &spec->columns[i];
		const ld_rectf r = ld_rectf_intersect(detail_cell(cols, i, x), cols->visible);
		if (col->key == press->key && r.width > 0.0f && r.height > 0.0f)
		{
			press->sec = cols->section;
			press->col = col;
			return false;
		}
		x += cols->widths[i];
	}
	return true;
}

static dd_status tiles_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_items_call k;
	tiles_call(ui_input_base(ic), ic, d, (ui_tiles_state*)state, &k);
	const ui_binding* b = &k.items->binding;
	if (action->kind == UI_DO_PRESS && action->key != 0)
	{
		detail_press press = {.key = action->key};
		details_visit(&k, find_detail_press, &press);
		if (press.col != NULL)
		{
			if ((press.col->flags & UI_TILES_DETAIL_SORT) == 0)
			{
				return DD_UNSUPPORTED;
			}
			detail_sort(ic, press.sec, press.col);
			return DD_OK;
		}
		for (uint32_t i = 0; i < b->section_count; ++i)
		{
			for (uint32_t j = 0; j < UI_SECTION_ACTIONS; ++j)
			{
				const ui_section_action* a = &b->sections[i].actions[j];
				if (a->key == action->key)
				{
					if ((a->flags & UI_SECTION_ACTION_DISABLED) != 0)
					{
						return DD_ACCESS_DENIED;
					}
					press_heading_action(&k, a->key);
					return DD_OK;
				}
			}
		}
	}
	return ui_items_act(&k, action);
}

const ui_kind_ops* ui_ops_tiles(void)
{
	static const ui_kind_ops ops = {
		.kind = UI_TILES,
		.state_size = sizeof(ui_tiles_state),
		.state_align = _Alignof(ui_tiles_state),
		.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_BINDS | UI_KIND_TEXT_INPUT,
		.role = UI_ROLE_LIST,
		.check = tiles_check,
		.init = tiles_init,
		.update = tiles_update,
		.measure = tiles_measure,
		.arrange = tiles_arrange,
		.paint = tiles_paint,
		.input = tiles_input,
		.command = tiles_command,
		.tick = tiles_tick,
		.bind = tiles_bind,
		.changed = tiles_changed,
		.reveal = tiles_reveal,
		.snapshot = tiles_snapshot,
		.act = tiles_act,
		.close = tiles_close,
		.selection = tiles_selection,
	};
	return &ops;
}
