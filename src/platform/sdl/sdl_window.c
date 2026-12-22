// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the SDL backend's windows: creating and destroying a window of each kind, what the system says of one, and
// what the loop asks of it - its title, place, state, cursor, capture and input method - and the hit test of a drawn
// caption. Where there is no window system - SDL's offscreen driver - and for a window the application opens offscreen,
// nothing keeps the window's place or state, so this file does: a window's record says where it is and whether it is
// maximised, minimised, full screen or shown, and the commands change that. It is fenced: it calls the system.

#include "sdl_internal.h"

#include "libdesktop/sys/resources.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Pixels and points ------------------------------------------------------------------------------------------- */

static int32_t round_to_i32(double value)
{
	return (int32_t)floor(value + 0.5);
}

/* SDL's window size for a client area of pixels: at least a point, as SDL takes no window of none. */
static int points_of(int32_t pixels, float density)
{
	const int32_t points = round_to_i32((double)pixels / (double)(density > 0.0f ? density : 1.0f));
	return points < 1 ? 1 : points;
}

ld_point sdl_client_from_points(const pf_native* n, float x, float y)
{
	ld_point at;
	at.x = round_to_i32((double)x * (double)n->density);
	at.y = round_to_i32((double)y * (double)n->density);
	return at;
}

ld_size sdl_client_size(const pf_native* n)
{
	ld_size size;
	size.width = 0;
	size.height = 0;
	if (n->handle == NULL)
	{
		return size;
	}
	if (!n->managed)
	{
		return n->client;
	}
	int w = 0;
	int h = 0;
	if (n->scale_override > 0.0)
	{
		(void)SDL_GetWindowSize(n->handle, &w, &h);
		size.width = round_to_i32((double)w * (double)n->density);
		size.height = round_to_i32((double)h * (double)n->density);
		return size;
	}
	(void)SDL_GetWindowSizeInPixels(n->handle, &w, &h);
	size.width = w;
	size.height = h;
	return size;
}

/* ---- Where it is ------------------------------------------------------------------------------------------------- */

static ld_rect client_rect(const pf_native* n)
{
	const ld_point origin = sdl_origin(n);
	const ld_size size = sdl_client_size(n);
	ld_rect r;
	r.left = origin.x;
	r.top = origin.y;
	r.right = origin.x + size.width;
	r.bottom = origin.y + size.height;
	return r;
}

ld_point sdl_origin(const pf_native* n)
{
	if (!n->managed || n->handle == NULL)
	{
		return n->origin;
	}
	int x = 0;
	int y = 0;
	(void)SDL_GetWindowPosition(n->handle, &x, &y);
	/* A popup window's place is in points from its owner's client area. */
	if (n->kind == PF_WINDOW_POPUP && !n->stand_in && n->owner != NULL)
	{
		const ld_point owner = sdl_origin(n->owner);
		ld_point at;
		at.x = owner.x + round_to_i32((double)x * (double)n->density);
		at.y = owner.y + round_to_i32((double)y * (double)n->density);
		return at;
	}
	sdl_display all[SDLB_MAX_DISPLAYS];
	const size_t count = sdl_displays_get((sdl_display_slice){all, SDLB_MAX_DISPLAYS});
	return sdl_points_to_screen((sdl_display_view){all, count}, (float)x, (float)y);
}

/* The system's frame around the client area, in pixels: what a window with a caption of the system's has beyond it. */
static void borders_of(const pf_native* n, ld_rect* out)
{
	memset(out, 0, sizeof *out);
	if (!n->managed || n->handle == NULL || n->kind == PF_WINDOW_POPUP)
	{
		return;
	}
	int top = 0;
	int left = 0;
	int bottom = 0;
	int right = 0;
	if (!SDL_GetWindowBordersSize(n->handle, &top, &left, &bottom, &right))
	{
		return;
	}
	out->left = round_to_i32((double)left * (double)n->density);
	out->top = round_to_i32((double)top * (double)n->density);
	out->right = round_to_i32((double)right * (double)n->density);
	out->bottom = round_to_i32((double)bottom * (double)n->density);
}

bool sdl_update_metrics(pf_native* n)
{
	if (n->handle == NULL)
	{
		return false;
	}
	const double old_scale = n->scale;
	const float old_density = n->density;
	double scale = (double)SDL_GetWindowDisplayScale(n->handle);
	float density = SDL_GetWindowPixelDensity(n->handle);
	if (n->scale_override > 0.0)
	{
		scale = n->scale_override;
		density = (float)n->scale_override;
	}
	if (scale < 0.5)
	{
		scale = 1.0;
	}
	if (density < 0.5f)
	{
		density = 1.0f;
	}
	n->scale = scale;
	n->density = density;
	const bool changed = fabs(scale - old_scale) > 1e-6 || fabsf(density - old_density) > 1e-4f;
	/* A window the system does not keep has its size in pixels here, and it keeps its size in points, as the system's
	   does: its pixels follow the density. */
	if (changed && !n->managed && old_density > 0.0f)
	{
		n->client.width = round_to_i32((double)n->client.width * (double)density / (double)old_density);
		n->client.height = round_to_i32((double)n->client.height * (double)density / (double)old_density);
	}
	return changed;
}

bool sdl_can_be_seen(const pf_native* n)
{
	if (n->handle == NULL)
	{
		return false;
	}
	if (!n->managed)
	{
		return n->visible && !n->minimised;
	}
	const SDL_WindowFlags flags = SDL_GetWindowFlags(n->handle);
	return (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) == 0;
}

