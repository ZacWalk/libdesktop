// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Rendering and UI performance counters.

#pragma once

#include "libdesktop/platform.h"

#include <optional>

namespace core::json
{
	class writer;
}

namespace render
{
	// GPU identity and memory budgets are renderer state, published by the active backend.
	extern std::string gpu_desc;
	extern std::string gpu_id;
	extern std::string d3d_info;
	extern int max_texture_dimension;
	extern int64_t max_texture_bytes;
	extern int64_t max_decode_bytes;

	// Written by whichever thread is inside the draw backend and read by diagnostics.
	extern std::atomic<const char*> rendering_func;

	class scope_rendering_func final : public core::no_copy
	{
		const char* _prev = "";

	public:
		scope_rendering_func(const char* f) : _prev(rendering_func.load(std::memory_order_relaxed))
		{
			rendering_func.store(f, std::memory_order_relaxed);
		}

		~scope_rendering_func() override { rendering_func.store(_prev, std::memory_order_relaxed); }
	};

	// What painting and Direct3D cost this session: bumped by the window layer and the renderers, and read out as the
	// rows of a performance table (counter_rows), which the log is given a line each as the application ends
	// (counters_summary) unless the application reports them itself; as a line every few seconds while
	// LIBDESKTOP_PERF_LOG is set; and as JSON for an application's own diagnostics (write_counters).

	// UI-thread cost. Everything here competes with input handling, so the maxima matter more than
	// the totals: one long drain or paint is a visible stutter.
	struct ui_counters
	{
		std::atomic_uint64_t idle_drains = 0;
		std::atomic_uint64_t idle_tasks = 0;
		std::atomic_uint64_t idle_us = 0;
		std::atomic_uint32_t idle_max_us = 0;
		std::atomic_uint64_t idle_wait_us = 0;
		std::atomic_uint32_t idle_wait_max_us = 0;
		std::atomic_uint32_t idle_batch_peak = 0;
		std::atomic_uint64_t paints = 0;
		std::atomic_uint64_t paint_us = 0;
		std::atomic_uint32_t paint_max_us = 0;
		core::latency_counters paint_latency;
		// on_render only: walking the view tree and issuing draw calls, with no GPU work in it. Paint
		// time is this plus submit plus present, so measuring it directly says which of the three to
		// attack rather than leaving it to subtraction.
		std::atomic_uint64_t scene_build_us = 0;
		std::atomic_uint32_t scene_build_max_us = 0;
		core::latency_counters scene_build_latency;
		// The backend half of a paint. D3D submits here; software rendering rasterises and presents
		// here, so this is the backend-parity timing that paint minus scene-build could only imply.
		std::atomic_uint64_t backend_render_us = 0;
		std::atomic_uint32_t backend_render_max_us = 0;
		core::latency_counters backend_render_latency;
		std::atomic_uint64_t texture_uploads = 0;
		// What asked for a frame. prepares is the display-frequency timer, invalidates is anything
		// that dirtied a window and so will rebuild the scene, and redraws is the re-present path that
		// replays the last scene instead. Paints far above prepares means frames are being driven by
		// something other than the pacing.
		std::atomic_uint64_t frame_prepares = 0;
		std::atomic_uint64_t invalidates = 0;
		std::atomic_uint64_t redraws = 0;
		// Paints and redraws skipped because the window could not be seen: minimised, or behind the
		// secure desktop. Playing video while minimised should raise this, not paints.
		std::atomic_uint64_t hidden_skips = 0;
		// Which source kept asking for the next frame. An idle app should leave all three at zero;
		// anything else is an animation that never settles.
		std::atomic_uint64_t prepares_registered_anim = 0;
		std::atomic_uint64_t prepares_display_anim = 0;
		std::atomic_uint64_t prepares_display_invalid = 0;
		std::atomic_uint32_t animations_peak = 0;
	};

	// Direct3D frame cost, all bumped from the UI thread by the hardware backend. A user's log is
	// the only place this is ever observable - a profiler cannot be attached to their machine - so
	// it records what a frame cost, how well it batched, and what it had to build to draw it.
	struct gpu_counters
	{
		std::atomic_uint64_t frames = 0; // draw_scene calls; a redraw replays a scene without a paint
		std::atomic_uint64_t submit_us = 0;
		std::atomic_uint32_t submit_max_us = 0;
		core::latency_counters submit_latency;
		std::atomic_uint64_t present_us = 0;
		std::atomic_uint32_t present_max_us = 0;
		core::latency_counters present_latency;

		// draws vs merged is the batching ratio: every merge is a draw call and a state block that
		// building the scene managed to avoid.
		std::atomic_uint64_t draws = 0;
		std::atomic_uint64_t merged = 0;
		std::atomic_uint32_t draws_peak = 0;
		std::atomic_uint64_t geometry_bytes = 0;

		std::atomic_uint64_t shader_binds = 0;
		std::atomic_uint64_t view_binds = 0;
		std::atomic_uint64_t sampler_binds = 0;
		std::atomic_uint64_t cbuffer_uploads = 0;

