// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_VIEWER, Diffractor's and ImageWalker's image viewer. Its picture is a texture the application holds, or a
// dd_image_view bound to it that it uploads through the host; shown turned by its orientation, fitted, filling, at its
// actual size or zoomed, panned and graded; compared with another side by side or across a divider; or, an
// equirectangular panorama, projected through a camera that turns. Its geometry is Diffractor's zoom model
// (docs/zoom.md): a ladder of scales with Fit as its floor, every change of scale anchored at a point, and a centre in
// the picture's pixels held to what shows, so that panning back from an edge moves the picture at once.

#include "controls_internal.h"

#include <math.h>

enum
{
	VIEWER_DRAG_NONE = 0,
	VIEWER_DRAG_PAN = 1,     /* the picture is panned, or the camera turned */
	VIEWER_DRAG_SPLIT = 2,   /* a split compare's divider is moved */
	VIEWER_DRAG_PRESSED = 3, /* pressed, not yet moved far enough to be a drag: its release is a press */
	VIEWER_DRAG_ZOOM = 4,
	VIEWER_DRAG_INSPECT = 5,       /* inspecting under a press the pointer has not gone a drag's distance from */
	VIEWER_DRAG_INSPECT_MOVED = 6, /* it has: the release discards the inspect */
	VIEWER_DRAG_HOLD = 7           /* a press in what the application holds: the view hears it to its release */
};

/* Diffractor's ladder of scales, screen pixels to a pixel of the picture; Fit is one more stop where it falls. */
static const float viewer_ladder[] = {0.05f, 0.07f, 0.10f, 0.15f, 0.20f, 0.25f, 0.33f, 0.50f,  0.67f, 0.75f,
                                      1.00f, 1.50f, 2.00f, 3.00f, 4.00f, 6.00f, 8.00f, 12.00f, 16.00f};

/* A panorama's ladder of fields of view, in degrees, widest first: it stands for the scales while projected. */
static const float viewer_fov_ladder[] = {120.0f, 100.0f, 85.0f, 70.0f, 60.0f, 50.0f, 40.0f,
                                          32.0f,  25.0f,  20.0f, 15.0f, 12.0f, 9.0f};

static const float viewer_fov_default = 85.0f;
static const float viewer_fov_min = 9.0f;
static const float viewer_fov_max = 120.0f;
static const float viewer_tolerance = 0.000001f;
static const float viewer_notch = 48.0f;   /* a notch of the wheel, in dips */
static const float viewer_gap = 2.0f;      /* between panes side by side, and a split's line, in dips */
static const float viewer_grab = 6.0f;     /* how near a split's divider a press takes it, in dips */
static const float viewer_handle = 12.0f;  /* the knob on a split's divider, in dips */
static const float viewer_key_step = 0.1f; /* the share of the pane an arrow pans, or of the field of view it turns */
static const double viewer_pi = 3.14159265358979323846;

/* What the snapshot says of the fit, by UI_VIEWER_*. */
static const dd_string viewer_fit_names[] = {DD_STR("fit"), DD_STR("fill"), DD_STR("actual size"), DD_STR("zoom")};
static const dd_string viewer_panorama_name = DD_STR("panorama");
static const dd_string viewer_side_name = DD_STR("compared side by side");
static const dd_string viewer_split_name = DD_STR("compared across a divider");

/* ---- The picture ---------------------------------------------------------------------------------------------- */

typedef struct viewer_picture
{
	draw_texture_ref texture;
	ld_size size;         /* its pixels, as stored */
	uint32_t orientation; /* a dd_orientation */
} viewer_picture;

/* The picture shown: pixels bound to the viewer stand in place of the application's texture. */
static viewer_picture viewer_picture_of(const ui_viewer_state* v)
{
	viewer_picture pic;
	if (ui_ctrl_pixels_has(&v->pixels))
	{
		pic.texture = v->bound;
		pic.size.width = v->pixels.image.width;
		pic.size.height = v->pixels.image.height;
		pic.orientation = v->pixels.image.orientation != DD_ORIENTATION_NONE ? (uint32_t)v->pixels.image.orientation
		                                                                     : v->orientation;
		return pic;
	}
	pic.texture = v->texture;
	pic.size = v->size;
	pic.orientation = v->orientation;
	return pic;
}

static bool viewer_picture_empty(viewer_picture pic)
{
	return pic.size.width <= 0 || pic.size.height <= 0;
}

/* A picture's pixels as shown: its width and height swapped where its orientation turns it a quarter. */
static ld_sizef viewer_shown(ld_size size, uint32_t orientation)
{
	if (size.width <= 0 || size.height <= 0)
	{
		return ui_sizef(0.0f, 0.0f);
	}
	if (dd_orientation_swaps_axes(dd_orientation_from_u32(orientation)))
	{
		return ui_sizef((float)size.height, (float)size.width);
	}
	return ui_sizef((float)size.width, (float)size.height);
}

/* Where the stored picture's corners land - its top left, top right, bottom right and bottom left - for it to show in r
   turned as its orientation says, in EXIF's numbering. */
static draw_quad viewer_quad(ld_rectf r, uint32_t orientation)
{
	const ld_pointf tl = ui_pointf(r.x, r.y);
	const ld_pointf tr = ui_pointf(r.x + r.width, r.y);
	const ld_pointf br = ui_pointf(r.x + r.width, r.y + r.height);
	const ld_pointf bl = ui_pointf(r.x, r.y + r.height);
	draw_quad q;
	q.a = tl;
	q.b = tr;
	q.c = br;
	q.d = bl;
	switch (dd_orientation_from_u32(orientation))
	{
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: break;
	case DD_ORIENTATION_TOP_RIGHT:
		q.a = tr;
		q.b = tl;
		q.c = bl;
		q.d = br;
		break;
	case DD_ORIENTATION_BOTTOM_RIGHT:
		q.a = br;
		q.b = bl;
		q.c = tl;
		q.d = tr;
		break;
	case DD_ORIENTATION_BOTTOM_LEFT:
		q.a = bl;
		q.b = br;
		q.c = tr;
		q.d = tl;
		break;
	case DD_ORIENTATION_LEFT_TOP:
		q.a = tl;
		q.b = bl;
		q.c = br;
		q.d = tr;
		break;
	case DD_ORIENTATION_RIGHT_TOP:
		q.a = tr;
		q.b = br;
		q.c = bl;
		q.d = tl;
		break;
	case DD_ORIENTATION_RIGHT_BOTTOM:
		q.a = br;
		q.b = tr;
		q.c = tl;
		q.d = bl;
		break;
	case DD_ORIENTATION_LEFT_BOTTOM:
		q.a = bl;
		q.b = tl;
		q.c = tr;
		q.d = br;
		break;
	}
	return q;
}

/* ---- Scales and the centre ------------------------------------------------------------------------------------ */

/* The scale that shows the picture whole in port, never above a pixel to a pixel: Diffractor's Fit. */
static float viewer_fit_scale(ld_sizef shown, ld_sizef port)
{
	if (shown.width <= 0.0f || shown.height <= 0.0f || port.width <= 0.0f || port.height <= 0.0f)
	{
		return 1.0f;
	}
	return ui_minf(1.0f, ui_minf(port.width / shown.width, port.height / shown.height));
}

/* The scale at which the picture covers port. */
static float viewer_fill_scale(ld_sizef shown, ld_sizef port)
{
	if (shown.width <= 0.0f || shown.height <= 0.0f || port.width <= 0.0f || port.height <= 0.0f)
	{
		return 1.0f;
	}
	return ui_maxf(port.width / shown.width, port.height / shown.height);
}

/* The range a zoom keeps to: the ladder's, widened to Fit where Fit lies outside it. */
static float viewer_scale_min(float fit)
{
	return ui_minf(viewer_ladder[0], fit);
}

static float viewer_scale_max(float fit)
{
	return ui_maxf(viewer_ladder[sizeof viewer_ladder / sizeof viewer_ladder[0] - 1], fit);
}

/* One axis of the centre held to what shows: the middle where the picture fits along it, else no nearer an edge than
   half of what shows, so that no ground shows past the picture's edge. */
static float viewer_clamp_axis(float value, float shown, float port, float scale)
{
	float half;
	if (shown <= 0.0f || scale <= 0.0f || shown * scale <= port)
	{
		return shown * 0.5f;
	}
	half = port / (2.0f * scale);
	return ui_clampf(value, half, shown - half);
}

/* ---- Where it lies -------------------------------------------------------------------------------------------- */

/* A picture as one pane shows it, in the layer's pixels. */
typedef struct viewer_pane
{
	ld_rectf port;    /* the pane */
	ld_sizef shown;   /* the picture's pixels as shown */
	float fit;        /* the scale Fit gives it in the pane */
	float scale;      /* screen pixels to a pixel of the picture */
	ld_pointf centre; /* the picture's point at the pane's centre, held to what shows */
	ld_rectf picture; /* where the whole picture lands */
} viewer_pane;