/* ---- The system's own state of a window -------------------------------------------------------------------------- */

/* Where the window returns when it is restored: its client area while it is neither maximised, minimised nor full
   screen, which SDL keeps no record of. */
void sdl_track_restored(pf_native* n)
{
	if (!n->managed || n->handle == NULL)
	{
		return;
	}
	const SDL_WindowFlags flags = SDL_GetWindowFlags(n->handle);
	if ((flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)) != 0)
	{
		return;
	}
	const ld_rect now = client_rect(n);
	if (!ld_rect_is_empty(now))
	{
		n->restored = now;
	}
}

void pf_native_get(const pf_native* n, pf_native_state* out)
{
	memset(out, 0, sizeof *out);
	if (n->handle == NULL)
	{
		return;
	}
	out->client = sdl_client_size(n);
	out->scale = n->scale;
	const ld_rect client = client_rect(n);
	ld_rect borders;
	borders_of(n, &borders);
	out->bounds.left = client.left - borders.left;
	out->bounds.top = client.top - borders.top;
	out->bounds.right = client.right + borders.right;
	out->bounds.bottom = client.bottom + borders.bottom;
	out->focused = n->focused;
	if (n->managed)
	{
		const SDL_WindowFlags flags = SDL_GetWindowFlags(n->handle);
		out->visible = (flags & SDL_WINDOW_HIDDEN) == 0;
		out->minimised = (flags & SDL_WINDOW_MINIMIZED) != 0;
		out->maximised = (flags & SDL_WINDOW_MAXIMIZED) != 0;
		out->fullscreen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
		out->occluded = !out->visible || out->minimised || (flags & SDL_WINDOW_OCCLUDED) != 0;
	}
	else
	{
		out->visible = n->visible;
		out->minimised = n->minimised;
		out->maximised = n->maximised;
		out->fullscreen = n->fullscreen;
		/* A window opened offscreen is hidden from no one but the application. */
		out->occluded = n->offscreen ? n->minimised : (!n->visible || n->minimised);
	}
	/* Where it returns to when restored, in screen pixels. */
	out->placement.valid = true;
	out->placement.maximised = out->maximised;
	out->placement.bounds = (out->maximised || out->minimised || out->fullscreen) && !ld_rect_is_empty(n->restored)
	                            ? n->restored
	                            : client;
}

/* ---- Moving and sizing a window the system does not keep --------------------------------------------------------- */

static void report_changed(pf_native* n)
{
	sdl_report_size(n);
	sdl_report_expose(n);
}

/* Gives the window of this record the client area rect, in screen pixels, and tells SDL its size. */
static void model_set_rect(pf_native* n, ld_rect rect)
{
	n->origin.x = rect.left;
	n->origin.y = rect.top;
	n->client.width = rect.right - rect.left < 1 ? 1 : rect.right - rect.left;
	n->client.height = rect.bottom - rect.top < 1 ? 1 : rect.bottom - rect.top;
	if (n->handle != NULL)
	{
		(void)SDL_SetWindowSize(n->handle, points_of(n->client.width, n->density),
		                        points_of(n->client.height, n->density));
		(void)SDL_SyncWindow(n->handle);
	}
}

/* The screen's area a window may fill: its work area, or - full screen - the whole of it. */
static ld_rect screen_area(const pf_native* n, bool whole)
{
	sdl_display all[SDLB_MAX_DISPLAYS];
	const size_t count = sdl_displays_get((sdl_display_slice){all, SDLB_MAX_DISPLAYS});
	const sdl_display* display = sdl_display_for((sdl_display_view){all, count}, client_rect(n));
	ld_rect area;
	if (display == NULL)
	{
		area.left = 0;
		area.top = 0;
		area.right = 1024;
		area.bottom = 768;
		return area;
	}
	area = whole ? display->screen : display->screen_usable;
	return area;
}

/* The client area a window of this record fills in its state now. */
static ld_rect state_rect(const pf_native* n)
{
	if (n->fullscreen)
	{
		return screen_area(n, true);
	}
	if (n->maximised)
	{
		return screen_area(n, false);
	}
	return n->restored;
}

static void model_command(pf_native* n, pf_command command)
{
	switch (command)
	{
	case PF_CMD_SHOW: n->visible = true; break;
	case PF_CMD_HIDE: n->visible = false; break;
	case PF_CMD_MINIMISE:
		if (n->kind != PF_WINDOW_APP && n->kind != PF_WINDOW_DIALOG)
		{
			return;
		}
		n->minimised = true;
		break;
	case PF_CMD_MAXIMISE:
		if (n->fullscreen || n->fixed_size || (n->kind != PF_WINDOW_APP && n->kind != PF_WINDOW_DIALOG))
		{
			return;
		}
		n->minimised = false;
		if (n->maximised)
		{
			n->maximised = false;
			model_set_rect(n, n->restored);
		}
		else
		{
			n->restored = client_rect(n);
			n->maximised = true;
			model_set_rect(n, state_rect(n));
		}
		break;
	case PF_CMD_RESTORE:
		if (n->minimised)
		{
			n->minimised = false;
		}
		else if (n->maximised && !n->fullscreen)
		{
			n->maximised = false;
			model_set_rect(n, n->restored);
		}
		break;
	case PF_CMD_FULLSCREEN:
		if (n->kind == PF_WINDOW_POPUP)
		{
			return;
		}
		if (n->fullscreen)
		{
			n->fullscreen = false;
			model_set_rect(n, state_rect(n));
		}
		else
		{
			if (!n->maximised)
			{
				n->restored = client_rect(n);
			}
			n->fullscreen = true;
			model_set_rect(n, state_rect(n));
		}
		break;
	case PF_CMD_ACTIVATE:
	case PF_CMD_FOCUS: return;
	}
	report_changed(n);
}