		// Driver object creation. These should flatten out early in a session; totals that keep pace
		// with the frame count are the signature of something being rebuilt every frame.
		std::atomic_uint64_t views_created = 0;
		std::atomic_uint64_t targets_created = 0;
		std::atomic_uint64_t textures_created = 0;
		// Textures overwritten from the pool instead of created, with their views. Scrolling a listing
		// should raise this far more than textures_created.
		std::atomic_uint64_t textures_reused = 0;
		std::atomic_uint64_t buffers_created = 0;

		// Gauge, sampled periodically: what the adapter reports this process is using locally.
		std::atomic_uint32_t vram_mb = 0;
		std::atomic_uint32_t vram_peak_mb = 0;
	};

	inline void set_gauge(std::atomic_uint32_t& gauge, const uint32_t value)
	{
		gauge.store(value, std::memory_order_relaxed);
	}

	// What the software renderer cost this session, bumped by every software draw context - a window's on the UI
	// thread, a surface context's on a worker - and read by diagnostics. Times are microseconds. raster is the whole
	// replay of the scene into the buffer, every band of it; text and images are the parts of it spent in the text
	// engine and in texture draws, so what raster has beyond them is fills, shapes and strokes.
	struct software_counters
	{
		std::atomic_uint64_t frames = 0; // renders that drew a region
		std::atomic_uint64_t render_us = 0;
		std::atomic_uint32_t render_max_us = 0;
		core::latency_counters render_latency;
		// Replaying the bands, as the frame waits for them; text and images are the time their draws took, summed over
		// the threads the bands were shared between.
		std::atomic_uint64_t raster_us = 0;
		std::atomic_uint64_t text_us = 0;
		std::atomic_uint64_t text_draws = 0;
		std::atomic_uint64_t image_us = 0;
		std::atomic_uint64_t image_draws = 0;
		// Laying text out as it is recorded, before the frame renders: shaping, and rasterising glyphs not yet cached.
		std::atomic_uint64_t layout_us = 0;
		// Handing the region to the target: GDI's BitBlt, SDL's window surface update.
		std::atomic_uint64_t present_us = 0;
		// Texture updates: copies, and YUV frames converted to BGRA.
		std::atomic_uint64_t upload_us = 0;
		std::atomic_uint64_t uploads = 0;
		std::atomic_uint64_t upload_pixels = 0;
		// Pixels repainted, the frames' regions together, and the bands they were replayed in.
		std::atomic_uint64_t pixels = 0;
		std::atomic_uint64_t bands = 0;
		// Commands recorded, and run: a command runs once for each band it reaches.
		std::atomic_uint64_t commands = 0;
		std::atomic_uint64_t commands_replayed = 0;
		// Gauge: the most threads one frame's bands were replayed on.
		std::atomic_uint32_t threads_peak = 0;
		// The text engines' caches: a glyph's raster, and a string's layout.
		std::atomic_uint64_t glyph_hits = 0;
		std::atomic_uint64_t glyph_misses = 0;
		std::atomic_uint64_t layout_hits = 0;
		std::atomic_uint64_t layout_misses = 0;
	};

	extern ui_counters ui_perf;
	extern gpu_counters gpu_perf;
	extern software_counters software_perf;

	// Every render counter - ui_perf, gpu_perf and software_perf, with the renderer and the software kernels in use -
	// as one JSON object, written where a diagnostics tool is building its answer (core/json_writer.h).
	void write_counters(core::json::writer& json);

	// A row of a performance table: what was done, how many times, and how long the runs took in all and at the
	// longest, in microseconds. Each is there only where it was counted - a row of events has runs and no times, one
	// of gauges neither - and detail says what the columns do not hold, as "name=value" pairs separated by "; ".
	struct counter_row
	{
		std::string area;
		std::string operation;
		std::optional<uint64_t> runs;
		std::optional<uint64_t> total_us;
		std::optional<uint64_t> max_us;
		std::string detail;
	};

	// What rendering cost this session as the rows of a performance table: the UI thread's idle drains and the tasks'
	// wait for them; painting - the whole, the scene build and the backend's half - the frames asked for and what
	// asked for them; Direct3D's submits, presents, batching, state changes and the resources it made; and the
	// software renderer's frames, where their time went, its uploads and its text caches. The rows of a renderer that
	// drew nothing are left out, and there are none when the UI ran no tasks and nothing was drawn.
	std::vector<counter_row> counter_rows();

	// counter_rows as lines, one a row, as the log is given them when the application ends; empty when there are no
	// rows.
	std::vector<std::string> counters_summary();

	// Whether counters_summary goes to the log, under `perf render`, as an application that has drawn ends. On unless
	// the application turns it off, as one that writes counter_rows into a report of its own does, so that the log
	// says each fact once.
	void report_counters_at_exit(bool report);

	// Test seam: logs what the application's end logs of what rendering cost.
	void test_log_counters_at_exit();
}