static viewer_pane viewer_pane_of(ld_rectf port, ld_sizef shown, float scale, ld_pointf centre)
{
	viewer_pane p;
	p.port = port;
	p.shown = shown;
	p.fit = viewer_fit_scale(shown, ui_sizef(port.width, port.height));
	p.scale = scale > 0.0f ? scale : p.fit;
	if (centre.x == 0.0f && centre.y == 0.0f)
	{
		/* A centre the application left zero is the picture's middle: a clamped centre is never the corner. */
		centre = ui_pointf(shown.width * 0.5f, shown.height * 0.5f);
	}
	p.centre.x = viewer_clamp_axis(centre.x, shown.width, port.width, p.scale);
	p.centre.y = viewer_clamp_axis(centre.y, shown.height, port.height, p.scale);
	p.picture = ui_rectf(port.x + port.width * 0.5f - p.centre.x * p.scale,
	                     port.y + port.height * 0.5f - p.centre.y * p.scale, shown.width * p.scale,
	                     shown.height * p.scale);
	return p;
}

/* Whether the picture is larger than its pane along either axis, so that it pans. */
static bool viewer_magnified(const viewer_pane* p)
{
	return p->shown.width * p->scale > p->port.width + 0.5f || p->shown.height * p->scale > p->port.height + 0.5f;
}

static ld_pointf viewer_port_middle(const viewer_pane* p)
{
	return ui_pointf(p->port.x + p->port.width * 0.5f, p->port.y + p->port.height * 0.5f);
}

/* The scale the main picture shows at in port, by its fit. */
static float viewer_main_scale(const ui_viewer_state* v, ld_sizef shown, ld_sizef port)
{
	const float fit = viewer_fit_scale(shown, port);
	switch (v->fit)
	{
	case UI_VIEWER_FILL: return viewer_fill_scale(shown, port);
	case UI_VIEWER_ACTUAL: return 1.0f;
	case UI_VIEWER_ZOOM: return v->zoom > 0.0f ? ui_clampf(v->zoom, viewer_scale_min(fit), viewer_scale_max(fit)) : fit;
	case UI_VIEWER_FIT:
	default: return fit;
	}
}

/* The scale the other picture shows at: fitted and filling in its own pane, a pixel to a pixel at actual size, and
   zoomed as wide as the main picture shows, so that the two show the same part of what they picture. */
static float viewer_other_scale(uint32_t fit, const viewer_pane* main, ld_sizef shown, ld_sizef port)
{
	switch (fit)
	{
	case UI_VIEWER_FILL: return viewer_fill_scale(shown, port);
	case UI_VIEWER_ACTUAL: return 1.0f;
	case UI_VIEWER_ZOOM: return shown.width > 0.0f ? main->scale * main->shown.width / shown.width : main->scale;
	case UI_VIEWER_FIT:
	default: return viewer_fit_scale(shown, port);
	}
}

/* The viewer laid out: its panes and the divider, in the layer's pixels. */
typedef struct viewer_layout
{
	ld_rectf bounds; /* the control */
	viewer_pane main;
	viewer_pane other;
	bool compared; /* the other picture shows: beside the main one, or across the divider */
	float divider; /* a split compare's divider, across */
} viewer_layout;

static ld_rectf viewer_bounds(const ui_ctx* c)
{
	const ld_rect r = ui_px_rect(c, ui_ctx_control(c)->bounds);
	return ui_rectf((float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top));
}

static float viewer_split_of(const ui_viewer_state* v)
{
	return v->split > 0.0f && v->split < 1.0f ? v->split : 0.5f;
}

static float viewer_side_gap(const ui_ctx* c)
{
	const ui_def* d = &c->defs[c->row];
	return d->gap > 0 ? (float)d->gap : viewer_gap;
}

static ld_rectf viewer_side_rail(const ui_ctx* c, const ui_viewer_state* v)
{
	const ld_rectf b = v->control.bounds;
	const float gap = (float)c->defs[c->row].gap;
	if (!v->overlay || v->compare != UI_COMPARE_SIDE || gap <= 0.0f || b.width <= gap)
	{
		return (ld_rectf){0};
	}
	return ui_rectf(b.x + (b.width - gap) * 0.5f, b.y, gap, b.height);
}

static bool viewer_inspecting(const ui_viewer_state* v)
{
	return v->dragging == VIEWER_DRAG_INSPECT || v->dragging == VIEWER_DRAG_INSPECT_MOVED;
}

/* Whether the application holds the point at, in the view's dips. */
static bool viewer_holds(const ui_ctx* c, const ui_viewer_state* v, ld_pointf at)
{
	const ui_control* control = ui_ctx_control(c);
	ld_rectf rail = viewer_side_rail(c, v);
	if (rail.width > 0.0f)
	{
		/* Leave a little tolerance on both sides of the visible rail. */
		rail.x -= 4.0f;
		rail.width += 8.0f;
		return ld_rectf_contains(rail, at);
	}
	return v->hold.width > 0.0f && v->hold.height > 0.0f &&
	       ld_rectf_contains(v->hold, ui_pointf(at.x - control->bounds.x, at.y - control->bounds.y));
}

static void viewer_hold_cursor(ui_input_ctx* ic, const ui_viewer_state* v)
{
	ui_input_cursor(ic, v->hold_cursor < (uint32_t)UI_CURSOR_COUNT ? (ui_cursor)v->hold_cursor : UI_CURSOR_ARROW);
}

/* The pointer passed on to the view, its point in the viewer's own dips. Last of all the viewer does with it: the view
   may change anything as it hears it. */
static void viewer_hold_emit(ui_input_ctx* ic, const ui_input* in)
{
	const ui_control* control = ui_ctx_control(ui_input_base(ic));
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_POINTER;
	e.in.input = *in;
	e.in.input.at = ui_pointf(in->at.x - control->bounds.x, in->at.y - control->bounds.y);
	(void)ui_emit_event(ic, &e);
}

/* A point in the dips of the view's surface, in the control's layer pixels: what an inspect holds stays where it is on
   the screen while the view moves. */
static ld_pointf viewer_surface_at(const ui_ctx* c, ld_pointf surface)
{
	return ui_pointf(ui_px(c, surface.x - c->view->bounds.x), ui_px(c, surface.y - c->view->bounds.y));
}

/* A point in the view's dips, in the dips of its surface. */
static ld_pointf viewer_surface_dips(const ui_ctx* c, ld_pointf at)
{
	return ui_pointf(at.x + c->view->bounds.x, at.y + c->view->bounds.y);
}

/* Where an inspect's press was, in the view's dips. */
static ld_pointf viewer_inspect_from(const ui_ctx* c, const ui_viewer_state* v)
{
	return ui_pointf(v->inspect_at.x - c->view->bounds.x, v->inspect_at.y - c->view->bounds.y);
}

/* A larger pane can leave the press far off centre. Reach either edge in at most four fifths of the
   pointer travel available in that direction, without slowing down on a letterboxed axis. */
static float viewer_inspect_axis(float point, float shown, float port, float from, float to, float fit)
{
	const float start = point * shown;
	const float remaining = to < from ? start : shown - start;
	const float room = to < from ? from : port - from;
	const float speed = ui_maxf(1.0f / fit, remaining / ui_maxf(1.0f, 0.8f * room));
	return start + (to - from) * speed;
}

static viewer_pane viewer_inspect_pane(const ui_viewer_state* v, ld_rectf port, ld_sizef shown, ld_pointf from,
                                       ld_pointf to)
{
	const float fit = viewer_fit_scale(shown, ui_sizef(port.width, port.height));
	const float scale = v->inspect_width > 0.0f         ? v->inspect_width / shown.width
	                    : fit < 1.0f - viewer_tolerance ? 1.0f
	                                                    : 2.0f * fit;
	const ld_pointf mid = ui_pointf(port.x + port.width * 0.5f, port.y + port.height * 0.5f);
	const ld_pointf under = ui_pointf(viewer_inspect_axis(v->inspect_point.x, shown.width, port.width, from.x - port.x,
	                                                      to.x - port.x, fit),
	                                  viewer_inspect_axis(v->inspect_point.y, shown.height, port.height,
	                                                      from.y - port.y, to.y - port.y, fit));
	ld_pointf centre = ui_pointf(under.x - (to.x - mid.x) / scale, under.y - (to.y - mid.y) / scale);
	/* Held to what shows before the pane sees it: a centre of zero would be the picture's middle. */
	centre.x = viewer_clamp_axis(centre.x, shown.width, port.width, scale);
	centre.y = viewer_clamp_axis(centre.y, shown.height, port.height, scale);
	return viewer_pane_of(port, shown, scale, centre);
}