/* ---- Creating ---------------------------------------------------------------------------------------------------- */

static SDL_HitTestResult SDLCALL hit_test(SDL_Window* window, const SDL_Point* area, void* data)
{
	(void)window;
	pf_native* n = (pf_native*)data;
	if (n == NULL || n->dead || n->window == NULL || area == NULL)
	{
		return SDL_HITTEST_NORMAL;
	}
	/* What a point is to the window - the resize edges, then ui's caption - is the loop's to say. The maximise button
	   is an ordinary control here: its press and release reach ui as the pointer's. */
	switch (pf_core_hit(n->window, sdl_client_from_points(n, (float)area->x, (float)area->y)))
	{
	case PF_HIT_CAPTION: return SDL_HITTEST_DRAGGABLE;
	case PF_HIT_RESIZE_TOP: return SDL_HITTEST_RESIZE_TOP;
	case PF_HIT_RESIZE_BOTTOM: return SDL_HITTEST_RESIZE_BOTTOM;
	case PF_HIT_RESIZE_LEFT: return SDL_HITTEST_RESIZE_LEFT;
	case PF_HIT_RESIZE_RIGHT: return SDL_HITTEST_RESIZE_RIGHT;
	case PF_HIT_RESIZE_TOP_LEFT: return SDL_HITTEST_RESIZE_TOPLEFT;
	case PF_HIT_RESIZE_TOP_RIGHT: return SDL_HITTEST_RESIZE_TOPRIGHT;
	case PF_HIT_RESIZE_BOTTOM_LEFT: return SDL_HITTEST_RESIZE_BOTTOMLEFT;
	case PF_HIT_RESIZE_BOTTOM_RIGHT: return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
	case PF_HIT_CLIENT:
	case PF_HIT_MAXIMISE: return SDL_HITTEST_NORMAL;
	}
	return SDL_HITTEST_NORMAL;
}

static void* owner_handle(const pf_native* owner)
{
	return owner != NULL ? (void*)owner->handle : NULL;
}

