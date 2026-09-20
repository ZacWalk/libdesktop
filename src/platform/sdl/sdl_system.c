// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system as a window shows it, over SDL: the theme, the screens and where they lie in the pixels windows
// are measured in, their scale and refresh, the caret's blink, and what this platform can do. Displays of different
// densities are placed side by side without overlap, as Windows' per-monitor virtual desktop has them, so a window's
// place on the screen means the same on every screen. It is fenced: it calls the system.

#include "sdl_internal.h"
#include "libdesktop/platform/image.h"

#include "libdesktop/text/date.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int32_t round_to_i32(double value)
{
	return (int32_t)floor(value + 0.5);
}

/* ---- The theme --------------------------------------------------------------------------------------------------- */

/* The screens and the theme are asked of SDL's video, which a run brings up. Out of a run they bring it up for their
   one answer and let it go, so that the answers are the same in a run and out of it. */
static bool video_probe_begin(void)
{
	return !sdl.video && SDL_InitSubSystem(SDL_INIT_VIDEO);
}

static void video_probe_end(bool probed)
{
	if (probed)
	{
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
	}
}

pf_appearance pf_system_appearance(void)
{
	pf_appearance result;
	memset(&result, 0, sizeof result);
	const bool probed = video_probe_begin();
	/* SDL asks the desktop's settings, which say nothing of high contrast: the system's own answer is. */
	result.dark = SDL_WasInit(SDL_INIT_VIDEO) != 0 && SDL_GetSystemTheme() == SDL_SYSTEM_THEME_DARK;
	video_probe_end(probed);
	result.high_contrast = sdl_os_high_contrast();
	result.accent = sdl_os_accent();
	return result;
}

/* A light theme's colours, as Windows' default theme gives them: SDL has no high-contrast themes to ask. */
uint32_t pf_system_color_value(pf_system_color color)
{
	switch (color)
	{
	case PF_COLOR_WINDOW: return 0xffffffffu;
	case PF_COLOR_WINDOW_TEXT: return 0xff000000u;
	case PF_COLOR_DESKTOP: return 0xff000000u;
	case PF_COLOR_BUTTON_FACE: return 0xfff0f0f0u;
	case PF_COLOR_BUTTON_TEXT: return 0xff000000u;
	case PF_COLOR_HIGHLIGHT: return 0xffd77800u;
	case PF_COLOR_HIGHLIGHT_TEXT: return 0xffffffffu;
	case PF_COLOR_GRAY_TEXT: return 0xff6d6d6du;
	case PF_COLOR_SCROLLBAR: return 0xffc8c8c8u;
	}
	return 0;
}

uint32_t pf_caret_blink_ms(void)
{
	return sdl_os_caret_blink_ms();
}