static viewer_layout viewer_lay_out(const ui_ctx* c, const ui_viewer_state* v)
{
	const viewer_picture pic = viewer_picture_of(v);
	const ld_sizef shown = viewer_shown(pic.size, pic.orientation);
	const ld_sizef other_shown = viewer_shown(v->other_size, v->other_orientation);
	viewer_layout l;
	ld_rectf main_port;
	ld_rectf other_port;
	memset(&l, 0, sizeof l);
	l.bounds = viewer_bounds(c);
	l.compared = v->compare != (uint32_t)UI_COMPARE_NONE && v->projection != (uint32_t)UI_PROJECT_PANORAMA &&
	             v->other.generation != 0 && other_shown.width > 0.0f && other_shown.height > 0.0f;
	main_port = l.bounds;
	other_port = l.bounds;
	if (l.compared && v->compare == (uint32_t)UI_COMPARE_SIDE)
	{
		const float half = ui_maxf(0.0f, (l.bounds.width - ui_px(c, viewer_side_gap(c))) * 0.5f);
		main_port.width = half;
		other_port.x = l.bounds.x + l.bounds.width - half;
		other_port.width = half;
	}
	l.divider = l.bounds.x + l.bounds.width * viewer_split_of(v);
	const bool inspect = viewer_inspecting(v) && shown.width > 0.0f && shown.height > 0.0f;
	if (inspect)
	{
		ld_pointf from = viewer_surface_at(c, v->inspect_at);
		ld_pointf to = viewer_surface_at(c, v->inspect_pointer);
		if (l.compared && v->compare == (uint32_t)UI_COMPARE_SIDE && from.x >= other_port.x)
		{
			/* Pressed in the other pane: the main one holds the same place of its own. */
			from.x -= other_port.x - main_port.x;
			to.x -= other_port.x - main_port.x;
		}
		l.main = viewer_inspect_pane(v, main_port, shown, from, to);
	}
	else
	{
		l.main = viewer_pane_of(main_port, shown,
		                        viewer_main_scale(v, shown, ui_sizef(main_port.width, main_port.height)), v->centre);
	}
	if (l.compared)
	{
		/* The two share their centre in what they picture, not in pixels: pictures of different sizes line up. */
		ld_pointf other_centre = ui_pointf(other_shown.width * 0.5f, other_shown.height * 0.5f);
		if (l.main.shown.width > 0.0f && l.main.shown.height > 0.0f)
		{
			other_centre.x = l.main.centre.x / l.main.shown.width * other_shown.width;
			other_centre.y = l.main.centre.y / l.main.shown.height * other_shown.height;
		}
		l.other = viewer_pane_of(other_port, other_shown,
		                         viewer_other_scale(inspect ? (uint32_t)UI_VIEWER_ZOOM : v->fit, &l.main, other_shown,
		                                            ui_sizef(other_port.width, other_port.height)),
		                         other_centre);
	}
	return l;
}

/* A point in the other pane of a side-by-side compare as the same point of the main pane, which every change
   anchors on. */
static ld_pointf viewer_main_point(const viewer_layout* l, const ui_viewer_state* v, ld_pointf at)
{
	if (l->compared && v->compare == (uint32_t)UI_COMPARE_SIDE && at.x >= l->other.port.x)
	{
		at.x -= l->other.port.x - l->main.port.x;
	}
	return at;
}

static ld_pointf viewer_at(const ui_ctx* c, ld_pointf dips)
{
	return ui_pointf(ui_px(c, dips.x), ui_px(c, dips.y));
}

static ld_rect viewer_px(ld_rectf r)
{
	ld_rect o;
	o.left = (int32_t)floorf(r.x + 0.5f);
	o.top = (int32_t)floorf(r.y + 0.5f);
	o.right = (int32_t)floorf(r.x + r.width + 0.5f);
	o.bottom = (int32_t)floorf(r.y + r.height + 0.5f);
	return o;
}

/* ---- Changing what shows -------------------------------------------------------------------------------------- */

/* A scale with the picture's point under anchor kept under it (Diffractor's set_anchored), the centre resolved
   against what shows. A pixel to a pixel is actual size. */
static ld_pointf viewer_anchor_centre(const viewer_pane* pane, float scale, ld_pointf anchor)
{
	const ld_pointf mid = viewer_port_middle(pane);
	const ld_pointf source = ui_pointf(pane->centre.x + (anchor.x - mid.x) / pane->scale,
	                                   pane->centre.y + (anchor.y - mid.y) / pane->scale);
	ld_pointf centre = ui_pointf(source.x - (anchor.x - mid.x) / scale, source.y - (anchor.y - mid.y) / scale);
	centre.x = viewer_clamp_axis(centre.x, pane->shown.width, pane->port.width, scale);
	centre.y = viewer_clamp_axis(centre.y, pane->shown.height, pane->port.height, scale);
	return centre;
}

static void viewer_set_anchored(ui_viewer_state* v, const viewer_pane* pane, float scale, ld_pointf anchor)
{
	v->fit = fabsf(scale - 1.0f) <= viewer_tolerance ? (uint32_t)UI_VIEWER_ACTUAL : (uint32_t)UI_VIEWER_ZOOM;
	v->zoom = scale;
	v->centre = viewer_anchor_centre(pane, scale, anchor);
}

/* Back to Fit; whether it was elsewhere. */
static bool viewer_to_fit(ui_viewer_state* v)
{
	const bool changed = v->fit != (uint32_t)UI_VIEWER_FIT;
	v->fit = (uint32_t)UI_VIEWER_FIT;
	return changed;
}

static float viewer_next_scale(const viewer_pane* pane, int32_t direction)
{
	const size_t count = sizeof viewer_ladder / sizeof viewer_ladder[0];
	const float current = pane->scale;
	const float fit = pane->fit;
	float next = direction > 0 ? INFINITY : fit;
	for (size_t i = 0; i <= count; ++i)
	{
		const float value = i < count ? viewer_ladder[i] : fit;
		const bool beyond = direction > 0 ? value > current + viewer_tolerance : value < current - viewer_tolerance;
		if (beyond && (direction > 0 ? value < next : value > next))
		{
			next = value;
		}
	}
	return isfinite(next) ? next : current;
}

/* Stepping out reaches Fit and stops there. */
static bool viewer_step(ui_viewer_state* v, const viewer_pane* pane, int32_t direction, ld_pointf anchor)
{
	if (pane->shown.width <= 0.0f || pane->shown.height <= 0.0f || direction == 0)
	{
		return false;
	}
	const float next = viewer_next_scale(pane, direction);
	if (direction < 0 && next <= pane->fit + viewer_tolerance)
	{
		return viewer_to_fit(v);
	}
	if (fabsf(next - pane->scale) <= viewer_tolerance)
	{
		return false;
	}
	viewer_set_anchored(v, pane, next, anchor);
	return true;
}

/* Between Fit and a pixel to a pixel - twice Fit where Fit is that already - about anchor. */
static bool viewer_toggle(ui_viewer_state* v, const viewer_pane* pane, ld_pointf anchor)
{
	if (pane->shown.width <= 0.0f || pane->shown.height <= 0.0f)
	{
		return false;
	}
	if (v->fit != (uint32_t)UI_VIEWER_FIT)
	{
		return viewer_to_fit(v);
	}
	viewer_set_anchored(v, pane, pane->fit < 1.0f - viewer_tolerance ? 1.0f : 2.0f * pane->fit, anchor);
	return true;
}

/* Moves the picture by delta pixels, as a drag carries it, held to what shows: whether it moved. */
static bool viewer_pan(ui_viewer_state* v, const viewer_pane* pane, ld_pointf delta)
{
	ld_pointf centre;
	bool moved;
	if (pane->scale <= 0.0f)
	{
		return false;
	}
	centre.x = viewer_clamp_axis(pane->centre.x - delta.x / pane->scale, pane->shown.width, pane->port.width,
	                             pane->scale);
	centre.y = viewer_clamp_axis(pane->centre.y - delta.y / pane->scale, pane->shown.height, pane->port.height,
	                             pane->scale);
	moved = centre.x != pane->centre.x || centre.y != pane->centre.y;
	v->centre = centre;
	return moved;
}

/* ---- Panoramas ------------------------------------------------------------------------------------------------ */

/* What of the sphere the picture holds, in the pixels of the whole panorama (Diffractor's prop::panorama_geometry). */
typedef struct viewer_sphere
{
	int32_t full_width;
	int32_t full_height;
	int32_t left;
	int32_t top;
	int32_t width;
	int32_t height;
} viewer_sphere;

/* The application's crop where it is the picture's size inside the whole panorama; else the full turn, the picture's
   height on the horizon, which is the identity for a true 2:1 sphere and the least wrong guess for a strip. */