/* A window of the system's of the kind a top-level window has, hidden. size is in points. */
static SDL_Window* create_window(pf_native* n, dd_string title, int width, int height, bool place, int x, int y,
                                 bool maximised)
{
	char text[512];
	sdl_cstr(sdl_chars_make(text, sizeof text), title);
	SDL_PropertiesID props = SDL_CreateProperties();
	(void)SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, text);
	(void)SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width);
	(void)SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height);
	(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
	(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
	const bool toplevel = n->kind == PF_WINDOW_APP || n->kind == PF_WINDOW_DIALOG;
	if (toplevel && !n->fixed_size)
	{
		(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
	}
	/* A drawn caption is the application's, and a presentation has none; a popup stand-in is no more than its
	   content. */
	if ((n->drawn_caption && toplevel) || !toplevel)
	{
		(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
	}
	const bool no_focus = n->offscreen || (n->flags & PF_WINDOW_NO_FOCUS) != 0 || n->kind == PF_WINDOW_PRESENTATION ||
	                      (n->kind == PF_WINDOW_POPUP && (n->popup_flags & PF_POPUP_FOCUS) == 0);
	if (no_focus)
	{
		(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, false);
	}
	/* A utility window has no taskbar entry of its own: it shows what the application's window shows. */
	if (!toplevel)
	{
		(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_UTILITY_BOOLEAN, true);
	}
	if (n->layered)
	{
		(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, true);
	}
	if (maximised)
	{
		(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_MAXIMIZED_BOOLEAN, true);
	}
	if (place)
	{
		(void)SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x);
		(void)SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
	}
	void* owner = owner_handle(n->owner);
	if (owner != NULL && n->kind != PF_WINDOW_POPUP)
	{
		(void)SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_PARENT_POINTER, owner);
		/* While it is open, its owner takes no input: the window system keeps it behind. */
		if (n->kind == PF_WINDOW_DIALOG && (n->flags & PF_WINDOW_MODAL) != 0)
		{
			(void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_MODAL_BOOLEAN, true);
		}
	}
	SDL_Window* window = SDL_CreateWindowWithProperties(props);
	SDL_DestroyProperties(props);
	return window;
}

/* The popup of the system's SDL makes: a menu, which takes the pointer, or a tooltip, which the pointer passes through.
   Offsets and size are in points from the owner's client area. */
static SDL_Window* create_popup(pf_native* n, int offset_x, int offset_y, int width, int height)
{
	if (sdl.headless || n->owner == NULL || n->owner->handle == NULL)
	{
		return NULL;
	}
	SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
	if (n->layered)
	{
		flags |= SDL_WINDOW_TOOLTIP | SDL_WINDOW_TRANSPARENT | SDL_WINDOW_NOT_FOCUSABLE;
	}
	else
	{
		flags |= SDL_WINDOW_POPUP_MENU;
		if ((n->popup_flags & PF_POPUP_FOCUS) == 0)
		{
			flags |= SDL_WINDOW_NOT_FOCUSABLE;
		}
	}
	return SDL_CreatePopupWindow(n->owner->handle, offset_x, offset_y, width, height, flags);
}

/* The display a window with no place of its own opens on: the primary. */
static const sdl_display* primary_display(sdl_display_view displays)
{
	const sdl_display* const all = displays.p;
	const size_t count = displays.len;
	const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
	for (size_t i = 0; i < count; ++i)
	{
		if (all[i].id == primary)
		{
			return &all[i];
		}
	}
	return count != 0 ? &all[0] : NULL;
}

/* A client area at scale 1 as a size in pixels at the display's. */
static ld_size pixels_of(ld_size logical, double scale)
{
	ld_size size;
	size.width = round_to_i32((double)logical.width * scale);
	size.height = round_to_i32((double)logical.height * scale);
	if (size.width < 1)
	{
		size.width = 1;
	}
	if (size.height < 1)
	{
		size.height = 1;
	}
	return size;
}

void sdl_apply_min_size(pf_native* n)
{
	if (!n->managed || n->handle == NULL)
	{
		return;
	}
	if (n->min_logical.width <= 0 && n->min_logical.height <= 0)
	{
		return;
	}
	const ld_size least = pixels_of(n->min_logical, n->scale);
	(void)SDL_SetWindowMinimumSize(n->handle, n->min_logical.width > 0 ? points_of(least.width, n->density) : 0,
	                               n->min_logical.height > 0 ? points_of(least.height, n->density) : 0);
}

/* The least a saved place may be, in logical units, to be a window's. */
enum
{
	SDLB_SAVED_MIN_WIDTH = 320,
	SDLB_SAVED_MIN_HEIGHT = 200
};

/* A client area of this size in the middle of the work area of a display, as a window with no place opens: no larger
   than the work area, so that its caption is never above the screen nor its edges past it. */
static ld_rect centred_on(const sdl_display* display, ld_size size)
{
	const ld_rect work = display->screen_usable;
	const int32_t width = size.width < work.right - work.left ? size.width : work.right - work.left;
	const int32_t height = size.height < work.bottom - work.top ? size.height : work.bottom - work.top;
	ld_rect r;
	r.left = work.left + (work.right - work.left - width) / 2;
	r.top = work.top + (work.bottom - work.top - height) / 2;
	r.right = r.left + width;
	r.bottom = r.top + height;
	return r;
}

/* Where a window opens that the application saved a place for: on the display it is mostly on - the first, where it is
   on none - kept inside that display's work area and no larger than it, or in the middle of the work area where it is
   on no display at all. A place no window would have - smaller than 320 by 200 logical units - is none: false, and the
   window opens as one with no place does. */
static bool place_saved(sdl_display_view all, ld_rect saved, const sdl_display** display, ld_rect* out)
{
	const sdl_display* d = sdl_display_for(all, saved);
	if (d == NULL)
	{
		return false;
	}
	ld_size size;
	size.width = saved.right - saved.left;
	size.height = saved.bottom - saved.top;
	const ld_rect work = d->screen_usable;
	if (size.width < round_to_i32((double)SDLB_SAVED_MIN_WIDTH * (double)d->scale) ||
	    size.height < round_to_i32((double)SDLB_SAVED_MIN_HEIGHT * (double)d->scale))
	{
		return false;
	}
	if (size.width > work.right - work.left)
	{
		size.width = work.right - work.left;
	}
	if (size.height > work.bottom - work.top)
	{
		size.height = work.bottom - work.top;
	}
	if (ld_rect_is_empty(ld_rect_intersect(saved, d->screen)))
	{
		*out = centred_on(d, size);
	}
	else
	{
		const int32_t left = saved.left < work.left                 ? work.left
		                     : saved.left > work.right - size.width ? work.right - size.width
		                                                            : saved.left;
		const int32_t top = saved.top < work.top                    ? work.top
		                    : saved.top > work.bottom - size.height ? work.bottom - size.height
		                                                            : saved.top;
		out->left = left;
		out->top = top;
		out->right = left + size.width;
		out->bottom = top + size.height;
	}
	*display = d;
	return true;
}

/* The window's icon, from the BMP the build embeds under a name - "app-icon.bmp", 128 x 128, for an application's
   windows - which the window system shows in its task list and on the frame; where the system keeps the icon in the
   bundle - macOS - none is set. Nothing embedded is no icon and no complaint; a BMP SDL cannot read, or a window system
   that cannot take the icon, is said in the application's log. */
static void set_icon(pf_native* n, const char* resource)
{
	if (!sdl_os_window_icons())
	{
		return;
	}
	const dd_view_u8 bmp = sys_resource_bytes(dd_string_cstr(resource));
	if (bmp.len == 0)
	{
		return;
	}
	SDL_IOStream* const stream = SDL_IOFromConstMem(bmp.p, bmp.len);
	SDL_Surface* const icon = stream != NULL ? SDL_LoadBMP_IO(stream, true) : NULL;
	char text[320];
	if (icon == NULL)
	{
		(void)snprintf(text, sizeof text, "Cannot decode the window icon: %.250s", SDL_GetError());
		sdl_log("sdl_window", text);
		return;
	}
	n->icon_given = true;
	/* SDL's offscreen and dummy drivers show no window and say that they cannot take an icon: that is not worth the
	   log. */
	if (!SDL_SetWindowIcon(n->handle, icon) && n->managed)
	{
		(void)snprintf(text, sizeof text, "Window icon unavailable: %.250s", SDL_GetError());
		sdl_log("sdl_window", text);
	}
	SDL_DestroySurface(icon);
}

size_t pf_native_size(void)
{
	return sizeof(pf_native);
}

dd_status pf_native_window_create(const pf_native_desc* desc, dd_slice_u8 block, pf_native** out)
{
	if (!sdl.video)
	{
		return DD_UNSUPPORTED;
	}
	if (block.p == NULL || block.len < sizeof(pf_native))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_native* n = (pf_native*)(void*)block.p;
	memset(n, 0, sizeof *n);
	n->window = desc->window;
	n->owner = desc->owner;
	n->kind = desc->kind;
	n->flags = desc->flags;
	n->popup_flags = desc->popup_flags;
	n->alpha = desc->alpha != 0 ? desc->alpha : 255;
	n->drawn_caption = (desc->flags & PF_WINDOW_DRAWN_CAPTION) != 0 &&
	                   (desc->kind == PF_WINDOW_APP || desc->kind == PF_WINDOW_DIALOG);
	n->offscreen = (desc->flags & PF_WINDOW_OFFSCREEN) != 0;
	n->layered = desc->kind == PF_WINDOW_POPUP && (desc->popup_flags & PF_POPUP_LAYERED) != 0;
	n->fixed_size = (desc->flags & PF_WINDOW_FIXED_SIZE) != 0;
	n->accepts_drops = (desc->flags & PF_WINDOW_ACCEPTS_DROPS) != 0;
	n->managed = !n->offscreen && !sdl.headless;
	n->min_logical = desc->min_size;
	n->cursor = PF_CURSOR_NORMAL;
	n->scale = 1.0;
	n->density = 1.0f;

	sdl_display all[SDLB_MAX_DISPLAYS];
	const size_t listed = sdl_displays_get((sdl_display_slice){all, SDLB_MAX_DISPLAYS});
	const sdl_display_view shown = {all, listed};

	const bool is_popup = desc->kind == PF_WINDOW_POPUP;
	const bool is_presentation = desc->kind == PF_WINDOW_PRESENTATION;
	const bool start_maximised = desc->kind == PF_WINDOW_APP &&
	                             ((desc->flags & PF_WINDOW_MAXIMISED) != 0 || desc->placement.maximised);

	/* The client area, in pixels, where it is on the screen and the display it opens on. A popup, a presentation, a
	   dialog and a window nobody sees are where they say, as large as they say. An application's window the user sees
	   takes the place the application saved, fitted to the work area (place_saved), and with none opens in the middle
	   of the primary display's work area; a dialog with none opens where the window system puts it. Each is as large as
	   its size at the density of the display it opens on. */
	const sdl_display* display = primary_display(shown);
	bool placed = is_popup || is_presentation; /* the window system is told where, not left to choose */
	const bool fitted = desc->kind == PF_WINDOW_APP && !n->offscreen;
	ld_rect rect;
	memset(&rect, 0, sizeof rect);
	if (!fitted && desc->placement.valid && !ld_rect_is_empty(desc->placement.bounds))
	{
		rect = desc->placement.bounds;
		const sdl_display* on = sdl_display_for(shown, rect);
		display = on != NULL ? on : display;
		placed = true;
	}
	else if (is_presentation && display != NULL)
	{
		rect = display->screen;
	}
	else if (fitted && desc->placement.valid && place_saved(shown, desc->placement.bounds, &display, &rect))
	{
		placed = true;
	}
	else
	{
		const ld_size size = pixels_of(desc->size, display != NULL ? (double)display->scale : 1.0);
		if (display != NULL && desc->kind == PF_WINDOW_APP)
		{
			rect = centred_on(display, size);
			placed = true;
		}
		else
		{
			rect.left = display != NULL ? display->screen_usable.left : 0;
			rect.top = display != NULL ? display->screen_usable.top : 0;
			rect.right = rect.left + size.width;
			rect.bottom = rect.top + size.height;
		}
	}
	const double scale = display != NULL ? (double)display->scale : 1.0;
	const float density_guess = display != NULL ? display->pixel_scale : 1.0f;
	if (rect.right - rect.left < 1)
	{
		rect.right = rect.left + 1;
	}
	if (rect.bottom - rect.top < 1)
	{
		rect.bottom = rect.top + 1;
	}
	const int width = points_of(rect.right - rect.left, density_guess);
	const int height = points_of(rect.bottom - rect.top, density_guess);

	SDL_Window* window = NULL;
	if (is_popup && n->managed && n->owner != NULL)
	{
		const ld_point owner = sdl_origin(n->owner);
		const int offset_x = round_to_i32((double)(rect.left - owner.x) /
		                                  (double)(n->owner->density > 0.0f ? n->owner->density : 1.0f));
		const int offset_y = round_to_i32((double)(rect.top - owner.y) /
		                                  (double)(n->owner->density > 0.0f ? n->owner->density : 1.0f));
		window = create_popup(n, offset_x, offset_y, width, height);
		n->stand_in = window == NULL;
	}
	else if (is_popup)
	{
		n->stand_in = true;
	}
	if (window == NULL)
	{
		bool place = false;
		float pixel_scale = 1.0f;
		ld_point at;
		at.x = 0;
		at.y = 0;
		if (n->managed && placed)
		{
			ld_point origin;
			origin.x = rect.left;
			origin.y = rect.top;
			at = sdl_screen_to_points(shown, origin, &pixel_scale);
			place = true;
		}
		window = create_window(n, desc->title, width, height, place, at.x, at.y, start_maximised && n->managed);
	}
	if (window == NULL)
	{
		char text[320];
		(void)snprintf(text, sizeof text, "The window system made no window: %.250s", SDL_GetError());
		sdl_log("sdl_window", text);
		return DD_IO;
	}
	n->handle = window;
	n->id = SDL_GetWindowID(window);
	(void)SDL_SetPointerProperty(SDL_GetWindowProperties(window), SDLB_PROP_NATIVE, n);
	if (n->drawn_caption)
	{
		(void)SDL_SetWindowHitTest(window, hit_test, n);
	}
	/* An application's own windows carry the icon; a dialog, a menu and a presentation do not. */
	if (desc->kind == PF_WINDOW_APP)
	{
		set_icon(n, "app-icon.bmp");
	}

	/* The scale and density the system gives it; a density other than the one the size was made for gives it another
	   size. */
	n->scale = scale;
	n->density = density_guess;
	(void)sdl_update_metrics(n);
	if (n->density != density_guess && n->managed)
	{
		(void)SDL_SetWindowSize(window, points_of(rect.right - rect.left, n->density),
		                        points_of(rect.bottom - rect.top, n->density));
	}
	if (!n->managed)
	{
		/* No window system keeps its place: this record does. */
		n->origin.x = rect.left;
		n->origin.y = rect.top;
		n->client.width = rect.right - rect.left;
		n->client.height = rect.bottom - rect.top;
		(void)SDL_SetWindowSize(window, points_of(n->client.width, n->density),
		                        points_of(n->client.height, n->density));
		n->restored = rect;
		if (start_maximised)
		{
			n->maximised = true;
			model_set_rect(n, screen_area(n, false));
		}
	}
	else
	{
		(void)SDL_SyncWindow(window);
		sdl_track_restored(n);
		/* Opened maximised, it returns to where it would have opened. */
		if (start_maximised)
		{
			n->restored = rect;
		}
	}

	/* The least the user may resize it to: a window the system does not keep is no one's to resize. */
	sdl_apply_min_size(n);
	if (n->layered && n->alpha != 255)
	{
		(void)SDL_SetWindowOpacity(window, (float)n->alpha / 255.0f);
	}
	if (n->accepts_drops)
	{
		sdl_drag_attach(n);
	}
	*out = n;
	return DD_OK;
}

void pf_native_window_destroy(pf_native* n)
{
	if (n == NULL)
	{
		return;
	}
	n->dead = true;
	sdl_drag_detach(n);
	sdl_gpu_detach(n);
	sdl_surface_free(n);
	if (n->handle != NULL)
	{
		if (n->capturing)
		{
			(void)SDL_CaptureMouse(false);
		}
		if (SDL_TextInputActive(n->handle))
		{
			(void)SDL_StopTextInput(n->handle);
		}
		(void)SDL_ClearProperty(SDL_GetWindowProperties(n->handle), SDLB_PROP_NATIVE);
		SDL_DestroyWindow(n->handle);
	}
	n->handle = NULL;
}

/* ---- What the loop asks of a window ------------------------------------------------------------------------------ */

void pf_native_set_title(pf_native* n, dd_string title)
{
	if (n->handle == NULL)
	{
		return;
	}
	char text[512];
	sdl_cstr(sdl_chars_make(text, sizeof text), title);
	(void)SDL_SetWindowTitle(n->handle, text);
}

/* SDL's position for the client area's top left: in points from the owner's client area for a popup window of the
   system's, and in the desktop's for the rest. */
static void place_managed(pf_native* n, ld_point origin)
{
	if (n->kind == PF_WINDOW_POPUP && !n->stand_in && n->owner != NULL)
	{
		const ld_point owner = sdl_origin(n->owner);
		const float density = n->density > 0.0f ? n->density : 1.0f;
		(void)SDL_SetWindowPosition(n->handle, round_to_i32((double)(origin.x - owner.x) / (double)density),
		                            round_to_i32((double)(origin.y - owner.y) / (double)density));
		return;
	}
	sdl_display all[SDLB_MAX_DISPLAYS];
	const size_t count = sdl_displays_get((sdl_display_slice){all, SDLB_MAX_DISPLAYS});
	float pixel_scale = 1.0f;
	const ld_point at = sdl_screen_to_points((sdl_display_view){all, count}, origin, &pixel_scale);
	(void)SDL_SetWindowPosition(n->handle, at.x, at.y);
}

void pf_native_set_bounds(pf_native* n, ld_rect bounds)
{
	if (n->handle == NULL)
	{
		return;
	}
	/* The frame's rectangle: the client area is what is inside the system's frame around it. */
	ld_rect borders;
	borders_of(n, &borders);
	ld_rect client;
	client.left = bounds.left + borders.left;
	client.top = bounds.top + borders.top;
	client.right = bounds.right - borders.right;
	client.bottom = bounds.bottom - borders.bottom;
	if (!n->managed)
	{
		model_set_rect(n, client);
		if (!n->maximised && !n->fullscreen)
		{
			n->restored = client_rect(n);
		}
		report_changed(n);
		return;
	}
	ld_point origin;
	origin.x = client.left;
	origin.y = client.top;
	place_managed(n, origin);
	(void)SDL_SetWindowSize(n->handle, points_of(client.right - client.left, n->density),
	                        points_of(client.bottom - client.top, n->density));
	(void)SDL_SyncWindow(n->handle);
	sdl_track_restored(n);
}

void pf_native_set_client_size(pf_native* n, ld_size size)
{
	if (n->handle == NULL || size.width <= 0 || size.height <= 0)
	{
		return;
	}
	if (!n->managed)
	{
		if (n->maximised || n->minimised || n->fullscreen)
		{
			return;
		}
		ld_rect rect = client_rect(n);
		rect.right = rect.left + size.width;
		rect.bottom = rect.top + size.height;
		model_set_rect(n, rect);
		n->restored = client_rect(n);
		report_changed(n);
		return;
	}
	const SDL_WindowFlags flags = SDL_GetWindowFlags(n->handle);
	if ((flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)) != 0)
	{
		return;
	}
	(void)SDL_SetWindowSize(n->handle, points_of(size.width, n->density), points_of(size.height, n->density));
	(void)SDL_SyncWindow(n->handle);
	sdl_track_restored(n);
}

