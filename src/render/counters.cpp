// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The software renderer's counters, and every render counter read out: as the rows of a performance table,
// which the log is given a line each when the application ends unless the application reports them itself; as JSON
// for a diagnostics tool; and as a line every few seconds while LIBDESKTOP_PERF_LOG is set.

#include "libdesktop/core/json_writer.h"
#include "libdesktop/render.h"
#include "libdesktop/render/software.h"

#include <cstdlib>

render::software_counters render::software_perf;

namespace
{
	uint64_t load(const std::atomic_uint64_t& v)
	{
		return v.load(std::memory_order_relaxed);
	}

	uint64_t load(const std::atomic_uint32_t& v)
	{
		return v.load(std::memory_order_relaxed);
	}

	void put(core::json::writer& json, const std::string_view name, const uint64_t value)
	{
		json.integer(name, static_cast<int64_t>(value));
	}

	void put_latency(core::json::writer& json, const std::string_view name, const core::latency_counters& counters)
	{
		put(json, std::string(name) + "_over_16ms", load(counters.over_16ms));
		put(json, std::string(name) + "_over_50ms", load(counters.over_50ms));
		put(json, std::string(name) + "_over_100ms", load(counters.over_100ms));
	}

	std::string ms(const uint64_t us, const uint64_t count)
	{
		return std::format("{:.2f}", count ? static_cast<double>(us) / 1000.0 / static_cast<double>(count) : 0.0);
	}

	std::string share(const uint64_t part, const uint64_t whole)
	{
		return std::format("{:.1f}%", whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0);
	}

	std::string latency(const core::latency_counters& counters)
	{
		return std::format(">16.7ms={}; >50ms={}; >100ms={}", load(counters.over_16ms), load(counters.over_50ms),
		                   load(counters.over_100ms));
	}

	double per(const uint64_t n, const uint64_t count)
	{
		return count ? static_cast<double>(n) / static_cast<double>(count) : 0.0;
	}

	// Snapshot of the counters a periodic line reports the change in.
	struct period_sample
	{
		int64_t at_us = 0;
		uint64_t paints = 0;
		uint64_t paint_us = 0;
		uint64_t frames = 0;
		uint64_t render_us = 0;
		uint64_t raster_us = 0;
		uint64_t text_us = 0;
		uint64_t image_us = 0;
		uint64_t layout_us = 0;
		uint64_t present_us = 0;
		uint64_t pixels = 0;
		uint64_t uploads = 0;
		uint64_t upload_us = 0;
		uint64_t gpu_frames = 0;
		uint64_t submit_us = 0;
		uint64_t gpu_present_us = 0;

		static period_sample now()
		{
			const auto& u = render::ui_perf;
			const auto& s = render::software_perf;
			const auto& g = render::gpu_perf;
			return {core::now_us(),    load(u.paints),     load(u.paint_us),  load(s.frames),
			        load(s.render_us), load(s.raster_us),  load(s.text_us),   load(s.image_us),
			        load(s.layout_us), load(s.present_us), load(s.pixels),    load(s.uploads),
			        load(s.upload_us), load(g.frames),     load(g.submit_us), load(g.present_us)};
		}
	};

	bool summary_hooked = false;
	std::atomic_bool report_at_exit = true;

	void log_at_exit()
	{
		if (!report_at_exit.load(std::memory_order_relaxed)) return;
		for (const auto& line : render::counters_summary()) core::log("perf render", line);
	}
}