static viewer_sphere viewer_sphere_of(const ui_viewer_state* v, ld_size size)
{
	viewer_sphere s;
	const ld_rect crop = v->pano_crop;
	const int64_t crop_width = (int64_t)crop.right - (int64_t)crop.left;
	const int64_t crop_height = (int64_t)crop.bottom - (int64_t)crop.top;
	memset(&s, 0, sizeof s);
	if (size.width <= 0 || size.height <= 0)
	{
		return s;
	}
	if (v->pano_full.width > 0 && v->pano_full.height > 0 && crop.left >= 0 && crop.top >= 0 &&
	    crop.right <= v->pano_full.width && crop.bottom <= v->pano_full.height && crop_width == (int64_t)size.width &&
	    crop_height == (int64_t)size.height)
	{
		s.full_width = v->pano_full.width;
		s.full_height = v->pano_full.height;
		s.left = crop.left;
		s.top = crop.top;
		s.width = size.width;
		s.height = size.height;
		return s;
	}
	s.full_width = size.width;
	s.full_height = size.height > size.width / 2 ? size.height : size.width / 2;
	s.left = 0;
	s.top = (s.full_height - size.height) / 2;
	s.width = size.width;
	s.height = size.height;
	return s;
}

static bool viewer_sphere_wraps(const viewer_sphere* s)
{
	return s->left <= 1 && s->width >= s->full_width - 2;
}

/* The camera, in degrees. */
typedef struct viewer_camera
{
	float yaw;
	float pitch;
	float fov;
} viewer_camera;

/* The camera the state holds; one never turned - its field of view 0 - looks at the middle of what the picture holds,
   so that a half sphere opens on itself rather than on the empty side. */
static viewer_camera viewer_camera_of(const ui_viewer_state* v, const viewer_sphere* s)
{
	viewer_camera cam;
	if (v->fov > 0.0f || s->full_width <= 0 || s->full_height <= 0)
	{
		cam.yaw = v->yaw;
		cam.pitch = ui_clampf(v->pitch, -90.0f, 90.0f);
		cam.fov = v->fov > 0.0f ? ui_clampf(v->fov, viewer_fov_min, viewer_fov_max) : viewer_fov_default;
		return cam;
	}
	{
		const double full_width = (double)s->full_width;
		const double full_height = (double)s->full_height;
		const double left = (double)s->left * 360.0 / full_width - 180.0;
		const double span = (double)s->width * 360.0 / full_width;
		const double top = 90.0 - (double)s->top * 180.0 / full_height;
		const double tall = (double)s->height * 180.0 / full_height;
		cam.yaw = remainderf((float)(left + span * 0.5), 360.0f);
		cam.pitch = ui_clampf((float)(top - tall * 0.5), -90.0f, 90.0f);
		cam.fov = viewer_fov_default;
	}
	return cam;
}

static viewer_camera viewer_camera_now(const ui_viewer_state* v)
{
	const viewer_sphere s = viewer_sphere_of(v, viewer_picture_of(v).size);
	return viewer_camera_of(v, &s);
}

static void viewer_set_camera(ui_viewer_state* v, viewer_camera cam)
{
	v->yaw = cam.yaw;
	v->pitch = cam.pitch;
	v->fov = cam.fov;
}

/* What a backend projects through (Diffractor's panorama_shader_params): the coverage's scales put a direction at the
   picture's left at u 0, and one a full turn on at full width over the crop's, so that u past 1 is sphere the picture
   does not hold. */
static draw_panorama_params viewer_panorama_params(const viewer_sphere* s, viewer_camera cam, ld_sizef port)
{
	draw_panorama_params p;
	const bool wraps = viewer_sphere_wraps(s);
	const double full_width = (double)(s->full_width > 1 ? s->full_width : 1);
	const double full_height = (double)(s->full_height > 1 ? s->full_height : 1);
	memset(&p, 0, sizeof p);
	p.yaw = (float)((double)cam.yaw * viewer_pi / 180.0);
	p.pitch = (float)((double)cam.pitch * viewer_pi / 180.0);
	p.tan_half_fov = (float)tan((double)cam.fov * viewer_pi / 360.0);
	p.aspect = port.width / ui_maxf(1.0f, port.height);
	p.longitude_left = (float)((double)s->left * 2.0 * viewer_pi / full_width - viewer_pi);
	p.u_scale = wraps ? 1.0f : (float)(full_width / (double)(s->width > 1 ? s->width : 1));
	p.latitude_top = (float)(viewer_pi * 0.5 - (double)s->top * viewer_pi / full_height);
	p.v_scale = (float)(full_height / (double)(s->height > 1 ? s->height : 1));
	p.wraps = wraps;
	return p;
}

/* A drag turns the world under the pointer: crossing the pane turns the camera by one field of view, whatever it is. */
static void viewer_turn(ui_viewer_state* v, viewer_camera cam, ld_pointf delta, float port_width)
{
	const float per_pixel = cam.fov / ui_maxf(1.0f, port_width);
	cam.yaw = remainderf(cam.yaw - delta.x * per_pixel, 360.0f);
	cam.pitch = ui_clampf(cam.pitch + delta.y * per_pixel, -90.0f, 90.0f);
	viewer_set_camera(v, cam);
}

/* The next field of view in (direction 1) or out (-1): false where it was the widest and stepped out, which leaves the
   projection as stepping out of Fit leaves zoom. Held at the narrowest. */
static bool viewer_fov_step(float* fov, int32_t direction)
{
	const size_t count = sizeof viewer_fov_ladder / sizeof viewer_fov_ladder[0];
	size_t i;
	if (direction > 0)
	{
		for (i = 0; i < count; ++i)
		{
			if (viewer_fov_ladder[i] < *fov - 0.01f)
			{
				*fov = viewer_fov_ladder[i];
				return true;
			}
		}
		return false;
	}
	for (i = count; i > 0; --i)
	{
		if (viewer_fov_ladder[i - 1] > *fov + 0.01f)
		{
			*fov = viewer_fov_ladder[i - 1];
			return true;
		}
	}
	return false;
}

/* A step of the scale, or of a panorama's field of view, about anchor: whether anything changed. */
static bool viewer_zoom(const ui_ctx* c, ui_viewer_state* v, int32_t direction, ld_pointf anchor)
{
	if (viewer_picture_empty(viewer_picture_of(v)))
	{
		return false;
	}
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
	{
		viewer_camera cam = viewer_camera_now(v);
		if (!viewer_fov_step(&cam.fov, direction))
		{
			if (direction < 0)
			{
				v->projection = (uint32_t)UI_PROJECT_FLAT;
				v->fit = (uint32_t)UI_VIEWER_FIT;
				return true;
			}
			return false;
		}
		viewer_set_camera(v, cam);
		return true;
	}
	{
		const viewer_layout l = viewer_lay_out(c, v);
		return viewer_step(v, &l.main, direction, viewer_main_point(&l, v, anchor));
	}
}

/* A panorama's camera that was never turned takes the middle of what the picture holds, written into the state. */
static void viewer_settle(ui_viewer_state* v)
{
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA && !(v->fov > 0.0f) &&
	    !viewer_picture_empty(viewer_picture_of(v)))
	{
		viewer_set_camera(v, viewer_camera_now(v));
	}
}

/* ---- Pixels bound to it --------------------------------------------------------------------------------------- */

/* The key the host holds the bound picture's texture by: the state's place, unique while the view shows. */
static uint64_t viewer_texture_key(const ui_viewer_state* v)
{
	return (uint64_t)(uintptr_t)(const void*)v;
}

/* The bound picture as a texture of the host's, uploaded again when its generation moves. */
static void viewer_upload(ui_ctx* c, ui_viewer_state* v)
{
	ui_ctrl_pixels_upload(c, viewer_texture_key(v), &v->pixels, &v->bound, &v->uploaded, &v->uploads, &v->upload_due);
}

static void viewer_drop(ui_ctx* c, ui_viewer_state* v)
{
	if (v->bound.generation != 0 && c->host != NULL && c->host->texture_drop != NULL)
	{
		c->host->texture_drop(c->host->ctx, c->window, viewer_texture_key(v));
	}
	memset(&v->bound, 0, sizeof v->bound);
	v->uploaded = 0;
	v->upload_due = 0;
}

/* ---- Drawing -------------------------------------------------------------------------------------------------- */

/* How a picture is sampled at a scale (Diffractor's eighth law): point at a pixel to a pixel and past three times,
   where pixels are to be seen; bilinear while it is dragged, an inspect's pointer away from its press too; bicubic
   once it rests. Point throughout where the application did not ask for smoothing. */
static draw_sampler viewer_sampler(const ui_viewer_state* v, float scale)
{
	if (v->smooth == 0 || fabsf(scale - 1.0f) <= viewer_tolerance || scale > 3.0f)
	{
		return DRAW_SAMPLER_POINT;
	}
	const bool moving = v->dragging == (uint8_t)VIEWER_DRAG_PAN || v->dragging == (uint8_t)VIEWER_DRAG_HOLD ||
	                    v->dragging == (uint8_t)VIEWER_DRAG_INSPECT_MOVED ||
	                    (v->dragging == (uint8_t)VIEWER_DRAG_INSPECT &&
	                     (v->inspect_pointer.x != v->inspect_at.x || v->inspect_pointer.y != v->inspect_at.y));
	return moving ? DRAW_SAMPLER_BILINEAR : DRAW_SAMPLER_BICUBIC;
}