void pf_native_command(pf_native* n, pf_command command)
{
	if (n->handle == NULL)
	{
		return;
	}
	if (!n->managed)
	{
		model_command(n, command);
		return;
	}
	const SDL_WindowFlags flags = SDL_GetWindowFlags(n->handle);
	const bool activates = (n->kind == PF_WINDOW_APP || n->kind == PF_WINDOW_DIALOG) &&
	                       (n->flags & PF_WINDOW_NO_FOCUS) == 0;
	switch (command)
	{
	case PF_CMD_SHOW:
		(void)SDL_ShowWindow(n->handle);
		if (activates)
		{
			(void)SDL_RaiseWindow(n->handle);
		}
		break;
	case PF_CMD_HIDE: (void)SDL_HideWindow(n->handle); break;
	case PF_CMD_MINIMISE:
		if (n->kind == PF_WINDOW_APP || n->kind == PF_WINDOW_DIALOG)
		{
			(void)SDL_MinimizeWindow(n->handle);
		}
		break;
	case PF_CMD_MAXIMISE:
		if ((flags & SDL_WINDOW_FULLSCREEN) != 0 || n->fixed_size)
		{
			break;
		}
		if ((flags & SDL_WINDOW_MAXIMIZED) != 0)
		{
			(void)SDL_RestoreWindow(n->handle);
		}
		else
		{
			(void)SDL_MaximizeWindow(n->handle);
		}
		break;
	case PF_CMD_RESTORE: (void)SDL_RestoreWindow(n->handle); break;
	case PF_CMD_FULLSCREEN:
		if (n->kind != PF_WINDOW_POPUP)
		{
			(void)SDL_SetWindowFullscreen(n->handle, (flags & SDL_WINDOW_FULLSCREEN) == 0);
		}
		break;
	case PF_CMD_ACTIVATE:
		if ((flags & SDL_WINDOW_MINIMIZED) != 0)
		{
			(void)SDL_RestoreWindow(n->handle);
		}
		(void)SDL_ShowWindow(n->handle);
		/* The window system declined to move the keyboard: the window's button flashes instead. */
		if (!SDL_RaiseWindow(n->handle))
		{
			(void)SDL_FlashWindow(n->handle, SDL_FLASH_UNTIL_FOCUSED);
		}
		break;
	case PF_CMD_FOCUS:
		if (activates)
		{
			(void)SDL_RaiseWindow(n->handle);
		}
		break;
	}
	/* The state is read at once by whoever asked, where the window system answers in its own time. */
	(void)SDL_SyncWindow(n->handle);
	sdl_track_restored(n);
	sdl_report_size(n);
}