void render::write_counters(core::json::writer& json)
{
	json.object();
	json.text("renderer", gpu_active() ? "direct3d" : "software");
	json.text("software_kernels", software_kernels());

	{
		const auto& u = ui_perf;
		json.key("ui").object();
		put(json, "paints", load(u.paints));
		put(json, "paint_us", load(u.paint_us));
		put(json, "paint_max_us", load(u.paint_max_us));
		put_latency(json, "paint", u.paint_latency);
		put(json, "scene_build_us", load(u.scene_build_us));
		put(json, "scene_build_max_us", load(u.scene_build_max_us));
		put_latency(json, "scene_build", u.scene_build_latency);
		put(json, "backend_render_us", load(u.backend_render_us));
		put(json, "backend_render_max_us", load(u.backend_render_max_us));
		put_latency(json, "backend_render", u.backend_render_latency);
		put(json, "texture_uploads", load(u.texture_uploads));
		put(json, "frame_prepares", load(u.frame_prepares));
		put(json, "invalidates", load(u.invalidates));
		put(json, "redraws", load(u.redraws));
		put(json, "hidden_skips", load(u.hidden_skips));
		put(json, "idle_drains", load(u.idle_drains));
		put(json, "idle_tasks", load(u.idle_tasks));
		put(json, "idle_us", load(u.idle_us));
		put(json, "idle_max_us", load(u.idle_max_us));
		put(json, "idle_wait_us", load(u.idle_wait_us));
		put(json, "idle_wait_max_us", load(u.idle_wait_max_us));
		put(json, "idle_batch_peak", load(u.idle_batch_peak));
		put(json, "prepares_registered_anim", load(u.prepares_registered_anim));
		put(json, "prepares_display_anim", load(u.prepares_display_anim));
		put(json, "prepares_display_invalid", load(u.prepares_display_invalid));
		put(json, "animations_peak", load(u.animations_peak));
		json.end_object();
	}

	{
		const auto& g = gpu_perf;
		json.key("gpu").object();
		put(json, "frames", load(g.frames));
		put(json, "submit_us", load(g.submit_us));
		put(json, "submit_max_us", load(g.submit_max_us));
		put_latency(json, "submit", g.submit_latency);
		put(json, "present_us", load(g.present_us));
		put(json, "present_max_us", load(g.present_max_us));
		put_latency(json, "present", g.present_latency);
		put(json, "draws", load(g.draws));
		put(json, "merged", load(g.merged));
		put(json, "draws_peak", load(g.draws_peak));
		put(json, "geometry_bytes", load(g.geometry_bytes));
		put(json, "shader_binds", load(g.shader_binds));
		put(json, "view_binds", load(g.view_binds));
		put(json, "sampler_binds", load(g.sampler_binds));
		put(json, "cbuffer_uploads", load(g.cbuffer_uploads));
		put(json, "views_created", load(g.views_created));
		put(json, "targets_created", load(g.targets_created));
		put(json, "textures_created", load(g.textures_created));
		put(json, "textures_reused", load(g.textures_reused));
		put(json, "buffers_created", load(g.buffers_created));
		put(json, "vram_mb", load(g.vram_mb));
		put(json, "vram_peak_mb", load(g.vram_peak_mb));
		json.end_object();
	}

	{
		const auto& s = software_perf;
		json.key("software").object();
		put(json, "frames", load(s.frames));
		put(json, "render_us", load(s.render_us));
		put(json, "render_max_us", load(s.render_max_us));
		put_latency(json, "render", s.render_latency);
		put(json, "raster_us", load(s.raster_us));
		put(json, "text_us", load(s.text_us));
		put(json, "text_draws", load(s.text_draws));
		put(json, "image_us", load(s.image_us));
		put(json, "image_draws", load(s.image_draws));
		put(json, "layout_us", load(s.layout_us));
		put(json, "present_us", load(s.present_us));
		put(json, "upload_us", load(s.upload_us));
		put(json, "uploads", load(s.uploads));
		put(json, "upload_pixels", load(s.upload_pixels));
		put(json, "pixels", load(s.pixels));
		put(json, "bands", load(s.bands));
		put(json, "commands", load(s.commands));
		put(json, "commands_replayed", load(s.commands_replayed));
		put(json, "threads_peak", load(s.threads_peak));
		put(json, "glyph_hits", load(s.glyph_hits));
		put(json, "glyph_misses", load(s.glyph_misses));
		put(json, "layout_hits", load(s.layout_hits));
		put(json, "layout_misses", load(s.layout_misses));
		json.end_object();
	}

	json.end_object();
}