dd_status pf_format_calendar_day(int64_t local, dd_slice_u8 out, size_t* len)
{
	*len = 0;
	if (local < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const txt_day day = txt_date_to_day((txt_date){(uint64_t)local});
	if (txt_day_is_empty(day))
	{
		return DD_INVALID_ARGUMENT;
	}
	char date[16];
	const int count = snprintf(date, sizeof date, "%04" PRId32 "-%02" PRId32 "-%02" PRId32, day.year, day.month,
	                           day.day);
	if (count <= 0 || (size_t)count >= sizeof date)
	{
		return DD_UNSUPPORTED;
	}
	*len = (size_t)count;
	if (*len > out.len)
	{
		return DD_TOO_SMALL;
	}
	memcpy(out.p, date, *len);
	return DD_OK;
}

/* ---- The screens ------------------------------------------------------------------------------------------------- */

static ld_rect screen_rect(const SDL_Rect* r, float scale)
{
	ld_rect out;
	out.left = round_to_i32((double)r->x * (double)scale);
	out.top = round_to_i32((double)r->y * (double)scale);
	out.right = round_to_i32((double)(r->x + r->w) * (double)scale);
	out.bottom = round_to_i32((double)(r->y + r->h) * (double)scale);
	return out;
}

/* Whether a window system gives its windows a pixel density of their own, so that a point is more than a pixel: macOS
   and Wayland do, and X11 - whose scale the user sets and the interface follows - does not. */
static bool has_density(void)
{
	const char* driver = SDL_GetCurrentVideoDriver();
	return driver != NULL && (strcmp(driver, "cocoa") == 0 || strcmp(driver, "wayland") == 0);
}

/* Places the displays in screen pixels. Where they share a density, that is SDL's layout scaled; where they do not,
   each keeps its own extent in pixels and is packed against the display it touches - nearest the origin first - so that
   none overlaps another. */
static void layout_displays(sdl_display_slice displays)
{
	sdl_display* const all = displays.p;
	const size_t count = displays.len;
	if (count == 0)
	{
		return;
	}
	bool uniform = true;
	for (size_t i = 0; i < count; ++i)
	{
		if (fabsf(all[i].pixel_scale - all[0].pixel_scale) >= 0.001f)
		{
			uniform = false;
		}
	}
	for (size_t i = 0; i < count; ++i)
	{
		sdl_display* d = &all[i];
		if (uniform)
		{
			d->screen = screen_rect(&d->bounds, d->pixel_scale);
		}
		else
		{
			int32_t pw = round_to_i32((double)d->bounds.w * (double)d->pixel_scale);
			int32_t ph = round_to_i32((double)d->bounds.h * (double)d->pixel_scale);
			if (pw < 1)
			{
				pw = 1;
			}
			if (ph < 1)
			{
				ph = 1;
			}
			d->screen.left = d->bounds.x;
			d->screen.top = d->bounds.y;
			d->screen.right = d->bounds.x + pw;
			d->screen.bottom = d->bounds.y + ph;
		}
	}
	if (!uniform)
	{
		size_t order[SDLB_MAX_DISPLAYS];
		for (size_t i = 0; i < count; ++i)
		{
			order[i] = i;
		}
		/* Insertion sort by the distance of the display's corner from the origin. */
		for (size_t i = 1; i < count; ++i)
		{
			const size_t at = order[i];
			const int64_t key = (int64_t)all[at].bounds.x * all[at].bounds.x +
			                    (int64_t)all[at].bounds.y * all[at].bounds.y;
			size_t j = i;
			while (j > 0)
			{
				const size_t other = order[j - 1];
				const int64_t other_key = (int64_t)all[other].bounds.x * all[other].bounds.x +
				                          (int64_t)all[other].bounds.y * all[other].bounds.y;
				if (other_key <= key)
				{
					break;
				}
				order[j] = other;
				--j;
			}
			order[j] = at;
		}
		size_t placed[SDLB_MAX_DISPLAYS];
		size_t placed_count = 0;
		for (size_t i = 0; i < count; ++i)
		{
			sdl_display* d = &all[order[i]];
			const int32_t pw = d->screen.right - d->screen.left;
			const int32_t ph = d->screen.bottom - d->screen.top;
			int32_t px = d->bounds.x;
			int32_t py = d->bounds.y;
			for (size_t k = 0; k < placed_count; ++k)
			{
				const sdl_display* p = &all[placed[k]];
				const bool v_overlap = d->bounds.y < p->bounds.y + p->bounds.h &&
				                       d->bounds.y + d->bounds.h > p->bounds.y;
				const bool h_overlap = d->bounds.x < p->bounds.x + p->bounds.w &&
				                       d->bounds.x + d->bounds.w > p->bounds.x;
				if (v_overlap && d->bounds.x >= p->bounds.x + p->bounds.w)
				{
					px = p->screen.right +
					     round_to_i32((double)(d->bounds.x - (p->bounds.x + p->bounds.w)) * (double)d->pixel_scale);
					py = p->screen.top + round_to_i32((double)(d->bounds.y - p->bounds.y) * (double)p->pixel_scale);
				}
				else if (v_overlap && d->bounds.x + d->bounds.w <= p->bounds.x)
				{
					px = p->screen.left - pw -
					     round_to_i32((double)(p->bounds.x - (d->bounds.x + d->bounds.w)) * (double)d->pixel_scale);
					py = p->screen.top + round_to_i32((double)(d->bounds.y - p->bounds.y) * (double)p->pixel_scale);
				}
				else if (h_overlap && d->bounds.y >= p->bounds.y + p->bounds.h)
				{
					py = p->screen.bottom +
					     round_to_i32((double)(d->bounds.y - (p->bounds.y + p->bounds.h)) * (double)d->pixel_scale);
					px = p->screen.left + round_to_i32((double)(d->bounds.x - p->bounds.x) * (double)p->pixel_scale);
				}
				else if (h_overlap && d->bounds.y + d->bounds.h <= p->bounds.y)
				{
					py = p->screen.top - ph -
					     round_to_i32((double)(p->bounds.y - (d->bounds.y + d->bounds.h)) * (double)d->pixel_scale);
					px = p->screen.left + round_to_i32((double)(d->bounds.x - p->bounds.x) * (double)p->pixel_scale);
				}
			}
			d->screen.left = px;
			d->screen.top = py;
			d->screen.right = px + pw;
			d->screen.bottom = py + ph;
			placed[placed_count++] = order[i];
		}
	}
	for (size_t i = 0; i < count; ++i)
	{
		sdl_display* d = &all[i];
		const int32_t ux = d->screen.left + round_to_i32((double)(d->usable.x - d->bounds.x) * (double)d->pixel_scale);
		const int32_t uy = d->screen.top + round_to_i32((double)(d->usable.y - d->bounds.y) * (double)d->pixel_scale);
		d->screen_usable.left = ux;
		d->screen_usable.top = uy;
		d->screen_usable.right = ux + round_to_i32((double)d->usable.w * (double)d->pixel_scale);
		d->screen_usable.bottom = uy + round_to_i32((double)d->usable.h * (double)d->pixel_scale);
	}
}

size_t sdl_displays_get(sdl_display_slice room)
{
	sdl_display* const out = room.p;
	const size_t capacity = room.len;
	if (SDL_WasInit(SDL_INIT_VIDEO) == 0)
	{
		return 0;
	}
	int found = 0;
	SDL_DisplayID* ids = SDL_GetDisplays(&found);
	size_t count = 0;
	for (int i = 0; ids != NULL && i < found && count < capacity; ++i)
	{
		sdl_display* d = &out[count];
		memset(d, 0, sizeof *d);
		d->id = ids[i];
		float scale = SDL_GetDisplayContentScale(d->id);
		d->scale = scale < 0.5f ? 1.0f : scale;
		d->pixel_scale = has_density() ? d->scale : 1.0f;
		if (!SDL_GetDisplayBounds(d->id, &d->bounds))
		{
			continue;
		}
		if (!SDL_GetDisplayUsableBounds(d->id, &d->usable))
		{
			d->usable = d->bounds;
		}
		++count;
	}
	SDL_free(ids);
	layout_displays((sdl_display_slice){out, count});
	return count;
}

const sdl_display* sdl_display_for(sdl_display_view displays, ld_rect screen)
{
	const sdl_display* const all = displays.p;
	const size_t count = displays.len;
	const sdl_display* result = count != 0 ? &all[0] : NULL;
	int64_t largest = -1;
	for (size_t i = 0; i < count; ++i)
	{
		const ld_rect shared = ld_rect_intersect(screen, all[i].screen);
		const int64_t area = ld_rect_is_empty(shared)
		                         ? 0
		                         : (int64_t)(shared.right - shared.left) * (shared.bottom - shared.top);
		if (area > largest)
		{
			largest = area;
			result = &all[i];
		}
	}
	return result;
}

/* The display a point of SDL's desktop is on - the nearest, for a point outside them all - and the pixel it is
   there. */
ld_point sdl_points_to_screen(sdl_display_view displays, float x, float y)
{
	const sdl_display* const all = displays.p;
	const size_t count = displays.len;
	ld_point at;
	if (count == 0)
	{
		at.x = round_to_i32((double)x);
		at.y = round_to_i32((double)y);
		return at;
	}
	const sdl_display* chosen = &all[0];
	int64_t best = INT64_MAX;
	for (size_t i = 0; i < count; ++i)
	{
		const SDL_Rect* b = &all[i].bounds;
		const float dx = x < (float)b->x             ? (float)b->x - x
		                 : x >= (float)(b->x + b->w) ? x - (float)(b->x + b->w - 1)
		                                             : 0.0f;
		const float dy = y < (float)b->y             ? (float)b->y - y
		                 : y >= (float)(b->y + b->h) ? y - (float)(b->y + b->h - 1)
		                                             : 0.0f;
		const int64_t distance = (int64_t)(dx * dx + dy * dy);
		if (distance < best)
		{
			best = distance;
			chosen = &all[i];
			if (distance == 0)
			{
				break;
			}
		}
	}
	at.x = chosen->screen.left + round_to_i32((double)(x - (float)chosen->bounds.x) * (double)chosen->pixel_scale);
	at.y = chosen->screen.top + round_to_i32((double)(y - (float)chosen->bounds.y) * (double)chosen->pixel_scale);
	return at;
}

ld_point sdl_screen_to_points(sdl_display_view displays, ld_point screen, float* pixel_scale)
{
	const sdl_display* const all = displays.p;
	const size_t count = displays.len;
	ld_point at;
	if (count == 0)
	{
		if (pixel_scale != NULL)
		{
			*pixel_scale = 1.0f;
		}
		return screen;
	}
	const sdl_display* chosen = &all[0];
	int64_t best = INT64_MAX;
	for (size_t i = 0; i < count; ++i)
	{
		const ld_rect* s = &all[i].screen;
		const int32_t dx = screen.x < s->left     ? s->left - screen.x
		                   : screen.x >= s->right ? screen.x - (s->right - 1)
		                                          : 0;
		const int32_t dy = screen.y < s->top       ? s->top - screen.y
		                   : screen.y >= s->bottom ? screen.y - (s->bottom - 1)
		                                           : 0;
		const int64_t distance = (int64_t)dx * dx + (int64_t)dy * dy;
		if (distance < best)
		{
			best = distance;
			chosen = &all[i];
			if (distance == 0)
			{
				break;
			}
		}
	}
	if (pixel_scale != NULL)
	{
		*pixel_scale = chosen->pixel_scale;
	}
	at.x = chosen->bounds.x + round_to_i32((double)(screen.x - chosen->screen.left) / (double)chosen->pixel_scale);
	at.y = chosen->bounds.y + round_to_i32((double)(screen.y - chosen->screen.top) / (double)chosen->pixel_scale);
	return at;
}

static void copy_text(const sdl_chars out, const char* text)
{
	(void)snprintf(out.p, out.len, "%.*s", (int)(out.len - 1), text != NULL ? text : "");
}

static uint32_t refresh_of(SDL_DisplayID id)
{
	const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(id);
	return mode != NULL && mode->refresh_rate >= 1.0f ? (uint32_t)lroundf(mode->refresh_rate) : 60;
}

dd_status pf_monitors(pf_monitor_slice out, size_t* count)
{
	const bool probed = video_probe_begin();
	sdl_display all[SDLB_MAX_DISPLAYS];
	const size_t listed = sdl_displays_get((sdl_display_slice){all, SDLB_MAX_DISPLAYS});
	const SDL_DisplayID primary = listed != 0 ? SDL_GetPrimaryDisplay() : 0;
	pf_monitor items[SDLB_MAX_DISPLAYS];
	for (size_t i = 0; i < listed; ++i)
	{
		pf_monitor* m = &items[i];
		memset(m, 0, sizeof *m);
		m->bounds = all[i].screen;
		m->work = all[i].screen_usable;
		m->scale = (double)all[i].scale;
		m->refresh_hz = refresh_of(all[i].id);
		m->primary = all[i].id == primary;
		copy_text(sdl_chars_make(m->name, sizeof m->name), SDL_GetDisplayName(all[i].id));
		/* SDL names no connector, so a screen is known from one run to the next by its name, and among screens of one
		   name by where it comes in SDL's order, which follows the system's. */
		size_t same = 0;
		for (size_t k = 0; k < i; ++k)
		{
			if (strcmp(items[k].name, m->name) == 0)
			{
				++same;
			}
		}
		char id[96];
		(void)snprintf(id, sizeof id, "%.60s#%zu", m->name, same + 1);
		copy_text(sdl_chars_make(m->id, sizeof m->id), id);
	}
	video_probe_end(probed);
	if (count != NULL)
	{
		*count = listed;
	}
	/* The primary first, the rest in the order SDL gave them. */
	size_t at = 0;
	for (size_t pass = 0; pass < 2; ++pass)
	{
		for (size_t i = 0; i < listed; ++i)
		{
			if (items[i].primary != (pass == 0))
			{
				continue;
			}
			if (at < out.len)
			{
				out.p[at] = items[i];
			}
			++at;
		}
	}
	return listed > out.len ? DD_TOO_SMALL : DD_OK;
}

/* The primary screen's rate as the main thread last read it, for the other threads, which may not ask SDL; 0 before
   it has been. Atomic. */
static uint32_t primary_hz;

void sdl_primary_hz_refresh(void)
{
	(void)pf_native_display_hz(NULL);
}

uint32_t pf_native_display_hz(const pf_native* native)
{
	/* The display the window is on, or the primary where there is no window or SDL cannot say. */
	if (native != NULL && native->handle != NULL)
	{
		const SDL_DisplayID id = SDL_GetDisplayForWindow(native->handle);
		if (id != 0)
		{
			return refresh_of(id);
		}
	}
	if (!SDL_IsMainThread())
	{
		const uint32_t known = sys_atomic_load_u32(&primary_hz);
		return known != 0 ? known : 60;
	}
	const bool probed = video_probe_begin();
	const uint32_t hz = SDL_WasInit(SDL_INIT_VIDEO) != 0 ? refresh_of(SDL_GetPrimaryDisplay()) : 60;
	video_probe_end(probed);
	sys_atomic_store_u32(&primary_hz, hz);
	return hz;
}

/* ---- What this platform can do ----------------------------------------------------------------------------------- */

dd_string pf_system_description(void)
{
	static char text[96];
	if (text[0] == 0)
	{
		sdl_os_describe(sdl_chars_make(text, sizeof text));
	}
	return dd_string_cstr(text[0] != 0 ? text : "Unix");
}

uint32_t pf_capabilities(void)
{
	/* Popup windows of the system's, or windows of their own where it has none; per-pixel alpha; and a caption drawn by
	   the application, whose drag and resize SDL's hit test hands to the window system. */
	uint32_t caps = PF_CAP_POPUPS | PF_CAP_LAYERED | PF_CAP_DRAWN_CAPTION;
	if (sdl_gpu_usable())
	{
		caps |= PF_CAP_GPU;
	}
	caps |= sdl_os_caps() | sdl_clipboard_caps() | sdl_drag_caps() | sdl_dialogs_caps() | sdl_shell_caps() |
	        sdl_audio_caps() | sdl_access_caps();
	return caps;
}

void* pf_gpu_device(void)
{
	/* SDL's renderer keeps its device to itself: decoders make their own. */
	return NULL;
}

dd_status pf_video_surface_create(const dd_allocator* alloc, void* texture, uint32_t slice, int32_t width,
                                  int32_t height, dd_yuv_matrix matrix, dd_chroma_siting siting, bool limited_range,
                                  const draw_tone_map* map, pf_video_surface** out)
{
	(void)alloc;
	(void)texture;
	(void)slice;
	(void)width;
	(void)height;
	(void)matrix;
	(void)siting;
	(void)limited_range;
	(void)map;
	(void)out;
	return DD_UNSUPPORTED;
}

void pf_video_surface_destroy(pf_video_surface* surface)
{
	(void)surface;
}

const dd_image_view* pf_video_surface_read(pf_video_surface* surface)
{
	(void)surface;
	return NULL;
}

dd_status pf_tone_mapper_create(const dd_allocator* alloc, pf_tone_mapper** out)
{
	(void)alloc;
	(void)out;
	return DD_UNSUPPORTED;
}

void pf_tone_mapper_destroy(pf_tone_mapper* mapper)
{
	(void)mapper;
}

dd_status pf_tone_mapper_apply(pf_tone_mapper* mapper, const pf_video_planes* src, const draw_tone_map* map,
                               dd_image_slice dst)
{
	(void)mapper;
	(void)src;
	(void)map;
	(void)dst;
	return DD_UNSUPPORTED;
}

static void add_megabytes(pf_fact_fn add, void* ctx, const char* name, uint64_t bytes)
{
	uint8_t storage[24];
	ld_string_buf b = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	ld_string_buf_add_u64(&b, bytes / (1024 * 1024));
	add(ctx, dd_string_cstr(name), ld_string_buf_text(&b));
}

/* What the process holds and draws with: the device the windows are drawn on, where one is, and the memory the system
   counts. */
void pf_native_facts(pf_fact_fn add, void* ctx)
{
	const char* graphics = sdl_gpu_description();
	if (graphics[0] != 0)
	{
		add(ctx, dd_string_cstr("graphics"), dd_string_cstr(graphics));
	}
	uint64_t private_bytes = 0;
	uint64_t peak_bytes = 0;
	if (sdl_os_memory(&private_bytes, &peak_bytes))
	{
		add_megabytes(add, ctx, "memory_private_mb", private_bytes);
		add_megabytes(add, ctx, "memory_peak_mb", peak_bytes);
	}
}