/* ---- The pointer's shape, its capture and the input method's place ----------------------------------------------- */

static SDL_SystemCursor system_cursor_of(pf_cursor cursor)
{
	switch (cursor)
	{
	case PF_CURSOR_LINK:
	case PF_CURSOR_HAND_UP:
	case PF_CURSOR_HAND_DOWN: return SDL_SYSTEM_CURSOR_POINTER;
	case PF_CURSOR_TEXT: return SDL_SYSTEM_CURSOR_TEXT;
	case PF_CURSOR_MOVE:
	case PF_CURSOR_SIZE_ALL: return SDL_SYSTEM_CURSOR_MOVE;
	case PF_CURSOR_SIZE_WE: return SDL_SYSTEM_CURSOR_EW_RESIZE;
	case PF_CURSOR_SIZE_NS: return SDL_SYSTEM_CURSOR_NS_RESIZE;
	case PF_CURSOR_SIZE_NWSE: return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
	case PF_CURSOR_SIZE_NESW: return SDL_SYSTEM_CURSOR_NESW_RESIZE;
	case PF_CURSOR_ZOOM:
	case PF_CURSOR_SELECT: return SDL_SYSTEM_CURSOR_CROSSHAIR;
	case PF_CURSOR_WAIT: return SDL_SYSTEM_CURSOR_WAIT;
	case PF_CURSOR_NO: return SDL_SYSTEM_CURSOR_NOT_ALLOWED;
	case PF_CURSOR_NORMAL:
	case PF_CURSOR_NONE: return SDL_SYSTEM_CURSOR_DEFAULT;
	}
	return SDL_SYSTEM_CURSOR_DEFAULT;
}