std::vector<render::counter_row> render::counter_rows()
{
	const auto& u = ui_perf;
	const auto& g = gpu_perf;
	const auto& s = software_perf;
	const auto drains = load(u.idle_drains);
	const auto paints = load(u.paints);
	const auto gpu_frames = load(g.frames);
	const auto frames = load(s.frames);
	std::vector<counter_row> rows;
	if (drains == 0 && paints == 0 && gpu_frames == 0 && frames == 0) return rows;

	rows.push_back({.area = "UI",
	                .operation = "Idle drain",
	                .runs = drains,
	                .total_us = load(u.idle_us),
	                .max_us = load(u.idle_max_us),
	                .detail = std::format("tasks={}; peak-batch={}", load(u.idle_tasks), load(u.idle_batch_peak))});
	rows.push_back({.area = "UI queue",
	                .operation = "Ready-to-start wait",
	                .runs = load(u.idle_tasks),
	                .total_us = load(u.idle_wait_us),
	                .max_us = load(u.idle_wait_max_us)});

	if (paints != 0)
	{
		const auto paint_us = load(u.paint_us);
		const auto scene_build_us = load(u.scene_build_us);
		rows.push_back({.area = "Rendering",
		                .operation = "Paint",
		                .runs = paints,
		                .total_us = paint_us,
		                .max_us = load(u.paint_max_us),
		                .detail = latency(u.paint_latency)});
		rows.push_back({.area = "Rendering",
		                .operation = "Scene build",
		                .runs = paints,
		                .total_us = scene_build_us,
		                .max_us = load(u.scene_build_max_us),
		                .detail = std::format("{}; {}% of paint", latency(u.scene_build_latency),
		                                      paint_us ? scene_build_us * 100 / paint_us : 0)});
		rows.push_back({.area = "Rendering",
		                .operation = "Backend render",
		                .runs = paints,
		                .total_us = load(u.backend_render_us),
		                .max_us = load(u.backend_render_max_us),
		                .detail = latency(u.backend_render_latency)});
	}

	const auto prepares = load(u.frame_prepares);
	rows.push_back(
		{.area = "UI",
	     .operation = "Frame requests",
	     .runs = prepares,
	     .detail = std::format("invalidates={}; redraws={}; hidden-skips={}; paints/prepare={:.1f}; texture-uploads={}",
	                           load(u.invalidates), load(u.redraws), load(u.hidden_skips), per(paints, prepares),
	                           load(u.texture_uploads))});
	rows.push_back({.area = "UI",
	                .operation = "Animation prepares",
	                .runs = load(u.prepares_registered_anim),
	                .detail = std::format("display={}; display-invalid={}; live peak={}", load(u.prepares_display_anim),
	                                      load(u.prepares_display_invalid), load(u.animations_peak))});

	if (gpu_frames != 0)
	{
		const auto draws = load(g.draws);
		const auto geometry = load(g.geometry_bytes);
		rows.push_back({.area = "GPU",
		                .operation = "Submit",
		                .runs = gpu_frames,
		                .total_us = load(g.submit_us),
		                .max_us = load(g.submit_max_us),
		                .detail = latency(g.submit_latency)});
		rows.push_back({.area = "GPU",
		                .operation = "Present",
		                .runs = gpu_frames,
		                .total_us = load(g.present_us),
		                .max_us = load(g.present_max_us),
		                .detail = latency(g.present_latency)});
		// A frame's share rather than the session's: the totals grow with how long the application stayed open, and
		// what a frame costs is what a change to the batching has to move.
		rows.push_back({.area = "GPU",
		                .operation = "Draw batching",
		                .runs = gpu_frames,
		                .detail = std::format("draws={} ({:.1f}/frame); peak={}; merged={}; geometry={} ({}/frame)",
		                                      draws, per(draws, gpu_frames), load(g.draws_peak), load(g.merged),
		                                      geometry, geometry / gpu_frames)});
		rows.push_back({.area = "GPU",
		                .operation = "State changes",
		                .runs = gpu_frames,
		                .detail = std::format("shader={}; view={}; sampler={}; cbuffer={}", load(g.shader_binds),
		                                      load(g.view_binds), load(g.sampler_binds), load(g.cbuffer_uploads))});
		rows.push_back(
			{.area = "GPU",
		     .operation = "Resources created",
		     .detail = std::format("views={}; targets={}; textures={}; reused={}; buffers={}; vram={}MB; peak={}MB",
		                           load(g.views_created), load(g.targets_created), load(g.textures_created),
		                           load(g.textures_reused), load(g.buffers_created), load(g.vram_mb),
		                           load(g.vram_peak_mb))});
	}

	if (frames != 0)
	{
		const auto pixels = load(s.pixels);
		const auto uploaded = load(s.upload_pixels);
		const auto glyph_hits = load(s.glyph_hits);
		const auto glyphs = glyph_hits + load(s.glyph_misses);
		const auto layout_hits = load(s.layout_hits);
		const auto layouts = layout_hits + load(s.layout_misses);

		rows.push_back({.area = "Software",
		                .operation = "Frame",
		                .runs = frames,
		                .total_us = load(s.render_us),
		                .max_us = load(s.render_max_us),
		                .detail = std::format("kernels={}; {}; pixels={} ({:.2f} Mpx/frame)", software_kernels(),
		                                      latency(s.render_latency), pixels, per(pixels, frames) / 1e6)});
		// Where a frame's time went, a frame at a time. Text and images are their draws' time summed over the threads
		// the bands were shared between, so they can come to more than the raster that held them.
		rows.push_back({.area = "Software",
		                .operation = "Raster",
		                .runs = frames,
		                .total_us = load(s.raster_us),
		                .detail = std::format("bands={} ({:.1f}/frame); threads-peak={}", load(s.bands),
		                                      per(load(s.bands), frames), load(s.threads_peak))});
		rows.push_back({.area = "Software",
		                .operation = "Text",
		                .runs = frames,
		                .total_us = load(s.text_us),
		                .detail = std::format("draws={}", load(s.text_draws))});
		rows.push_back({.area = "Software",
		                .operation = "Images",
		                .runs = frames,
		                .total_us = load(s.image_us),
		                .detail = std::format("draws={}", load(s.image_draws))});
		rows.push_back({.area = "Software", .operation = "Present", .runs = frames, .total_us = load(s.present_us)});
		rows.push_back({.area = "Software", .operation = "Text layout", .runs = frames, .total_us = load(s.layout_us)});
		rows.push_back(
			{.area = "Software",
		     .operation = "Upload",
		     .runs = load(s.uploads),
		     .total_us = load(s.upload_us),
		     .detail = std::format("pixels={} ({:.2f} Mpx)", uploaded, static_cast<double>(uploaded) / 1e6)});
		rows.push_back(
			{.area = "Software",
		     .operation = "Text caches",
		     .detail = std::format("glyphs={} of {} hit ({}); layouts={} of {} hit ({})", glyph_hits, glyphs,
		                           share(glyph_hits, glyphs), layout_hits, layouts, share(layout_hits, layouts))});
	}

	return rows;
}