static void viewer_draw(draw_recorder* rec, const ui_viewer_state* v, draw_texture_ref texture, const viewer_pane* pane,
                        uint32_t orientation, bool graded)
{
	const draw_quad q = viewer_quad(pane->picture, orientation);
	const draw_sampler sampler = viewer_sampler(v, pane->scale);
	ld_rect whole;
	memset(&whole, 0, sizeof whole);
	if (texture.generation == 0 || pane->picture.width <= 0.0f || pane->picture.height <= 0.0f)
	{
		return;
	}
	if (graded && v->grade != NULL && draw_transform_has_changes(v->grade))
	{
		draw_list_image_graded(rec, texture, &q, whole, 1.0f, sampler, v->grade);
		return;
	}
	draw_list_image_quad(rec, texture, &q, whole, 1.0f, sampler);
}

/* One pane's picture, clipped to the part of the control it owns. */
static void viewer_draw_clipped(draw_recorder* rec, const ui_viewer_state* v, draw_texture_ref texture,
                                const viewer_pane* pane, uint32_t orientation, bool graded, ld_rectf clip)
{
	draw_list_clip_push(rec, viewer_px(clip));
	viewer_draw(rec, v, texture, pane, orientation, graded);
	draw_list_clip_pop(rec);
}

/* What of the picture a pane shows, as fractions of it, and at what scale. */
static void viewer_note_part(ui_viewer_state* v, const viewer_pane* pane)
{
	const ld_rectf pic = pane->picture;
	if (pic.width <= 0.0f || pic.height <= 0.0f)
	{
		return;
	}
	const float x0 = ui_clampf((pane->port.x - pic.x) / pic.width, 0.0f, 1.0f);
	const float y0 = ui_clampf((pane->port.y - pic.y) / pic.height, 0.0f, 1.0f);
	const float x1 = ui_clampf((pane->port.x + pane->port.width - pic.x) / pic.width, 0.0f, 1.0f);
	const float y1 = ui_clampf((pane->port.y + pane->port.height - pic.y) / pic.height, 0.0f, 1.0f);
	v->part = ui_rectf(x0, y0, x1 - x0, y1 - y0);
	v->part_scale = pane->scale;
}

/* The application's own drawing over the picture, where it asked for it. */
static void viewer_overlay(ui_paint* p, ui_ctx* c, const ui_viewer_state* v, ld_rectf bounds)
{
	const ui_reply* answer = NULL;
	ui_event e = {0};
	if (!v->overlay)
	{
		return;
	}
	e.type = (uint16_t)UI_EV_PAINT;
	e.in.paint = (ui_paint_event){.rec = ui_paint_recorder(p),
	                              .pixels = viewer_px(bounds),
	                              .scale = c->scale,
	                              .now = c->now,
	                              .text = c->host != NULL ? c->host->text : NULL,
	                              .scratch = c->scratch};
	(void)ui_query(c, &e, &answer);
}

static void viewer_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_viewer_state* v = state;
	draw_recorder* rec = ui_paint_recorder(p);
	viewer_picture pic;
	(void)d;
	memset(&v->part, 0, sizeof v->part);
	v->part_scale = 0.0f;
	viewer_upload(c, v);
	ui_paint_salt(p, v->uploads);
	pic = viewer_picture_of(v);
	if (pic.texture.generation == 0 || viewer_picture_empty(pic))
	{
		return;
	}
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
	{
		const ld_rectf b = viewer_bounds(c);
		const viewer_sphere s = viewer_sphere_of(v, pic.size);
		const draw_panorama_params params = viewer_panorama_params(&s, viewer_camera_of(v, &s),
		                                                           ui_sizef(b.width, b.height));
		draw_list_panorama(rec, pic.texture, viewer_px(b), &params, 1.0f);
		viewer_overlay(p, c, v, b);
		return;
	}
	{
		const viewer_layout l = viewer_lay_out(c, v);
		ld_rectf left;
		ld_rectf right;
		if (!l.compared)
		{
			viewer_draw(rec, v, pic.texture, &l.main, pic.orientation, true);
			viewer_note_part(v, &l.main);
			viewer_overlay(p, c, v, l.bounds);
			return;
		}
		if (v->compare == (uint32_t)UI_COMPARE_SIDE)
		{
			viewer_draw_clipped(rec, v, pic.texture, &l.main, pic.orientation, true, l.main.port);
			viewer_draw_clipped(rec, v, v->other, &l.other, v->other_orientation, false, l.other.port);
			const ld_rectf rail = viewer_side_rail(c, v);
			if (rail.width > 0.0f)
			{
				ui_core_paint_rail(p, rail, rail, false, v->hold_hot);
			}
			viewer_overlay(p, c, v, l.bounds);
			return;
		}
		left = l.bounds;
		left.width = l.divider - l.bounds.x;
		right = l.bounds;
		right.x = l.divider;
		right.width = l.bounds.x + l.bounds.width - l.divider;
		viewer_draw_clipped(rec, v, pic.texture, &l.main, pic.orientation, true, left);
		viewer_draw_clipped(rec, v, v->other, &l.other, v->other_orientation, false, right);
		{
			const float line = ui_maxf(1.0f, ui_px(c, viewer_gap));
			const float knob = ui_px(c, viewer_handle);
			const draw_color colour = ui_color_draw(c->theme->accent);
			const float mid = l.bounds.y + l.bounds.height * 0.5f;
			draw_list_fill_rect(rec, viewer_px(ui_rectf(l.divider - line * 0.5f, l.bounds.y, line, l.bounds.height)),
			                    colour);
			draw_list_fill_ellipse(rec, viewer_px(ui_rectf(l.divider - knob * 0.5f, mid - knob * 0.5f, knob, knob)),
			                       colour);
		}
		viewer_overlay(p, c, v, l.bounds);
	}
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

/* Tells the view what shows changed, and draws it again. */
static void viewer_changed_view(ui_input_ctx* ic)
{
	ui_ctx_dirty(ui_input_base(ic));
	(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, 0);
}

static bool viewer_near_divider(const ui_ctx* c, const ui_viewer_state* v, const viewer_layout* l, ld_pointf at)
{
	return l->compared && v->compare == (uint32_t)UI_COMPARE_SPLIT && fabsf(at.x - l->divider) <= ui_px(c, viewer_grab);
}

static bool viewer_over_picture(const viewer_layout* l, const ui_viewer_state* v, ld_pointf at)
{
	if (viewer_picture_empty(viewer_picture_of(v)) || !ld_rectf_contains(l->bounds, at))
	{
		return false;
	}
	const bool other = l->compared && at.x >= (v->compare == (uint32_t)UI_COMPARE_SPLIT ? l->divider : l->other.port.x);
	const viewer_pane* pane = other ? &l->other : &l->main;
	return (v->compare == (uint32_t)UI_COMPARE_SPLIT || ld_rectf_contains(pane->port, at)) &&
	       ld_rectf_contains(pane->picture, at);
}

static void viewer_commit_inspect(ui_input_ctx* ic, ui_viewer_state* v, const viewer_pane* pane)
{
	v->fit = pane->scale <= pane->fit + viewer_tolerance     ? (uint32_t)UI_VIEWER_FIT
	         : fabsf(pane->scale - 1.0f) <= viewer_tolerance ? (uint32_t)UI_VIEWER_ACTUAL
	                                                         : (uint32_t)UI_VIEWER_ZOOM;
	v->zoom = pane->scale;
	v->centre = pane->centre;
	viewer_changed_view(ic);
}

/* Notes the centre an inspect shows now. */
static void viewer_inspect_note(const ui_ctx* c, ui_viewer_state* v)
{
	const viewer_layout l = viewer_lay_out(c, v);
	if (l.main.shown.width > 0.0f && l.main.shown.height > 0.0f)
	{
		v->inspect_centre = ui_pointf(l.main.centre.x / l.main.shown.width, l.main.centre.y / l.main.shown.height);
	}
}