/* The cursor is the system's, shared by the application's windows: it is applied as the pointer comes to a window, and
   when a window asks for another while the pointer is in it. */
void sdl_apply_cursor(pf_native* n)
{
	pf_cursor cursor = n->cursor;
	if ((int)cursor < 0 || (int)cursor >= SDLB_CURSOR_COUNT)
	{
		cursor = PF_CURSOR_NORMAL;
	}
	sdl.cursor_shown = cursor;
	if (cursor == PF_CURSOR_NONE)
	{
		(void)SDL_HideCursor();
		sdl.cursor_hidden = true;
		return;
	}
	if (sdl.cursor_hidden)
	{
		(void)SDL_ShowCursor();
		sdl.cursor_hidden = false;
	}
	/* A video driver with no cursors - SDL's offscreen one - makes none, and the window system's own cursor stays. */
	if (sdl.cursors[cursor] == NULL)
	{
		sdl.cursors[cursor] = SDL_CreateSystemCursor(system_cursor_of(cursor));
	}
	if (sdl.cursors[cursor] != NULL)
	{
		(void)SDL_SetCursor(sdl.cursors[cursor]);
	}
}

void pf_native_set_cursor(pf_native* n, pf_cursor cursor)
{
	if ((int)cursor < 0 || (int)cursor >= SDLB_CURSOR_COUNT)
	{
		cursor = PF_CURSOR_NORMAL;
	}
	n->cursor = cursor;
	/* Only a window the pointer is in answers for it. */
	if (n->inside || n->capturing)
	{
		sdl_apply_cursor(n);
	}
}

