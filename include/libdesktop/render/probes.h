// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Platform rendering and font diagnostic probes.

#pragma once

#include "libdesktop/platform.h"

namespace render
{
	// What the system font stack knows about one character in two named font families. Exposed so tests can assert the
	// glyph-fallback contract - a character the primary family does not cover is measured and drawn with the fallback
	// family's face, never the primary's - without reaching into the platform text API themselves.
	struct glyph_fallback_probe
	{
		// False when the query could not run at all (no text engine, or a family is
		// not installed on this machine). Callers must treat the rest as meaningless.
		bool available = false;
		// Glyph index the primary family maps the character to; 0 means "not covered",
		// which is what makes fallback mandatory.
		uint16_t primary_glyph = 0;
		// Glyph index in the fallback family. Non-zero when that family covers it.
		uint16_t fallback_glyph = 0;
		// True when metrics for fallback_glyph read from the fallback face succeeded.
		bool fallback_metrics_ok = false;
		// True when reading metrics for fallback_glyph from the PRIMARY face either
		// fails or returns different metrics -- i.e. the face confusion is real.
		bool primary_metrics_differ = false;
	};

	glyph_fallback_probe probe_glyph_fallback(std::string_view primary_family, std::string_view fallback_family,
	                                          char32_t code_point);

	// What the font-face cache does with repeated requests. Exposed so tests can assert the caching contract without
	// reaching into the renderer: a repeat request must be served from the cache rather than re-running the family
	// lookup and re-logging its failures, and a font-size change must produce a distinct face so glyphs cached for the
	// old size cannot be reused.
	struct font_cache_probe
	{
		// False when no text engine could be created; the rest is then meaningless.
		bool available = false;
		// Entries held after the first request. One request must add exactly one entry.
		int entries_after_first = 0;
		// True when the identical request returned the same face and added no entry.
		bool same_request_is_cached = false;
		// True when the same face at a different size returned a different instance.
		bool size_change_is_distinct = false;
		// True when a different face type at the same size returned a different instance.
		bool face_change_is_distinct = false;
		// True when resetting the fonts emptied the cache, so a settings change cannot
		// leave stale faces behind.
		bool reset_clears_cache = false;
	};

	font_cache_probe probe_font_cache(int base_font_size);

	// Test-only probe of the software draw context's frame contract, driven through a target that counts
	// what the context asks of it, so no window is needed. A frame replayed in bands begins presenting,
	// presents and ends presenting once each, and presents only its damage; its buffer covers the whole
	// client and is kept while the client stays within a step of it, and a drag that grows then shrinks the
	// window reallocates it only for a change worth one; pixels outside the damage stay from the frame
	// before, unless the target says its buffer is fresh, when the whole client is repainted. Whether the
	// rasterizer may be clipped at all is a question about the rasterizer rather than the platform, and is
	// render::probe_software_rasterizer.
	struct software_present_probe
	{
		// A frame that repaints part of the client.
		int presents_begun = 0;                  // times it began presenting
		int presents = 0;                        // times it presented
		int presents_ended = 0;                  // and times it ended presenting
		bool presented_the_damage = false;       // the region of that present was the damage
		bool kept_pixels_outside_damage = false; // pixels outside the damage were the last frame's, inside were drawn

		// The client grows within the step its buffer was rounded up to, shrinks a little, shrinks to
		// half, then grows past what the buffer held. Each count is the buffers the target made for that step.
		int reallocations_growing_within_step = 0;
		int reallocations_shrinking_a_little = 0;
		int reallocations_shrinking_to_half = 0;
		int reallocations_growing_past_buffer = 0;
		int grown_client_pixels = 0;   // the client after the last of them
		int grown_buffer_pixels = 0;   // the buffer then, which covers it
		int grown_writable_pixels = 0; // the pixels of the client the canvas takes writes for

		// A frame that repaints part of the client into a buffer its target reports as fresh.
		bool repainted_client_into_fresh_buffer = false; // the whole client was presented, and drawn
	};

	software_present_probe probe_software_present();
}