std::vector<std::string> render::counters_summary()
{
	std::vector<std::string> lines;

	for (const auto& row : counter_rows())
	{
		std::string numbers;
		const auto add = [&numbers](const std::string& part)
		{
			numbers += numbers.empty() ? part : ", " + part;
		};

		if (row.runs) add(std::format("{} runs", *row.runs));
		if (row.total_us) add(std::format("{} ms", ms(*row.total_us, 1)));
		if (row.total_us && row.runs) add(std::format("{} ms avg", ms(*row.total_us, *row.runs)));
		if (row.max_us) add(std::format("{} ms max", ms(*row.max_us, 1)));

		const auto separator = numbers.empty() || row.detail.empty() ? "" : "; ";
		lines.push_back(std::format("{} {}: {}{}{}", row.area, row.operation, numbers, separator, row.detail));
	}

	return lines;
}

void render::report_counters_at_exit(const bool report)
{
	report_at_exit.store(report, std::memory_order_relaxed);
}

void render::test_log_counters_at_exit()
{
	log_at_exit();
}

namespace render::detail
{
	// Once a process draws, what drawing cost goes to the log as it ends: a shutdown hook, which the platform runs
	// while the log is still open.
	void hook_perf_summary()
	{
		if (summary_hooked) return;
		summary_hooked = true;

		platform::add_shutdown_hook([]
		{
			summary_hooked = false;
			log_at_exit();
		});
	}

	// Called by a window device after each paint: with LIBDESKTOP_PERF_LOG set - to 1 for every five seconds, or to
	// a number of seconds - a line of what the last period's frames cost.
	void perf_tick()
	{
		static const int64_t interval_us = []
		{
			const auto setting = platform::environment_variable("LIBDESKTOP_PERF_LOG");
			if (!setting || setting->empty()) return int64_t{0};
			const auto seconds = std::atof(setting->c_str());
			if (!(seconds > 0.0)) return int64_t{0};
			return static_cast<int64_t>((seconds > 1.0 ? seconds : 5.0) * 1e6);
		}();

		if (interval_us <= 0) return;

		static auto last = period_sample::now();
		const auto now = period_sample::now();
		if (now.at_us - last.at_us < interval_us) return;

		const auto seconds = static_cast<double>(now.at_us - last.at_us) / 1e6;
		const auto paints = now.paints - last.paints;
		const auto frames = now.frames - last.frames;
		auto line = std::format("{:.1f} s: {} paints ({:.1f}/s), {} ms avg", seconds, paints,
		                        static_cast<double>(paints) / seconds, ms(now.paint_us - last.paint_us, paints));

		if (frames)
		{
			line += std::format("; software {} frames, {} ms avg - raster {} (text {}, images {}), present {}, "
			                    "layout {}; {:.2f} Mpx a frame; {} uploads, {} ms avg",
			                    frames, ms(now.render_us - last.render_us, frames),
			                    ms(now.raster_us - last.raster_us, frames), ms(now.text_us - last.text_us, frames),
			                    ms(now.image_us - last.image_us, frames), ms(now.present_us - last.present_us, frames),
			                    ms(now.layout_us - last.layout_us, frames),
			                    static_cast<double>(now.pixels - last.pixels) / 1e6 / static_cast<double>(frames),
			                    now.uploads - last.uploads,
			                    ms(now.upload_us - last.upload_us, now.uploads - last.uploads));
		}

		if (const auto gpu_frames = now.gpu_frames - last.gpu_frames)
		{
			line += std::format("; direct3d {} frames, submit {} ms, present {} ms avg", gpu_frames,
			                    ms(now.submit_us - last.submit_us, gpu_frames),
			                    ms(now.gpu_present_us - last.gpu_present_us, gpu_frames));
		}

		core::log("render", line);
		last = now;
	}
}