void pf_native_set_capture(pf_native* n, bool capture)
{
	n->capturing = capture;
	/* Where the window system lets an application have the pointer beyond its windows: the press goes on wherever it
	   is. */
	(void)SDL_CaptureMouse(capture);
}

/* The input method is on while a control takes typing, and places what it shows - its candidates - by the caret's
   box. */
void sdl_apply_ime(pf_native* n)
{
	if (n->handle == NULL)
	{
		return;
	}
	if (!n->ime_active)
	{
		if (SDL_TextInputActive(n->handle))
		{
			(void)SDL_StopTextInput(n->handle);
		}
		return;
	}
	if (!SDL_TextInputActive(n->handle))
	{
		(void)SDL_StartTextInput(n->handle);
	}
	const ld_rect caret = n->ime_caret;
	if (caret.right <= caret.left || caret.bottom <= caret.top)
	{
		return;
	}
	const float density = n->density > 0.0f ? n->density : 1.0f;
	SDL_Rect area;
	area.x = round_to_i32((double)caret.left / (double)density);
	area.y = round_to_i32((double)caret.top / (double)density);
	area.w = round_to_i32((double)(caret.right - caret.left) / (double)density);
	area.h = round_to_i32((double)(caret.bottom - caret.top) / (double)density);
	if (area.w < 1)
	{
		area.w = 1;
	}
	if (area.h < 1)
	{
		area.h = 1;
	}
	(void)SDL_SetTextInputArea(n->handle, &area, 0);
}

void pf_native_set_ime(pf_native* n, bool active, ld_rect caret)
{
	n->ime_active = active;
	n->ime_caret = caret;
	if (!active && n->composing)
	{
		pf_event e;
		memset(&e, 0, sizeof e);
		e.kind = PF_EV_INPUT;
		e.input.kind = PF_IN_COMPOSE;
		n->composing = false;
		(void)sdl_report(n, &e);
	}
	sdl_apply_ime(n);
}

void pf_native_set_dark_caption(pf_native* n, bool dark)
{
	if (n->handle == NULL || (n->kind != PF_WINDOW_APP && n->kind != PF_WINDOW_DIALOG) || n->offscreen)
	{
		return;
	}
	(void)sdl_os_set_dark_caption(n->handle, dark);
}

void pf_native_set_enabled(pf_native* n, bool enabled)
{
	if (enabled)
	{
		if (n->disable_count != 0)
		{
			--n->disable_count;
		}
	}
	else
	{
		++n->disable_count;
	}
}

ld_point pf_native_to_screen(const pf_native* n, ld_point client)
{
	const ld_point origin = sdl_origin(n);
	ld_point at;
	at.x = origin.x + client.x;
	at.y = origin.y + client.y;
	return at;
}

ld_point pf_native_from_screen(const pf_native* n, ld_point screen)
{
	const ld_point origin = sdl_origin(n);
	ld_point at;
	at.x = screen.x - origin.x;
	at.y = screen.y - origin.y;
	return at;
}

void* pf_native_handle(const pf_native* n)
{
	return n != NULL ? (void*)n->handle : NULL;
}

/* ---- Test seams -------------------------------------------------------------------------------------------------- */

SDL_HitTestResult sdl_test_hit(pf_native* n, SDL_Point point)
{
	if (n == NULL || n->handle == NULL)
	{
		return SDL_HITTEST_NORMAL;
	}
	return hit_test(n->handle, &point, n);
}

bool sdl_test_set_icon(pf_native* n, const char* resource)
{
	if (n == NULL || n->handle == NULL)
	{
		return false;
	}
	n->icon_given = false;
	set_icon(n, resource);
	return n->icon_given;
}

void sdl_test_set_scale(pf_native* n, double scale)
{
	if (n == NULL || n->handle == NULL)
	{
		return;
	}
	n->scale_override = scale > 0.0 ? scale : 0.0;
	/* The system reports it as it does when a window comes to a screen of another density. */
	SDL_Event e;
	SDL_zero(e);
	e.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
	e.window.windowID = n->id;
	(void)SDL_PushEvent(&e);
}