static bool viewer_press(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_viewer_state* v, const ui_input* in)
{
	const viewer_layout l = viewer_lay_out(c, v);
	const ld_pointf at = viewer_at(c, in->at);
	if (in->button != (uint16_t)UI_POINTER_LEFT)
	{
		return false;
	}
	if ((ui_ctx_control(c)->flags & UI_FOCUSABLE) != 0)
	{
		ui_input_focus(ic);
	}
	if (viewer_holds(c, v, in->at))
	{
		/* What the application holds takes the press, a double click with it, and the press's drag to its release. */
		v->dragging = (uint8_t)VIEWER_DRAG_HOLD;
		v->hold_hot = true;
		ui_input_capture(ic);
		viewer_hold_cursor(ic, v);
		viewer_hold_emit(ic, in);
		return true;
	}
	v->hold_hot = false;
	const bool split = viewer_near_divider(c, v, &l, at);
	const bool click_zoom = (d->style & UI_VIEWER_CLICK_ZOOM) != 0 && v->projection != UI_PROJECT_PANORAMA &&
	                        viewer_over_picture(&l, v, at) &&
	                        (in->mods & (UI_MOD_CTRL | UI_MOD_SHIFT | UI_MOD_ALT | UI_MOD_META)) == 0;
	if (!split && in->clicks >= 2)
	{
		v->dragging = (uint8_t)VIEWER_DRAG_NONE;
		if ((d->style & UI_VIEWER_CLICK_ZOOM) == 0 && v->projection != UI_PROJECT_PANORAMA &&
		    viewer_toggle(v, &l.main, viewer_main_point(&l, v, at)))
		{
			viewer_changed_view(ic);
		}
		return true;
	}
	v->dragging = split ? VIEWER_DRAG_SPLIT : click_zoom ? VIEWER_DRAG_ZOOM : VIEWER_DRAG_PRESSED;
	v->grab = in->at;
	const bool inspect = !split && click_zoom && v->fit == UI_VIEWER_FIT && l.main.picture.width > 0.0f &&
	                     l.main.picture.height > 0.0f;
	if (inspect)
	{
		const ld_pointf look = viewer_main_point(&l, v, at);
		v->inspect_point = ui_pointf(ui_clampf((look.x - l.main.picture.x) / l.main.picture.width, 0.0f, 1.0f),
		                             ui_clampf((look.y - l.main.picture.y) / l.main.picture.height, 0.0f, 1.0f));
		v->inspect_at = viewer_surface_dips(c, in->at);
		v->inspect_pointer = v->inspect_at;
		v->inspect_width = 0.0f;
		v->wheel = 0.0f;
		v->dragging = VIEWER_DRAG_INSPECT;
		viewer_inspect_note(c, v);
		ui_ctx_dirty(c);
		ui_input_cursor(ic, UI_CURSOR_GRABBING);
	}
	ui_input_capture(ic);
	if (inspect)
	{
		/* Last: the view may hand the press to another viewer as it hears this (ui_viewer_hand_over). */
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, 0);
	}
	return true;
}

static bool viewer_move(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_viewer_state* v, const ui_input* in)
{
	if (v->dragging == (uint8_t)VIEWER_DRAG_HOLD)
	{
		viewer_hold_cursor(ic, v);
		viewer_hold_emit(ic, in);
		return true;
	}
	if (viewer_inspecting(v))
	{
		v->inspect_pointer = viewer_surface_dips(c, in->at);
		if (v->dragging == VIEWER_DRAG_INSPECT && ui_input_dragged(ic, viewer_inspect_from(c, v), in->at))
		{
			v->dragging = VIEWER_DRAG_INSPECT_MOVED;
		}
		viewer_inspect_note(c, v);
		ui_ctx_dirty(c);
		ui_input_cursor(ic, UI_CURSOR_GRABBING);
		return true;
	}
	const viewer_layout l = viewer_lay_out(c, v);
	const ld_pointf at = viewer_at(c, in->at);
	if (v->dragging == VIEWER_DRAG_PRESSED || v->dragging == VIEWER_DRAG_ZOOM)
	{
		if (!ui_input_dragged(ic, v->grab, in->at))
		{
			return true;
		}
		v->dragging = VIEWER_DRAG_PAN;
	}
	if (v->dragging == (uint8_t)VIEWER_DRAG_PAN)
	{
		const ld_pointf from = viewer_at(c, v->grab);
		const ld_pointf delta = ui_pointf(at.x - from.x, at.y - from.y);
		v->grab = in->at;
		if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
		{
			viewer_turn(v, viewer_camera_now(v), delta, l.bounds.width);
		}
		else
		{
			(void)viewer_pan(v, &l.main, delta);
		}
		ui_ctx_dirty(c);
		ui_input_cursor(ic, UI_CURSOR_GRABBING);
		return true;
	}
	if (v->dragging == (uint8_t)VIEWER_DRAG_SPLIT)
	{
		if (l.bounds.width > 0.0f)
		{
			v->split = ui_clampf((at.x - l.bounds.x) / l.bounds.width, 0.02f, 0.98f);
		}
		ui_ctx_dirty(c);
		ui_input_cursor(ic, UI_CURSOR_SIZE_H);
		return true;
	}
	/* Over what the application holds the view hears the pointer, and once more as it moves off. */
	const bool was_hot = v->hold_hot;
	v->hold_hot = viewer_holds(c, v, in->at);
	if (v->hold_hot)
	{
		viewer_hold_cursor(ic, v);
		viewer_hold_emit(ic, in);
		return true;
	}
	if (viewer_near_divider(c, v, &l, at))
	{
		ui_input_cursor(ic, UI_CURSOR_SIZE_H);
	}
	else if (v->projection == (uint32_t)UI_PROJECT_PANORAMA || viewer_magnified(&l.main))
	{
		ui_input_cursor(ic, UI_CURSOR_GRAB);
	}
	else if ((d->style & UI_VIEWER_CLICK_ZOOM) != 0 && viewer_over_picture(&l, v, at))
	{
		ui_input_cursor(ic, UI_CURSOR_ZOOM_IN);
	}
	else
	{
		ui_input_cursor(ic, UI_CURSOR_ARROW);
	}
	if (was_hot)
	{
		viewer_hold_emit(ic, in);
	}
	return true;
}

static bool viewer_release(ui_input_ctx* ic, ui_ctx* c, ui_viewer_state* v, const ui_input* in)
{
	if (in->button != UI_POINTER_LEFT)
	{
		return false;
	}
	const uint8_t was = v->dragging;
	if (viewer_inspecting(v))
	{
		v->inspect_pointer = viewer_surface_dips(c, in->at);
	}
	const viewer_layout l = viewer_lay_out(c, v);
	const bool clicked = !ui_input_dragged(ic, was == VIEWER_DRAG_INSPECT ? viewer_inspect_from(c, v) : v->grab,
	                                       in->at);
	v->dragging = (uint8_t)VIEWER_DRAG_NONE;
	if (was == (uint8_t)VIEWER_DRAG_NONE)
	{
		return false;
	}
	ui_input_release(ic);
	ui_ctx_dirty(c);
	if (was == (uint8_t)VIEWER_DRAG_HOLD)
	{
		v->hold_hot = viewer_holds(c, v, in->at);
		viewer_hold_emit(ic, in);
	}
	else if (was == (uint8_t)VIEWER_DRAG_PRESSED)
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_PRESS, 0);
	}
	else if (was == VIEWER_DRAG_INSPECT && clicked && l.main.shown.width > 0.0f)
	{
		/* A click keeps what it showed. */
		viewer_commit_inspect(ic, v, &l.main);
	}
	else if (was == VIEWER_DRAG_ZOOM)
	{
		const ld_pointf at = viewer_at(c, in->at);
		if (viewer_over_picture(&l, v, at) && clicked && viewer_toggle(v, &l.main, viewer_main_point(&l, v, at)))
		{
			viewer_changed_view(ic);
		}
	}
	else
	{
		/* A pan, a split, or an inspect that ended without being kept. */
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, 0);
	}
	return true;
}

/* Moves what shows further by delta pixels - right and down for positive - as the wheel and the arrows do: a
   panorama looks that way, a magnified picture pans. Whether it took it. */
static bool viewer_look(ui_ctx* c, ui_viewer_state* v, ld_pointf delta)
{
	const viewer_layout l = viewer_lay_out(c, v);
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
	{
		viewer_turn(v, viewer_camera_now(v), ui_pointf(-delta.x, -delta.y), l.bounds.width);
		return true;
	}
	if (!viewer_magnified(&l.main))
	{
		return false;
	}
	(void)viewer_pan(v, &l.main, ui_pointf(-delta.x, -delta.y));
	return true;
}

static bool viewer_wheel(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_viewer_state* v, const ui_input* in)
{
	const ld_pointf at = viewer_at(c, in->at);
	if (viewer_picture_empty(viewer_picture_of(v)))
	{
		return false;
	}
	const bool inspect = viewer_inspecting(v);
	const bool wheel_zoom = (d->style & UI_VIEWER_WHEEL_ZOOM) != 0 && in->delta.y != 0.0f;
	if (inspect || wheel_zoom || ui_ctrl_has_primary_mod(in->mods))
	{
		bool changed = false;
		v->wheel = ui_clampf(v->wheel - in->delta.y / viewer_notch, -8.0f, 8.0f);
		while (v->wheel >= 1.0f || v->wheel <= -1.0f)
		{
			const int32_t direction = v->wheel > 0.0f ? 1 : -1;
			v->wheel -= (float)direction;
			if (inspect)
			{
				/* The picture's point under the pointer stays under it: the layout keeps it there. */
				const viewer_layout l = viewer_lay_out(c, v);
				const float scale = viewer_next_scale(&l.main, direction);
				if (fabsf(scale - l.main.scale) > viewer_tolerance && l.main.shown.width > 0.0f)
				{
					v->inspect_width = scale * l.main.shown.width;
					ui_ctx_dirty(c);
				}
			}
			else
			{
				changed = viewer_zoom(c, v, direction, at) || changed;
			}
		}
		if (inspect)
		{
			viewer_inspect_note(c, v);
		}
		if (changed)
		{
			viewer_changed_view(ic);
		}
		return true;
	}
	if ((d->style & UI_VIEWER_WHEEL_PASS) != 0 && in->delta.y != 0.0f)
	{
		return false;
	}
	/* The wheel comes in dips. */
	if (!viewer_look(c, v, viewer_at(c, in->delta)))
	{
		return false;
	}
	viewer_changed_view(ic);
	return true;
}

/* A pinch: delta.x the factor it zooms by, above 1 to zoom in. */
static bool viewer_pinch(ui_input_ctx* ic, ui_ctx* c, ui_viewer_state* v, const ui_input* in)
{
	const float factor = in->delta.x;
	if (!(factor > 0.0f) || viewer_picture_empty(viewer_picture_of(v)))
	{
		return false;
	}
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
	{
		viewer_camera cam = viewer_camera_now(v);
		cam.fov = ui_clampf(cam.fov / factor, viewer_fov_min, viewer_fov_max);
		viewer_set_camera(v, cam);
	}
	else
	{
		const viewer_layout l = viewer_lay_out(c, v);
		const float target = ui_clampf(l.main.scale * factor, viewer_scale_min(l.main.fit),
		                               viewer_scale_max(l.main.fit));
		if (factor < 1.0f && target <= l.main.fit + viewer_tolerance)
		{
			(void)viewer_to_fit(v);
		}
		else
		{
			viewer_set_anchored(v, &l.main, target, viewer_main_point(&l, v, viewer_at(c, in->at)));
		}
	}
	viewer_changed_view(ic);
	return true;
}

static bool viewer_key(ui_input_ctx* ic, ui_ctx* c, ui_viewer_state* v, const ui_input* in)
{
	const viewer_layout l = viewer_lay_out(c, v);
	ld_pointf step = ui_pointf(0.0f, 0.0f);
	if (!ui_key_plain(in) || viewer_picture_empty(viewer_picture_of(v)))
	{
		return false;
	}
	if (viewer_inspecting(v))
	{
		const bool commit = in->key == UI_KEY_SPACE;
		if (commit || in->key == UI_KEY_ESCAPE)
		{
			v->dragging = VIEWER_DRAG_NONE;
			ui_input_release(ic);
			if (commit)
			{
				viewer_commit_inspect(ic, v, &l.main);
			}
			else
			{
				viewer_changed_view(ic);
			}
		}
		return true;
	}
	switch (in->key)
	{
	case UI_KEY_ESCAPE:
		if (v->projection == (uint32_t)UI_PROJECT_PANORAMA || !viewer_to_fit(v))
		{
			return false;
		}
		viewer_changed_view(ic);
		return true;
	case UI_KEY_ADD:
	case UI_KEY_EQUALS:
		if (viewer_zoom(c, v, 1, viewer_port_middle(&l.main)))
		{
			viewer_changed_view(ic);
		}
		return true;
	case UI_KEY_SUBTRACT:
	case UI_KEY_MINUS:
		if (viewer_zoom(c, v, -1, viewer_port_middle(&l.main)))
		{
			viewer_changed_view(ic);
		}
		return true;
	case UI_KEY_LEFT: step.x = -1.0f; break;
	case UI_KEY_RIGHT: step.x = 1.0f; break;
	case UI_KEY_UP: step.y = -1.0f; break;
	case UI_KEY_DOWN: step.y = 1.0f; break;
	default: return false;
	}
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
	{
		/* An arrow turns the camera by a tenth of its field of view: in pixels, a tenth of the pane's width. */
		const float by = l.bounds.width * viewer_key_step;
		if (!viewer_look(c, v, ui_pointf(step.x * by, step.y * by)))
		{
			return false;
		}
	}
	else if (!viewer_look(c, v,
	                      ui_pointf(step.x * l.main.port.width * viewer_key_step,
	                                step.y * l.main.port.height * viewer_key_step)))
	{
		return false;
	}
	viewer_changed_view(ic);
	return true;
}

static bool viewer_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_viewer_state* v = state;
	if (ui_ctx_disabled(c) && in->kind != UI_IN_CAPTURE_LOST)
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN: return viewer_press(ic, c, d, v, in);
	case UI_IN_POINTER_MOVE: return viewer_move(ic, c, d, v, in);
	case UI_IN_POINTER_UP: return viewer_release(ic, c, v, in);
	case UI_IN_CAPTURE_LOST:
	{
		const bool inspecting = viewer_inspecting(v);
		const bool held = v->dragging == (uint8_t)VIEWER_DRAG_HOLD;
		v->dragging = (uint8_t)VIEWER_DRAG_NONE;
		ui_ctx_dirty(c);
		if (inspecting)
		{
			/* The inspect ended: the view hears it, as it heard it begin. */
			(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, 0);
		}
		else if (held)
		{
			v->hold_hot = false;
			viewer_hold_emit(ic, in);
		}
		return true;
	}
	case UI_IN_POINTER_LEAVE:
		if (!v->hold_hot)
		{
			return false;
		}
		v->hold_hot = false;
		viewer_hold_emit(ic, in);
		return true;
	case UI_IN_WHEEL: return viewer_wheel(ic, c, d, v, in);
	case UI_IN_ZOOM: return viewer_inspecting(v) || viewer_pinch(ic, c, v, in);
	case UI_IN_KEY_DOWN: return viewer_key(ic, c, v, in);
	default: return false;
	}
}

/* ui's zoom commands while it has the keyboard: in, out, and back to Fit - or a panorama's own field of view. */
static bool viewer_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_viewer_state* v = state;
	const bool has = !viewer_picture_empty(viewer_picture_of(v));
	bool changed = false;
	(void)d;
	if (command != (uint32_t)UI_CMD_ZOOM_IN && command != (uint32_t)UI_CMD_ZOOM_OUT &&
	    command != (uint32_t)UI_CMD_ZOOM_RESET)
	{
		return false;
	}
	if (!run || !has)
	{
		return has;
	}
	if (command == (uint32_t)UI_CMD_ZOOM_RESET)
	{
		if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
		{
			viewer_camera cam = viewer_camera_now(v);
			changed = cam.fov != viewer_fov_default;
			cam.fov = viewer_fov_default;
			viewer_set_camera(v, cam);
		}
		else
		{
			changed = viewer_to_fit(v);
		}
	}
	else
	{
		const viewer_layout l = viewer_lay_out(c, v);
		changed = viewer_zoom(c, v, command == (uint32_t)UI_CMD_ZOOM_IN ? 1 : -1, viewer_port_middle(&l.main));
	}
	if (changed)
	{
		viewer_changed_view(ic);
	}
	return true;
}

/* ---- The agent ------------------------------------------------------------------------------------------------ */

/* The agent's value: the scale, screen pixels to a pixel of the picture, about the centre - 0 or less is Fit - or a
   panorama's field of view in degrees. */
static dd_status viewer_set_value(ui_input_ctx* ic, ui_ctx* c, ui_viewer_state* v, double number)
{
	if (!isfinite(number) || viewer_picture_empty(viewer_picture_of(v)))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
	{
		viewer_camera cam = viewer_camera_now(v);
		if (!(number > 0.0))
		{
			return DD_INVALID_ARGUMENT;
		}
		cam.fov = ui_clampf((float)number, viewer_fov_min, viewer_fov_max);
		viewer_set_camera(v, cam);
	}
	else if (!(number > 0.0))
	{
		(void)viewer_to_fit(v);
	}
	else
	{
		const viewer_layout l = viewer_lay_out(c, v);
		const double lo = (double)viewer_scale_min(l.main.fit);
		const double hi = (double)viewer_scale_max(l.main.fit);
		viewer_set_anchored(v, &l.main, (float)ui_clampd(number, lo, hi), viewer_port_middle(&l.main));
	}
	viewer_changed_view(ic);
	return DD_OK;
}

static dd_status viewer_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_viewer_state* v = state;
	(void)d;
	switch (action->kind)
	{
	case UI_DO_PRESS: (void)ui_emit(ic, (uint16_t)UI_EV_PRESS, 0); return DD_OK;
	case UI_DO_SET_VALUE: return viewer_set_value(ic, c, v, action->number);
	case UI_DO_SCROLL:
		if (viewer_picture_empty(viewer_picture_of(v)))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (viewer_look(c, v, viewer_at(c, action->delta)))
		{
			viewer_changed_view(ic);
		}
		return DD_OK;
	case UI_DO_TOGGLE:
	{
		const viewer_layout l = viewer_lay_out(c, v);
		if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
		{
			return DD_UNSUPPORTED;
		}
		if (viewer_toggle(v, &l.main, viewer_port_middle(&l.main)))
		{
			viewer_changed_view(ic);
		}
		return DD_OK;
	}
	default: return DD_UNSUPPORTED;
	}
}

/* ---- The rest of its life ------------------------------------------------------------------------------------- */

static void viewer_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_viewer_state* v = state;
	(void)c;
	(void)d;
	v->dragging = (uint8_t)VIEWER_DRAG_NONE;
	v->hold_hot = false;
	v->wheel = 0.0f;
	/* A view shown anew has nothing of the host's: what it bound is uploaded at its first frame. */
	memset(&v->bound, 0, sizeof v->bound);
	v->uploaded = 0;
	v->upload_due = 0;
	viewer_settle(v);
}

static void viewer_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	viewer_settle((ui_viewer_state*)state);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

/* As large as its picture at a pixel to a pixel - two of them side by side - within what it is given, its shape
   kept. */
static void viewer_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	const ui_ctx* c = ui_layout_base(l);
	const ui_viewer_state* v = state;
	const viewer_picture pic = viewer_picture_of(v);
	const ld_sizef shown = viewer_shown(pic.size, pic.orientation);
	const float scale = c->scale > 0.0f ? c->scale : 1.0f;
	ld_sizef want = ui_sizef(shown.width / scale, shown.height / scale);
	(void)d;
	if (v->measure_max_height > 0.0f)
	{
		avail.height = ui_minf(avail.height, v->measure_max_height);
	}
	if (v->compare == (uint32_t)UI_COMPARE_SIDE && v->other.generation != 0 && want.width > 0.0f)
	{
		want.width = want.width * 2.0f + viewer_side_gap(c);
	}
	if (want.width > avail.width && want.width > 0.0f)
	{
		want.height *= avail.width / want.width;
		want.width = avail.width;
	}
	if (want.height > avail.height && want.height > 0.0f)
	{
		want.width *= avail.height / want.height;
		want.height = avail.height;
	}
	*out = want;
}

/* A picture bound in place of a texture - a dd_image_view the application owns - or let go. */
static dd_status viewer_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_viewer_state* v = state;
	(void)d;
	switch (bound->kind)
	{
	case UI_BOUND_NONE:
		if (v->dragging != (uint8_t)VIEWER_DRAG_NONE)
		{
			v->dragging = (uint8_t)VIEWER_DRAG_NONE;
			ui_ctx_release_capture(c);
		}
		v->hold_hot = false;
		v->wheel = 0.0f;
		viewer_drop(c, v);
		memset(&v->pixels, 0, sizeof v->pixels);
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		return DD_OK;
	case UI_BOUND_PIXELS:
		if (!ui_ctrl_pixels_valid(&bound->as.pixels))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (v->dragging != (uint8_t)VIEWER_DRAG_NONE)
		{
			v->dragging = (uint8_t)VIEWER_DRAG_NONE;
			ui_ctx_release_capture(c);
		}
		v->hold_hot = false;
		v->wheel = 0.0f;
		v->pixels = bound->as.pixels;
		v->upload_due = 1;
		viewer_settle(v);
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		return DD_OK;
	case UI_BOUND_RECORDS:
	case UI_BOUND_TEXT:
	case UI_BOUND_DOCUMENT:
	case UI_BOUND_DIFF:
	case UI_BOUND_BYTES:
	case UI_BOUND_FORM: return DD_INVALID_ARGUMENT;
	}
	return DD_INVALID_ARGUMENT;
}

/* The bound pixels changed in place: uploaded again at the next frame. */
static void viewer_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_viewer_state* v = state;
	(void)d;
	(void)key;
	if (ui_ctrl_pixels_has(&v->pixels))
	{
		v->upload_due = 1;
	}
	ui_ctx_dirty(c);
}

static void viewer_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_ctx* c = ui_snapshot_base(s);
	const ui_viewer_state* v = state;
	(void)d;
	node->actions |= (uint64_t)(UI_CAN_PRESS | UI_CAN_SET_VALUE | UI_CAN_SCROLL);
	if (v->pending != 0)
	{
		node->state |= (uint64_t)UI_STATE_BUSY;
	}
	if (viewer_picture_empty(viewer_picture_of(v)))
	{
		return;
	}
	if (v->projection == (uint32_t)UI_PROJECT_PANORAMA)
	{
		const viewer_camera cam = viewer_camera_now(v);
		node->value = (double)cam.fov;
		node->min = (double)viewer_fov_min;
		node->max = (double)viewer_fov_max;
		node->text = viewer_panorama_name;
		node->state |= (uint64_t)UI_STATE_SCROLLABLE;
		return;
	}
	{
		const viewer_layout l = viewer_lay_out(c, v);
		node->actions |= (uint64_t)UI_CAN_TOGGLE;
		node->value = (double)l.main.scale;
		node->min = (double)viewer_scale_min(l.main.fit);
		node->max = (double)viewer_scale_max(l.main.fit);
		if (v->fit < sizeof viewer_fit_names / sizeof viewer_fit_names[0])
		{
			node->text = viewer_fit_names[v->fit];
		}
		if (viewer_magnified(&l.main))
		{
			node->state |= (uint64_t)UI_STATE_SCROLLABLE;
		}
		if (l.compared)
		{
			node->hint = v->compare == (uint32_t)UI_COMPARE_SIDE ? viewer_side_name : viewer_split_name;
		}
	}
}

static void viewer_close(ui_ctx* c, const ui_def* d, void* state)
{
	ui_viewer_state* v = state;
	(void)d;
	viewer_drop(c, v);
	v->dragging = (uint8_t)VIEWER_DRAG_NONE;
	v->hold_hot = false;
}

static const ui_kind_ops viewer_ops = {
	.kind = (uint32_t)UI_VIEWER,
	.state_size = (uint32_t)sizeof(ui_viewer_state),
	.state_align = (uint32_t)_Alignof(ui_viewer_state),
	.flags = (uint32_t)(UI_KIND_STATE | UI_KIND_WHEEL | UI_KIND_BINDS),
	.role = (uint32_t)UI_ROLE_IMAGE,
	.init = viewer_init,
	.update = viewer_update,
	.measure = viewer_measure,
	.paint = viewer_paint,
	.input = viewer_input,
	.command = viewer_command,
	.bind = viewer_bind,
	.changed = viewer_changed,
	.snapshot = viewer_snapshot,
	.act = viewer_act,
	.close = viewer_close,
};

const ui_kind_ops* ui_ops_viewer(void)
{
	return &viewer_ops;
}

/* ---- What the application calls ------------------------------------------------------------------------------- */

/* Viewer id's state, and its row; null for a control that is no viewer. */
static const ui_def* viewer_find(const ui_view* view, uint32_t id, uint32_t* row)
{
	const ui_def* d = view != NULL ? ui_def_find(view, id) : NULL;
	if (d == NULL || d->kind != (uint16_t)UI_VIEWER || d->state == 0)
	{
		return NULL;
	}
	*row = (uint32_t)(d - view->def);
	return d;
}

bool ui_viewer_inspecting(const ui_view* view, uint32_t id)
{
	uint32_t row = 0;
	const ui_def* d = viewer_find(view, id, &row);
	return d != NULL && viewer_inspecting((const ui_viewer_state*)(const void*)((const uint8_t*)view + d->state));
}

dd_status ui_viewer_hand_over(ui_view* view, uint32_t from, uint32_t to)
{
	uint32_t from_row = 0;
	uint32_t to_row = 0;
	const ui_def* from_def = viewer_find(view, from, &from_row);
	const ui_def* to_def = viewer_find(view, to, &to_row);
	if (from_def == NULL || to_def == NULL)
	{
		return DD_NOT_FOUND;
	}
	ui_viewer_state* a = (ui_viewer_state*)(void*)((uint8_t*)view + from_def->state);
	ui_viewer_state* b = (ui_viewer_state*)(void*)((uint8_t*)view + to_def->state);
	if (a == b || !viewer_inspecting(a) || view->window == NULL ||
	    !ui_capture_hand_over(view->window, view, from_row, to_row))
	{
		return DD_INVALID_ARGUMENT;
	}
	b->dragging = a->dragging;
	b->grab = a->grab;
	b->wheel = a->wheel;
	b->inspect_width = a->inspect_width;
	b->inspect_centre = a->inspect_centre;
	b->inspect_point = a->inspect_point;
	b->inspect_at = a->inspect_at;
	b->inspect_pointer = a->inspect_pointer;
	a->dragging = (uint8_t)VIEWER_DRAG_NONE;
	a->wheel = 0.0f;
	if (view->focus == from)
	{
		(void)ui_focus(view, to);
	}
	ui_update(view, from);
	ui_update(view, to);
	return DD_OK;
}
