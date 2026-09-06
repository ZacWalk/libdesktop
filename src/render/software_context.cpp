// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The CPU draw context. Records the scene, then replays it into one system-memory BGRA buffer as
// large as the window, a cache-sized band of rows at a time within the damage, and presents that region once
// when every band is drawn, so a frame appears whole. The buffer keeps its pixels from one frame to the next,
// and a partial repaint writes only its damage. Where the buffer comes from and where a finished frame goes is
// the render::software_present_target seam, and text is the render::software_text_engine seam, both in
// software.h; everything here is portable. Used as the fallback when hardware acceleration is unavailable, for
// dialogs and bubble popups, and for every window on Linux.

#include "libdesktop/render.h"
#include "libdesktop/render/software.h"
#include "polygon.h"
#include "raster.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

//////////////////////////////////////////////////////////////////////////////////////////////
// YUV -> BGRA conversion. NV12/P010 surfaces (produced by the JPEG and video decoders for the
// GPU YUV path) are not directly presentable by the CPU canvas, which expects BGRA. Convert
// them once at texture-update time so the rest of the software draw path is unchanged. The
// affine matrix comes from core::compute_yuv_matrix() so both renderers agree.
//////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// Nanoseconds on a monotonic clock: draws take a few microseconds each, which whole microseconds would round away.
	int64_t now_ns()
	{
		return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
		    .count();
	}

	// The threads to replay a frame on, the rendering one included: half the processor's, up to eight - bands are
	// memory-bound, and the rest of the machine has work of its own - or LIBDESKTOP_RENDER_THREADS.
	std::atomic_int forced_threads = 0;

	int render_threads()
	{
		if (const auto forced = forced_threads.load(std::memory_order_relaxed); forced > 0) return forced;

		static const int threads = []
		{
			if (const auto setting = platform::environment_variable("LIBDESKTOP_RENDER_THREADS"))
			{
				const auto asked = std::atoi(setting->c_str());
				if (asked > 0) return std::min(asked, 64);
			}

			return static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 2u, 1u, 8u));
		}();

		return threads;
	}

	// Below this many pixels, work is done on the thread that asks: waking the others costs more than it saves.
	constexpr int64_t shared_pixels = 512 * 512;

	// Runs rows(first, last) over ranges that together cover [0, count) once each: on the shared worker pool where
	// there are pixels enough to repay waking helpers, else on this thread.
	template <typename Rows> void share_rows(const int count, const int64_t pixels, Rows&& rows)
	{
		const auto threads = pixels >= shared_pixels ? render_threads() : 1;

		if (threads > 1)
		{
			const auto chunk = std::max(16, count / (threads * 4));
			const auto chunks = (count + chunk - 1) / chunk;
			if (chunks > 1)
			{
				platform::parallel_for(static_cast<size_t>(chunks), [&](const size_t i)
				{
					const auto first = static_cast<int>(i) * chunk;
					rows(first, std::min(count, first + chunk));
				}, static_cast<size_t>(threads));
				return;
			}
		}

		rows(0, count);
	}

	// Convert an NV12 or P010 4:2:0 surface to a top-down BGRA surface (straight alpha, opaque).
	// The chroma plane follows the full-resolution luma plane at half height, with 2x1-packed
	// interleaved U,V samples shared across each 2x2 luma block (nearest-neighbour chroma upsample).
	void convert_yuv_to_bgra(const core::surface& src, core::surface& dst) noexcept
	{
		const auto dims = src.dimensions();
		const int w = dims.cx;
		const int h = dims.cy;
		const auto stride = src.stride();
		const auto mat = core::compute_yuv_matrix(src.color_space());
		const bool p010 = src.format() == core::pixel_format::p010;
		// P010 keeps its 10 significant bits at the top of each 16 bit word, so full scale is
		// 1023 << 6 = 65472, not 65535. Normalising by 65535 leaves every sample 0.096% low.
		const float norm = p010 ? (1.0f / 65472.0f) : (1.0f / 255.0f);
		const auto& kernels = render::raster::best();

		const auto* const y_base = src.pixels();
		const auto* const c_base = y_base + stride * h; // chroma plane follows luma

		share_rows(h, static_cast<int64_t>(w) * h, [&](const int first, const int last)
		{
			for (int y = first; y < last; ++y)
			{
				auto* const out = std::bit_cast<uint32_t*>(dst.pixels_line(y));
				const auto* const c_row = c_base + (y >> 1) * stride;
				const auto* const y_row = y_base + y * stride;

				if (p010)
				{
					kernels.p010_row(out, std::bit_cast<const uint16_t*>(y_row), std::bit_cast<const uint16_t*>(c_row),
					                 w, mat.m, norm);
				}
				else
				{
					kernels.nv12_row(out, y_row, c_row, w, mat.m, norm);
				}
			}
		});
	}

	// Times a texture update into the upload counters.
	class upload_timer final
	{
		const int64_t _start = now_ns();
		int64_t _pixels = 0;

	public:
		explicit upload_timer(const core::sizei dimensions) :
			_pixels(static_cast<int64_t>(dimensions.cx) * dimensions.cy)
		{
		}

		~upload_timer()
		{
			core::bump(render::software_perf.uploads);
			core::bump(render::software_perf.upload_pixels, static_cast<uint64_t>(std::max<int64_t>(0, _pixels)));
			core::bump(render::software_perf.upload_us, static_cast<uint64_t>((now_ns() - _start) / 1000));
		}

		upload_timer(const upload_timer&) = delete;
		upload_timer& operator=(const upload_timer&) = delete;
	};
}

namespace
{
	//////////////////////////////////////////////////////////////////////////////////////////////
	// software_texture - a system-memory surface used as a drawable image source.
	//////////////////////////////////////////////////////////////////////////////////////////////

	class software_texture final : public render::texture
	{
	public:
		core::surface_ptr _surface = std::make_shared<core::surface>();
		// Retained NV12/P010 source: drawn 1:1 directly into each band's output rows without an intermediate
		// full-frame BGRA copy, and lazily converted into _surface only for scaled, translucent or rotated draws.
		core::const_surface_ptr _yuv;
		bool _yuv_converted = false;
		// A wide source as it was given, for the graded draw; _surface holds it at a byte a channel.
		core::const_surface_ptr _wide;
		std::unique_ptr<render::surface_scaler> _scaler;

		// Cache of the source scaled to a display size via FFmpeg's SIMD swscale, so full-screen video
		// is scaled once per frame with optimised code instead of a scalar per-pixel bilinear resample.
		std::unique_ptr<render::surface_scaler> _display_scaler;
		core::surface_ptr _display_surface;
		core::sizei _display_dims;
		bool _display_valid = false;
		bool _display_high_quality = false;

		software_texture() noexcept : render::texture(render::resource_backend::software) {}

		~software_texture() override { _scaler.reset(); }

		bool is_valid() const override { return core::is_valid(_yuv) || core::is_valid(_surface); }

		// Lazily convert retained NV12/P010 to BGRA when a draw cannot take the direct band conversion path.
		// Caller must hold _texture_mutex.
		bool ensure_bgra_locked()
		{
			if (!_yuv || _yuv_converted) return core::is_valid(_surface);
			if (update_yuv(*_yuv) == render::texture_update_result::failed) return false;
			_yuv_converted = true;
			return core::is_valid(_surface);
		}

		// Convert an NV12/P010 (YUV 4:2:0) source into the stored BGRA surface. The CPU canvas can only
		// present BGRA, so YUV frames/images that would be colour-converted on the GPU are converted here.
		// render::yuv_textures_enabled is false while this backend is active, so an image decoder never asks
		// for planes; what still arrives is a video frame, or a surface decoded before the device was lost.
		render::texture_update_result update_yuv(const core::surface& src)
		{
			const upload_timer timer(src.dimensions());
			_display_valid = false; // source changed - drop the display-scaled cache
			if (!_scaler && render::make_surface_scaler) _scaler = render::make_surface_scaler();

			const auto dimensions = src.dimensions();
			const auto result = (_surface->empty() || _surface->dimensions() != dimensions)
			                        ? render::texture_update_result::tex_created
			                        : render::texture_update_result::tex_updated;

			if (!_scaler || !_scaler->convert_yuv_surface(src, _surface))
			{
				// alloc returns null rather than throwing when the buffer cannot be reserved, and the
				// conversion below writes straight into it.
				if (!_surface->alloc(dimensions, core::pixel_format::bgrx8, src.orientation(), src.time()))
				{
					return render::texture_update_result::failed;
				}

				_surface->color_space(src.color_space());
				convert_yuv_to_bgra(src, *_surface);
			}

			_dimensions = dimensions;
			_format = core::pixel_format::bgrx8;
			_orientation = src.orientation();
			return result;
		}

		render::texture_update_result update(const core::sizei dimensions, const core::pixel_format format,
		                                     const core::orientation orientation, const uint8_t* pixels,
		                                     const size_t stride, const size_t buffer_size) override
		{
			const auto addressable = format == core::pixel_format::bgrx8 || format == core::pixel_format::bgra8 ||
			                         format == core::pixel_format::rgbx16 || format == core::pixel_format::rgba16;
			if (dimensions.cx < 1 || dimensions.cy < 1 || !pixels || stride == 0 || !addressable)
			{
				return render::texture_update_result::failed;
			}

			const auto pixel_bytes = static_cast<size_t>(core::surface::calc_bytes_per_pixel(format));
			const auto width_z = static_cast<size_t>(dimensions.cx);
			const auto height_z = static_cast<size_t>(dimensions.cy);
			if (pixel_bytes == 0 || width_z > std::numeric_limits<size_t>::max() / pixel_bytes)
			{
				return render::texture_update_result::failed;
			}

			const auto row_bytes = width_z * pixel_bytes;
			if (stride < row_bytes) return render::texture_update_result::failed;

			if (buffer_size != 0)
			{
				if (height_z - 1_z > (std::numeric_limits<size_t>::max() - row_bytes) / stride)
				{
					return render::texture_update_result::failed;
				}
				const auto required = (height_z - 1_z) * stride + row_bytes;
				if (buffer_size < required) return render::texture_update_result::failed;
			}

			if (core::is_wide(format))
			{
				auto wide = std::make_shared<core::surface>();
				if (!wide->alloc(dimensions, format, orientation)) return render::texture_update_result::failed;

				const auto copy_bytes = std::min(wide->stride(), row_bytes);

				for (size_t y = 0; y < height_z; ++y)
				{
					memcpy(wide->pixels_line(static_cast<int>(y)), pixels + y * stride, copy_bytes);
				}

				return update(core::const_surface_ptr(std::move(wide)));
			}

			const upload_timer timer(dimensions);
			const auto was_empty = !is_valid();
			_yuv.reset();
			_yuv_converted = false;
			_wide.reset();
			_display_valid = false; // source changed - drop the display-scaled cache

			const auto result = (was_empty || _dimensions != dimensions) ? render::texture_update_result::tex_created
			                                                             : render::texture_update_result::tex_updated;

			// alloc returns null rather than throwing when the buffer cannot be reserved, and the
			// copy below writes straight into it.
			if (!_surface->alloc(dimensions, format, orientation))
			{
				return render::texture_update_result::failed;
			}

			const auto copy_bytes = std::min(_surface->stride(), row_bytes);

			share_rows(dimensions.cy, static_cast<int64_t>(dimensions.cx) * dimensions.cy,
			           [&](const int first, const int last)
			{
				for (auto y = first; y < last; ++y)
				{
					memcpy(_surface->pixels_line(y), pixels + static_cast<size_t>(y) * stride, copy_bytes);
				}
			});

			_dimensions = dimensions;
			_format = format;
			_orientation = orientation;
			return result;
		}

		render::texture_update_result update(const render::video_frame_ptr& frame) override
		{
			_wide.reset();

			// Converted on the decode thread - to BGRA, since this backend samples no YUV - so presenting
			// it is a copy and nothing more.
			if (const auto prepared = frame->prepared_surface())
			{
				return update(prepared);
			}

			const auto was_empty = !is_valid();
			_yuv.reset();
			_yuv_converted = false;

			if (!_scaler && render::make_surface_scaler) _scaler = render::make_surface_scaler();

			// A hardware picture is downloaded and converted below on the UI thread, which would repeat
			// for every frame of the clip. The decode thread does it instead once asked, for the rest of
			// the run - this backend never samples the decoder's surfaces.
			if (frame->picture().texture) frame->request_cpu_frames();

			_display_valid = false; // new frame - drop the display-scaled cache

			// The first frame must report tex_created like the two overloads above: tex_updated maps to a
			// redraw, which replays the scene recorded before this texture existed, so the video would never
			// be drawn at all.
			if (_scaler)
			{
				const upload_timer timer({frame->picture().width, frame->picture().height});
				if (!_scaler->scale_surface(*frame, _surface)) return render::texture_update_result::failed;

				const auto created = was_empty || _dimensions != _surface->dimensions();
				_dimensions = _surface->dimensions();
				_format = _surface->format();
				_orientation = _surface->orientation();
				return created ? render::texture_update_result::tex_created
				               : render::texture_update_result::tex_updated;
			}

			return render::texture_update_result::failed;
		}

		render::texture_update_result update(const core::const_surface_ptr& s) override
		{
			core::assert_true(platform::is_ui_thread());

			if (core::is_valid(s))
			{
				const auto fmt = s->format();

				if (fmt == core::pixel_format::nv12 || fmt == core::pixel_format::p010)
				{
					const upload_timer timer(s->dimensions());
					const auto was_empty = !is_valid();
					const auto dims = s->dimensions();
					const auto result = (was_empty || _dimensions != dims) ? render::texture_update_result::tex_created
					                                                       : render::texture_update_result::tex_updated;
					_wide.reset();
					_display_valid = false;
					_yuv = s;
					_yuv_converted = false;
					_dimensions = dims;
					_format = core::pixel_format::bgrx8;
					_orientation = s->orientation();
					return result;
				}

				if (core::is_wide(fmt))
				{
					// Every draw reads the byte-a-channel copy but a graded one, which samples the sixteen bits
					// so an edit's curve works at the picture's own precision.
					const auto narrow = core::to_8_bit(s);
					if (!narrow) return render::texture_update_result::failed;

					const auto result = update(narrow->dimensions(), narrow->format(), narrow->orientation(),
					                           narrow->pixels(), narrow->stride(), narrow->size());
					if (result != render::texture_update_result::failed) _wide = s;
					return result;
				}

				return update(s->dimensions(), s->format(), s->orientation(), s->pixels(), s->stride(), s->size());
			}

			return render::texture_update_result::failed;
		}

		// Return the source surface scaled to dst (BGRA), cached until the source frame changes. Falls
		// back to the unscaled source if the format is unsupported by swscale.
		const core::surface_ptr& display_scaled(const core::sizei dst, const bool high_quality)
		{
			if (_surface->dimensions() == dst) return _surface;

			if (_display_valid && _display_dims == dst && _display_high_quality == high_quality)
				return _display_surface;

			if (!_display_scaler && render::make_surface_scaler) _display_scaler = render::make_surface_scaler();

			if (_display_scaler && _display_scaler->scale_surface(_surface, _display_surface, dst, high_quality) &&
			    core::is_valid(_display_surface))
			{
				_display_dims = dst;
				_display_high_quality = high_quality;
				_display_valid = true;
				return _display_surface;
			}

			_display_valid = false;
			return _surface;
		}
	};

	using software_texture_ptr = std::shared_ptr<software_texture>;

	// Detect an axis-aligned, upright (non-rotated, non-flipped) quad and return it as a rect, so the
	// common non-rotated texture draw can take the faster rect / swscale path instead of blit_quad.
	static bool quad_upright_rect(const core::quadd& q, core::recti& out)
	{
		const auto p0 = q[0];
		const auto p1 = q[1];
		const auto p2 = q[2];
		const auto p3 = q[3];

		constexpr double eps = 0.01;
		const auto eq = [](const double a, const double b)
		{
			return std::abs(a - b) < eps;
		};

		if (eq(p0.Y, p1.Y) && eq(p2.Y, p3.Y) && eq(p0.X, p3.X) && eq(p1.X, p2.X) && p1.X - p0.X > eps &&
		    p3.Y - p0.Y > eps)
		{
			out = core::recti(core::round(p0.X), core::round(p0.Y), core::round(p1.X), core::round(p2.Y));
			return true;
		}

		return false;
	}

	//////////////////////////////////////////////////////////////////////////////////////////////
	// software_polygon - a polygon as the CPU rasterizer draws it.
	//////////////////////////////////////////////////////////////////////////////////////////////

	// Its outline and its border's pieces, worked out once when it is recorded or updated rather than
	// each time it is replayed.
	class software_polygon
	{
	public:
		std::vector<core::pointd> outline;
		std::vector<core::pointd> border;
		render::paint fill;
		core::color border_color;
		core::recti bounds;
		bool smooth = true;

		// False when it draws nothing.
		bool prepare(const std::span<const core::pointd> points, const render::polygon_style& style)
		{
			border.clear();
			if (!render::polygon::clean_outline(points, outline)) return false;

			fill = style.fill;
			border_color = style.border;
			smooth = style.smooth;
			bounds = render::polygon::bounds(outline, style);
			if (style.has_border())
				render::polygon::border_pieces(render::polygon::corners(outline), style.border_width, border);
			return fill.is_visible() || !border.empty();
		}

		void draw(const render::software_canvas& canvas) const
		{
			if (!canvas._clip.intersects(bounds)) return;

			if (fill.is_visible())
			{
				const uint32_t ends[] = {static_cast<uint32_t>(outline.size())};
				canvas.fill_contours(outline, ends, fill, smooth);
			}

			if (!border.empty())
			{
				thread_local std::vector<uint32_t> ends;
				ends.clear();
				for (auto end = 4u; end <= border.size(); end += 4) ends.push_back(end);
				canvas.fill_contours(border, ends, border_color, smooth);
			}
		}
	};

	//////////////////////////////////////////////////////////////////////////////////////////////
	// software_vertices - the audio visualizer's bars, flat rectangles or polygons.
	//////////////////////////////////////////////////////////////////////////////////////////////

	class software_vertices final : public render::vertices
	{
	public:
		software_vertices() noexcept : render::vertices(render::resource_backend::software) {}

		std::vector<core::recti> _rects;
		std::vector<core::color> _colors;
		std::vector<software_polygon> _polygons;
		// Bars are drawn over a shadow with an emphasized centre; plain rectangles are filled as given.
		bool _bars = false;

		// Raised, the classic bars: the glass is the Direct3D backend's alone.
		void update_bars(const std::span<const render::vertex_rect> bars) override
		{
			update_rects(bars);
			_bars = true;
		}

		void update_rects(const std::span<const render::vertex_rect> rects) override
		{
			_bars = false;
			_rects.clear();
			_colors.clear();
			_polygons.clear();

			for (const auto& r : rects)
			{
				_rects.emplace_back(r.bounds.offset(_origin));
				_colors.emplace_back(r.fill);
			}
		}

		void update_polygons(const std::span<const render::vertex_polygon> polygons) override
		{
			_bars = false;
			_rects.clear();
			_colors.clear();
			_polygons.resize(polygons.size());

			const auto shifted = _origin.x != 0 || _origin.y != 0;
			std::vector<core::pointd> moved_outline;

			auto kept = 0u;
			for (const auto& polygon : polygons)
			{
				if (shifted)
				{
					moved_outline.clear();
					moved_outline.reserve(polygon.outline.size());
					for (const auto pt : polygon.outline) moved_outline.emplace_back(pt.offset(_origin.x, _origin.y));
					auto style = polygon.style;
					style.fill = style.fill.offset(_origin.x, _origin.y);
					if (_polygons[kept].prepare(moved_outline, style)) ++kept;
				}
				else if (_polygons[kept].prepare(polygon.outline, polygon.style))
				{
					++kept;
				}
			}

			_polygons.resize(kept);
		}
	};

	//////////////////////////////////////////////////////////////////////////////////////////////
	// software_draw_context
	//////////////////////////////////////////////////////////////////////////////////////////////

	// The buffer is asked for in steps of this many pixels, so dragging a window's edge reuses it rather than
	// reallocating at every step; 64 is 256 bytes a row, whole cache lines, for at most 63 spare pixels an edge.
	constexpr int buffer_quantum = 64;

	// A band is about this much of the buffer, which a core keeps in its cache across the commands drawn into it.
	constexpr int band_bytes = 1 << 20;
	constexpr int min_band_rows = 16;

	// The rows of a band in place of that size, for a test that needs several in a small frame; zero is none.
	std::atomic_int forced_band_rows = 0;

	core::sizei quantise_buffer_extent(const core::sizei client)
	{
		const auto round_up = [](const int value)
		{
			return std::max(buffer_quantum, (value + buffer_quantum - 1) / buffer_quantum * buffer_quantum);
		};

		return {round_up(client.cx), round_up(client.cy)};
	}

	class software_draw_context;

	// What a band's replay changes as it goes - its own canvas, the context's with the band's clip, and the clips
	// pushed on the way - so bands replay on several threads at once, and what it cost.
	struct replay_state
	{
		const software_draw_context* owner = nullptr;
		render::software_canvas canvas;
		std::vector<core::recti> clip_stack;
		int64_t text_ns = 0;
		int64_t image_ns = 0;
		uint64_t text_draws = 0;
		uint64_t image_draws = 0;
		uint64_t commands = 0;

		void reset()
		{
			owner = nullptr;
			clip_stack.clear();
			text_ns = image_ns = 0;
			text_draws = image_draws = commands = 0;
		}
	};

	class software_draw_context final
	{
	public:
		render::software_text_engine_ptr _text;
		render::software_present_target_ptr _target;
		bool _layered = false;
		int _base_font_size = render::default_font_size;
		int _layer_alpha = 255;

		// Recording's canvas: the buffer, and the clip as the scene being recorded sees it. Each band replays on a
		// copy of it.
		render::software_canvas _canvas;
		std::vector<core::recti> _clip_stack;

		// Recorded command list (retained mode). Each draw call appends a closure; render() replays
		// them into the buffer. This lets redraw() re-present a frame - re-sampling textures updated in
		// place (e.g. video) - without re-running the host's paint logic, matching the Direct3D
		// backend's behaviour so the software renderer is a drop-in replacement.
		// What a command spends its time on, as the counters divide a frame.
		enum class stage : uint8_t
		{
			raster,
			text,
			image
		};

		enum class cmd_kind : uint8_t
		{
			custom,
			push_clip,
			pop_clip,
			clear,
			fill_rect,
			rounded_rect,
			line,
			fill_ellipse,
			draw_ellipse,
			border,
			placed_text,
			texture
		};

		struct scene_command
		{
			// What the command can touch, so one beyond the band being replayed is spared the call;
			// empty for one that must always run, as a clip change must.
			core::recti bounds;
			cmd_kind op = cmd_kind::custom;
			stage kind = stage::raster;
			uint8_t aux = 0; // flag / texture_sampler
			union payload_t
			{
				struct
				{
					core::recti r0;
					core::color c0;
					double d0;
					uint32_t u0;
				} shape;
				struct
				{
					core::pointd p0;
					core::pointd p1;
					core::color c0;
					float width;
				} line;
				struct
				{
					core::recti r0;
					core::recti r1;
					core::color c0;
					core::color c1;
				} border;
				struct
				{
					core::recti src;
					core::recti visible;
					float alpha;
					uint32_t tex_index;
				} tex;
				struct
				{
					uint32_t first;
					uint32_t last;
				} text;
				uint32_t custom_index;

				payload_t() noexcept : custom_index(0) {}
			} p;
		};
		static_assert(std::is_trivially_destructible_v<scene_command>);

		std::vector<scene_command> _scene;
		std::vector<software_texture_ptr> _scene_textures;
		std::vector<std::function<void(replay_state&)>> _custom_runs;
		// Per-band CSR command index built once per multi-band frame so each worker visits only commands hitting its
		// band instead of scanning the full scene vector on every band.
		std::vector<uint32_t> _band_counts;
		std::vector<uint32_t> _band_offsets;
		std::vector<uint32_t> _band_write;
		std::vector<uint32_t> _band_indices;
		// One for each band of a frame replayed on several threads, and one for a frame replayed on this one.
		std::vector<replay_state> _band_states;
		replay_state _serial_state;
		// A text engine draws one string at a time, whichever thread's band asks; and the display-sized copy
		// of a texture is made by one thread at a time.
		mutable std::mutex _text_mutex;
		mutable std::mutex _texture_mutex;

		// The whole client, in the extent and stride the target gave: a quantised one, or the client exactly for a
		// layered surface. It keeps its pixels from one frame to the next, so a partial repaint writes only its damage.
		render::software_buffer _buffer;
		// The window client size, which is the space the recorded scene is laid out in.
		core::sizei _client_extent;

		// Region this frame is allowed to touch, set by begin_draw or reset_damage, and whether the scene
		// opens with an opaque clear of the whole client, which leaves the neutral pre-clear nothing to show.
		core::recti _damage;
		bool _scene_opens_opaque = false;
		// Where the scene has text the engine draws as each band replays, rather than glyphs it placed when recorded.
		core::recti _engine_text;
		// The glyphs of the scene's placed text, which its text commands index: one vector, kept from frame to frame.
		render::placed_glyphs _placed;
		// Laying out the text recorded since the last frame was published.
		int64_t _layout_ns = 0;
		// The buffer does not hold the last frame, so the next render repaints the whole client whatever the
		// damage: set when the target says it replaced the buffer, and until a frame has been presented.
		bool _repaint_client = true;

		software_draw_context(render::software_text_engine_ptr text, render::software_present_target_ptr target,
		                      const int base_font_size) :
			_text(std::move(text)), _target(std::move(target)), _base_font_size(base_font_size)
		{
			_layered = _target && _target->is_layered();
			if (_text) _text->base_font_size(base_font_size);
		}

		~software_draw_context() { free_buffer(); }

		void free_buffer()
		{
			if (_target) _target->release_buffer();
			_buffer = {};
			_repaint_client = true;
			sync_canvas();
		}

		// The canvas is a view onto the target's buffer, so it must be re-pointed wherever that buffer
		// is acquired or released. Doing it in one place keeps a failed or zero-size allocation from
		// leaving the canvas describing a non-empty surface backed by freed (or null) pixels.
		void sync_canvas()
		{
			_canvas._bits = _buffer.bits;
			_canvas._stride = _buffer.stride;
			_canvas._buffer_extent = _buffer.extent;
			_canvas._clip = core::recti(0, 0, _buffer.extent.cx, _buffer.extent.cy);
			_canvas._opaque = !_layered;
		}

		// What to ask the target for. A layered surface is the window itself, so its buffer is the client. Any
		// other is rounded up, then kept while the client fits and is not under half of it in both dimensions
		// - the Direct3D swap chain's policy - so a drag of the window's edge does not reallocate at every
		// step. An empty client is a minimised window, which keeps what it holds for its restore.
		core::sizei buffer_extent_for(const core::sizei client) const
		{
			if (_layered) return client;

			const auto wanted = quantise_buffer_extent(client);
			if (!_buffer.bits) return wanted;

			const auto must_grow = client.cx > _buffer.extent.cx || client.cy > _buffer.extent.cy;
			const auto worth_shrinking = client.cx > 0 && client.cy > 0 && wanted.cx * 2 <= _buffer.extent.cx &&
			                             wanted.cy * 2 <= _buffer.extent.cy;
			return must_grow || worth_shrinking ? wanted : _buffer.extent;
		}

		void ensure_buffer(const core::sizei sz)
		{
			if (!_target)
			{
				_buffer = {};
			}
			else
			{
				const auto buffer = _target->acquire_buffer(sz);
				// Kept until a frame is presented: a buffer replaced between frames is repainted by the next.
				if (buffer.fresh || !buffer.bits) _repaint_client = true;
				_buffer = buffer;
			}

			sync_canvas();
		}

		// draw_context_device -------------------------------------------------------------------

		bool is_valid() const { return _buffer.bits != nullptr; }

		void reset_damage(const core::recti region)
		{
			const core::recti client(0, 0, _client_extent.cx, _client_extent.cy);
			_damage = region.is_empty() || _layered ? client : region.intersection(client);
		}

		core::recti begin_draw(const core::sizei client_extent, const int base_font_size, const core::recti damage)
		{
			// Through update_font_size, not a bare assignment: recording the size here without
			// discarding the text renderers would leave them built at the previous size while
			// making the later update_font_size call believe it had nothing to do.
			update_font_size(base_font_size);
			_client_extent = client_extent;
			ensure_buffer(buffer_extent_for(client_extent));

			const core::recti client(0, 0, client_extent.cx, client_extent.cy);

			// The buffer keeps the last frame, so a partial repaint writes only its damage - by the scene's
			// own opening clear or by the neutral pre-clear in replay_scene - and the rest stands. A buffer
			// that does not hold it is painted whole, which the scene must be recorded knowing: the host may
			// cut what it draws to clip_bounds(). A layered surface is presented whole.
			_damage = (damage.is_empty() || _layered || _repaint_client) ? client : damage.intersection(client);

			_scene_opens_opaque = false;
			_engine_text = {};
			_placed.clear();
			_clip_stack.clear();
			// Recording-phase clip: the widest region the frame may touch, so clip_bounds() queries and
			// the clip captured by draw_texture see the window, not the band replay happens to be in.
			_canvas._clip = _damage;
			_scene.clear();
			_scene_textures.clear();
			_custom_runs.clear();
			return _damage;
		}

		void execute_command(const scene_command& command, replay_state& state) const
		{
			switch (command.op)
			{
			case cmd_kind::push_clip:
				state.clip_stack.push_back(state.canvas._clip);
				state.canvas._clip = state.canvas._clip.intersection(command.p.shape.r0);
				break;
			case cmd_kind::pop_clip:
				if (!state.clip_stack.empty())
				{
					state.canvas._clip = state.clip_stack.back();
					state.clip_stack.pop_back();
				}
				break;
			case cmd_kind::clear:
				if (command.aux != 0 && command.p.shape.c0.a <= 0.0f) state.canvas.clear(command.p.shape.c0);
				else state.canvas.fill_rect(command.p.shape.r0, command.p.shape.c0);
				break;
			case cmd_kind::fill_rect: state.canvas.fill_rect(command.p.shape.r0, command.p.shape.c0); break;
			case cmd_kind::rounded_rect:
				state.canvas.fill_rounded_rect(command.p.shape.r0, command.p.shape.c0,
				                               static_cast<int>(command.p.shape.u0));
				break;
			case cmd_kind::line:
				state.canvas.draw_line(command.p.line.p0, command.p.line.p1, command.p.line.c0, command.p.line.width);
				break;
			case cmd_kind::fill_ellipse: state.canvas.fill_ellipse(command.p.shape.r0, command.p.shape.c0); break;
			case cmd_kind::draw_ellipse:
				state.canvas.draw_ellipse(command.p.shape.r0, command.p.shape.c0, command.p.shape.d0);
				break;
			case cmd_kind::border:
				state.canvas.fill_border_gradient(command.p.border.r0, command.p.border.r1, command.p.border.c0,
				                                  command.p.border.c1);
				break;
			case cmd_kind::placed_text:
				for (auto i = command.p.text.first; i < command.p.text.last; ++i)
				{
					const auto& g = _placed[i];
					state.canvas.blend_glyph(g.at.x, g.at.y, g.bitmap->coverage.data(), g.bitmap->extent, g.color);
				}
				break;
			case cmd_kind::texture:
				draw_texture_impl(state.canvas, _scene_textures[command.p.tex.tex_index], command.bounds,
				                  command.p.tex.src, command.p.tex.alpha,
				                  static_cast<render::texture_sampler>(command.aux), command.p.tex.visible);
				break;
			case cmd_kind::custom: _custom_runs[command.p.custom_index](state); break;
			}
		}

		void replay_command(const scene_command& command, const core::recti band, replay_state& state) const
		{
			if (!command.bounds.is_empty() && !command.bounds.intersects(band)) return;

			++state.commands;
			if (command.kind == stage::raster)
			{
				execute_command(command, state);
				return;
			}

			const auto started = now_ns();
			execute_command(command, state);
			const auto spent = now_ns() - started;

			if (command.kind == stage::text)
			{
				state.text_ns += spent;
				++state.text_draws;
			}
			else
			{
				state.image_ns += spent;
				++state.image_draws;
			}
		}

		// Replay the recorded command list into the buffer, clipped to band. Called for every band of every
		// present, so that redraw() (which re-presents without re-running the host paint logic) reflects
		// textures whose contents changed in place - e.g. a new video frame decoded into the same
		// software_texture. Correct to clip because every primitive derives its colour, coverage and source
		// mapping from its own bounds and uses the clip only as a write mask, which is also why a command
		// whose bounds miss the band can be passed over - and why bands may replay on several threads at once.
		void replay_scene(const core::recti band, replay_state& state,
		                  const std::span<const uint32_t> indices = {}) const
		{
			state.owner = this;
			state.canvas = _canvas;
			state.canvas._clip = band;
			state.clip_stack.clear();

			// The hardware backend clears the render target before drawing the scene, so anything the
			// scene does not paint shows as this neutral grey rather than black. Layered windows are
			// composited by the shell and must stay transparent where nothing is drawn. A scene that
			// opens by covering the client opaquely leaves nothing to show through, so the pre-clear
			// would only be overwritten.
			if (!_layered && !_scene_opens_opaque)
			{
				state.canvas.clear(
					core::color(render::scene_clear_shade, render::scene_clear_shade, render::scene_clear_shade, 1.0f));
			}

			if (!indices.empty())
			{
				for (const auto index : indices) replay_command(_scene[index], band, state);
			}
			else
			{
				for (const auto& command : _scene) replay_command(command, band, state);
			}
		}

		// Rows a band holds: a cache-sized share of the buffer, or - shared between threads - a few bands a thread,
		// so one slow band does not leave the others waiting.
		int band_rows(const core::recti region, const int threads) const
		{
			const auto forced = forced_band_rows.load(std::memory_order_relaxed);
			if (forced > 0) return forced;

			// Never a sliver: each band costs a pass over the commands.
			const auto cached = std::max(min_band_rows, band_bytes / std::max(1, _buffer.stride));
			if (threads < 2) return cached;
			return std::clamp((region.height() + threads * 4 - 1) / (threads * 4), min_band_rows, cached);
		}

		// Whether this frame's bands may replay on several threads: a frame large enough to repay waking them - or
		// any, for a test - whose text is placed glyphs or drawn by an engine that draws on any thread.
		int threads_for(const core::recti region) const
		{
			if (_text && !_text->any_thread() && _engine_text.intersects(region)) return 1;
			if (const auto forced = forced_threads.load(std::memory_order_relaxed); forced > 0) return forced;
			if (region.area() < shared_pixels) return 1;
			return render_threads();
		}

		struct frame_cost
		{
			int64_t text_ns = 0;
			int64_t image_ns = 0;
			uint64_t text_draws = 0;
			uint64_t image_draws = 0;
			uint64_t commands = 0;
			uint64_t bands = 0;
			int threads = 1;

			void add(const replay_state& state)
			{
				text_ns += state.text_ns;
				image_ns += state.image_ns;
				text_draws += state.text_draws;
				image_draws += state.image_draws;
				commands += state.commands;
			}
		};

		// Replays the scene a band of region's rows at a time, anchored to the region rather than to a grid so a
		// small repaint is one band however it falls. Each band is clipped to itself, and the bands tile the region
		// without overlap, so the frame is what one replay of the whole region draws - whichever threads draw it.
		frame_cost replay_bands(const core::recti region)
		{
			frame_cost cost;
			auto threads = threads_for(region);
			const auto rows = band_rows(region, threads);
			const auto bands = (region.height() + rows - 1) / rows;
			cost.bands = static_cast<uint64_t>(bands);
			const auto band = [&](const int i)
			{
				const auto top = region.top + i * rows;
				return core::recti(region.left, top, region.right, std::min(region.bottom, top + rows));
			};

			if (bands > 1 && _scene.size() >= 64)
			{
				const auto band_count = static_cast<size_t>(bands);
				_band_counts.assign(band_count, 0);

				for (const auto& command : _scene)
				{
					if (command.bounds.is_empty())
					{
						for (auto& c : _band_counts) ++c;
					}
					else if (command.bounds.intersects(region))
					{
						const auto b0 = std::max(0, (command.bounds.top - region.top) / rows);
						const auto b1 = std::min(bands - 1, (command.bounds.bottom - 1 - region.top) / rows);
						for (auto b = b0; b <= b1; ++b) ++_band_counts[static_cast<size_t>(b)];
					}
				}

				_band_offsets.resize(band_count + 1);
				uint32_t total = 0;
				for (size_t b = 0; b < band_count; ++b)
				{
					_band_offsets[b] = total;
					total += _band_counts[b];
				}
				_band_offsets[band_count] = total;
				_band_write.assign(_band_offsets.begin(), _band_offsets.begin() + static_cast<ptrdiff_t>(band_count));
				_band_indices.resize(total);

				for (uint32_t ci = 0; ci < static_cast<uint32_t>(_scene.size()); ++ci)
				{
					const auto& command = _scene[ci];
					if (command.bounds.is_empty())
					{
						for (size_t b = 0; b < band_count; ++b) _band_indices[_band_write[b]++] = ci;
					}
					else if (command.bounds.intersects(region))
					{
						const auto b0 = std::max(0, (command.bounds.top - region.top) / rows);
						const auto b1 = std::min(bands - 1, (command.bounds.bottom - 1 - region.top) / rows);
						for (auto b = b0; b <= b1; ++b) _band_indices[_band_write[static_cast<size_t>(b)]++] = ci;
					}
				}

				const auto bucket = [&](const size_t i) -> std::span<const uint32_t>
				{
					const auto start = _band_offsets[i];
					const auto end = _band_offsets[i + 1];
					return {_band_indices.data() + start, end - start};
				};

				if (threads > 1)
				{
					_band_states.resize(band_count);
					for (auto& state : _band_states) state.reset();
					auto& states = _band_states;
					platform::parallel_for(band_count, [this, &states, &band, &bucket](const size_t i)
					{
						const auto slice = bucket(i);
						if (!slice.empty()) replay_scene(band(static_cast<int>(i)), states[i], slice);
						else
						{
							// Even an empty band still needs the neutral pre-clear when the scene does not open opaque.
							if (!_layered && !_scene_opens_opaque)
							{
								auto canvas = _canvas;
								canvas._clip = band(static_cast<int>(i));
								canvas.clear(core::color(render::scene_clear_shade, render::scene_clear_shade,
								                         render::scene_clear_shade, 1.0f));
							}
						}
					}, static_cast<size_t>(threads));

					for (const auto& state : states) cost.add(state);
					cost.threads = std::min(threads, bands);
				}
				else
				{
					_serial_state.reset();
					for (size_t i = 0; i < band_count; ++i)
					{
						const auto slice = bucket(i);
						if (!slice.empty()) replay_scene(band(static_cast<int>(i)), _serial_state, slice);
						else if (!_layered && !_scene_opens_opaque)
						{
							auto canvas = _canvas;
							canvas._clip = band(static_cast<int>(i));
							canvas.clear(core::color(render::scene_clear_shade, render::scene_clear_shade,
							                         render::scene_clear_shade, 1.0f));
						}
					}
					cost.add(_serial_state);
				}
			}
			else if (bands > 1 && threads > 1)
			{
				_band_states.resize(static_cast<size_t>(bands));
				for (auto& state : _band_states) state.reset();
				auto& states = _band_states;
				platform::parallel_for(static_cast<size_t>(bands), [this, &states, &band](const size_t i)
				{ replay_scene(band(static_cast<int>(i)), states[i]); }, static_cast<size_t>(threads));
				for (const auto& state : states) cost.add(state);
				cost.threads = std::min(threads, bands);
			}
			else
			{
				_serial_state.reset();
				for (auto i = 0; i < bands; ++i) replay_scene(band(i), _serial_state);
				cost.add(_serial_state);
			}

			// As one replay of the region would leave it, for a host that records again without begin_draw.
			_canvas._clip = region;
			return cost;
		}

		// Append a draw command that touches no more than bounds. Empty bounds always run.
		template <typename F> void record_custom(const core::recti bounds, F&& f, const stage kind = stage::raster)
		{
			scene_command cmd;
			cmd.bounds = bounds.is_empty() ? core::recti{} : bounds;
			cmd.op = cmd_kind::custom;
			cmd.kind = kind;
			cmd.p.custom_index = static_cast<uint32_t>(_custom_runs.size());
			_custom_runs.emplace_back(std::forward<F>(f));
			_scene.push_back(cmd);
		}

		void record_cmd(scene_command cmd)
		{
			if (cmd.bounds.is_empty()) cmd.bounds = {};
			_scene.push_back(cmd);
		}

		// What a primitive between two points, and as wide as width, can touch.
		static core::recti span_bounds(const core::pointd a, const core::pointd b, const double width)
		{
			const auto reach = width / 2.0 + 2.0;
			const auto limit = [](const double v)
			{
				return static_cast<int>(std::clamp(v, -1e9, 1e9));
			};
			return {limit(std::floor(std::min(a.X, b.X) - reach)), limit(std::floor(std::min(a.Y, b.Y) - reach)),
			        limit(std::ceil(std::max(a.X, b.X) + reach)), limit(std::ceil(std::max(a.Y, b.Y) + reach))};
		}

		void submit(const render::draw_list& list)
		{
			for (const auto& cmd : list.cmds)
			{
				switch (cmd.op)
				{
				case render::draw_op::clear: clear(cmd.p.shape.color); break;
				case render::draw_op::fill_rect: draw_rect(cmd.p.shape.rect, cmd.p.shape.color); break;
				case render::draw_op::rounded_rect:
					draw_rounded_rect(cmd.p.shape.rect, cmd.p.shape.color, static_cast<int>(cmd.p.shape.extra));
					break;
				case render::draw_op::polygon:
					draw_polygon(list.points_of(cmd.p.polygon.first, cmd.p.polygon.count),
					             list.polygon_styles[cmd.p.polygon.style_index]);
					break;
				case render::draw_op::line:
					draw_line(cmd.p.line.a, cmd.p.line.b, cmd.p.line.color, cmd.p.line.width);
					break;
				case render::draw_op::polyline:
					draw_polyline(list.points_of(cmd.p.polyline.first, cmd.p.polyline.count), cmd.p.polyline.color,
					              cmd.p.polyline.width);
					break;
				case render::draw_op::ellipse:
					draw_ellipse(cmd.p.shape.rect, cmd.p.shape.color, cmd.p.shape.extra);
					break;
				case render::draw_op::fill_ellipse: fill_ellipse(cmd.p.shape.rect, cmd.p.shape.color); break;
				case render::draw_op::text:
					draw_text(list.text_of(cmd), cmd.p.text.bounds, cmd.font, static_cast<render::text_style>(cmd.aux),
					          cmd.p.text.color, cmd.p.text.bg, cmd.pad1);
					break;
				case render::draw_op::text_highlights:
					draw_text(list.text_of(cmd), list.highlights_of(cmd), cmd.p.text.bounds, cmd.font,
					          static_cast<render::text_style>(cmd.aux), cmd.p.text.color, cmd.p.text.bg, cmd.pad1);
					break;
				case render::draw_op::text_layout:
					draw_text(list.text_layouts[cmd.p.layout.layout_index], cmd.p.layout.bounds, cmd.p.layout.color,
					          cmd.p.layout.bg, cmd.pad1);
					break;
				case render::draw_op::border:
					draw_border(cmd.p.border.inside, cmd.p.border.outside, cmd.p.border.c_inside,
					            cmd.p.border.c_outside);
					break;
				case render::draw_op::texture_rect:
					draw_texture(list.textures[cmd.p.tex.tex_index], cmd.p.tex.dst, cmd.p.tex.alpha,
					             static_cast<render::texture_sampler>(cmd.aux));
					break;
				case render::draw_op::texture_src:
					draw_texture(list.textures[cmd.p.tex.tex_index], cmd.p.tex.dst, cmd.p.tex.src, cmd.p.tex.alpha,
					             static_cast<render::texture_sampler>(cmd.aux), cmd.p.tex.radius);
					break;
				case render::draw_op::texture_quad:
					draw_texture(list.textures[cmd.p.tex_quad.tex_index], list.quads[cmd.p.tex_quad.quad_index],
					             cmd.p.tex_quad.src, cmd.p.tex_quad.alpha,
					             static_cast<render::texture_sampler>(cmd.aux));
					break;
				case render::draw_op::texture_transform:
					draw_texture(list.textures[cmd.p.tex_quad.tex_index], list.quads[cmd.p.tex_quad.quad_index],
					             cmd.p.tex_quad.src, cmd.p.tex_quad.alpha,
					             static_cast<render::texture_sampler>(cmd.aux),
					             list.transforms[cmd.p.tex_quad.transform_index]);
					break;
				case render::draw_op::panorama: break;
				case render::draw_op::vertices: draw_vertices(list.vertices[cmd.p.index]); break;
				case render::draw_op::push_clip: clip_bounds(cmd.p.shape.rect); break;
				case render::draw_op::pop_clip: restore_clip(); break;
				}
			}
		}

		// A CPU backend has no device to lose, so a frame it cannot present is dropped rather than
		// reported: the caller's remedy for a failure is to fall back to this backend.
		render::present_result render(const render::draw_list& list)
		{
			if (!list.empty()) submit(list);
			if (!_target || _client_extent.is_empty()) return {};
			const auto started = now_ns();

			// The target may have replaced its buffer since begin_draw or resize - SDL does a window's
			// surface - and a frame drawn into the old one would be lost.
			ensure_buffer(buffer_extent_for(_client_extent));
			if (!_buffer.bits) return {};

			// One present, once every band is drawn, so the frame appears whole. A layered surface's damage is
			// the client already, and so is that of a buffer that does not hold the last frame.
			const core::recti client(0, 0, _client_extent.cx, _client_extent.cy);
			const auto region = _repaint_client ? client : _damage.intersection(client);
			if (region.is_empty() || !_target->begin_present()) return {};

			const auto raster_started = now_ns();
			const auto cost = replay_bands(region);
			const auto presented = now_ns();
			_target->present(region);
			_target->end_present(_layer_alpha);
			_repaint_client = false;

			publish(region, cost, presented - raster_started, now_ns() - presented, now_ns() - started);
			return {};
		}

		void publish(const core::recti region, const frame_cost& cost, const int64_t raster_ns,
		             const int64_t present_ns, const int64_t render_ns)
		{
			auto& perf = render::software_perf;
			const auto us = [](const int64_t ns)
			{
				return static_cast<uint64_t>(std::max<int64_t>(0, ns) / 1000);
			};
			const auto render_us = us(render_ns);

			core::bump(perf.frames);
			core::bump(perf.render_us, render_us);
			core::record_peak(perf.render_max_us, static_cast<uint32_t>(std::min<uint64_t>(render_us, UINT32_MAX)));
			core::record_latency(perf.render_latency, render_us);
			core::bump(perf.raster_us, us(raster_ns));
			core::bump(perf.present_us, us(present_ns));
			core::bump(perf.text_us, us(cost.text_ns));
			core::bump(perf.text_draws, cost.text_draws);
			core::bump(perf.image_us, us(cost.image_ns));
			core::bump(perf.image_draws, cost.image_draws);
			core::bump(perf.layout_us, us(std::exchange(_layout_ns, 0)));
			core::bump(perf.pixels, static_cast<uint64_t>(region.area()));
			core::bump(perf.bands, cost.bands);
			core::bump(perf.commands, _scene.size());
			core::bump(perf.commands_replayed, cost.commands);
			core::record_peak(perf.threads_peak, static_cast<uint32_t>(cost.threads));
		}

		void resize(const core::sizei client_extent)
		{
			_client_extent = client_extent;
			ensure_buffer(buffer_extent_for(client_extent));
		}

		void destroy()
		{
			_scene.clear();
			_scene_textures.clear();
			_custom_runs.clear();
			_placed.clear();
			// The engine's glyph caches go with the context; nothing measures through a destroyed one.
			_text.reset();
			free_buffer();
		}

		void update_font_size(const int base_font_size)
		{
			// Only rebuild when the size actually changes: this runs on every options change, and
			// discarding the engine's fonts re-rasterises every glyph the next frame needs.
			if (_base_font_size == base_font_size) return;
			_base_font_size = base_font_size;
			if (_text) _text->base_font_size(base_font_size);
		}

		void set_layer_alpha(const int a) { _layer_alpha = std::clamp(a, 0, 255); }

		// clip ----------------------------------------------------------------------------------

		void clip_bounds(const core::recti r)
		{
			_clip_stack.push_back(_canvas._clip);
			_canvas._clip = _canvas._clip.intersection(r);

			scene_command cmd;
			cmd.op = cmd_kind::push_clip;
			cmd.p.shape.r0 = r;
			_scene.push_back(cmd);
		}

		void restore_clip()
		{
			if (!_clip_stack.empty())
			{
				_canvas._clip = _clip_stack.back();
				_clip_stack.pop_back();
			}

			scene_command cmd;
			cmd.op = cmd_kind::pop_clip;
			_scene.push_back(cmd);
		}

		// primitives ----------------------------------------------------------------------------

		void clear(const core::color c)
		{
			const core::recti bounds(0, 0, _client_extent.cx, _client_extent.cy);

			// Recorded as the first command, opaque, and covering the whole client: the neutral pre-clear in
			// replay_scene cannot survive it, so replay_scene skips it.
			if (_scene.empty() && c.a >= 1.0f)
			{
				_scene_opens_opaque = true;
			}

			scene_command cmd;
			cmd.op = cmd_kind::clear;
			cmd.aux = _layered ? 1u : 0u;
			cmd.p.shape.r0 = bounds;
			cmd.p.shape.c0 = c;
			record_cmd(cmd);
		}

		void draw_rect(const core::recti bounds, const core::color c)
		{
			if (bounds.is_empty()) return;
			scene_command cmd;
			cmd.bounds = bounds;
			cmd.op = cmd_kind::fill_rect;
			cmd.p.shape.r0 = bounds;
			cmd.p.shape.c0 = c;
			record_cmd(cmd);
		}

		void draw_line(const core::pointd a, const core::pointd b, const core::color c, const double width)
		{
			scene_command cmd;
			cmd.bounds = span_bounds(a, b, width);
			cmd.op = cmd_kind::line;
			cmd.p.line.p0 = a;
			cmd.p.line.p1 = b;
			cmd.p.line.c0 = c;
			cmd.p.line.width = static_cast<float>(width);
			record_cmd(cmd);
		}

		void draw_polyline(const std::span<const core::pointd> points, const core::color c, const double width)
		{
			if (points.empty()) return;

			core::recti bounds;
			for (size_t i = 0; i < points.size(); ++i)
				bounds = bounds.make_union(span_bounds(points[i], points[i + 1 < points.size() ? i + 1 : i], width));

			std::vector<core::pointd> copy(points.begin(), points.end());
			record_custom(bounds, [points = std::move(copy), c, width](replay_state& state)
			{ state.canvas.draw_polyline(std::span<const core::pointd>(points), c, width); });
		}

		void draw_ellipse(const core::recti bounds, const core::color c, const double width)
		{
			if (bounds.is_empty()) return;
			scene_command cmd;
			cmd.bounds = bounds.inflate(1);
			cmd.op = cmd_kind::draw_ellipse;
			cmd.p.shape.r0 = bounds;
			cmd.p.shape.c0 = c;
			cmd.p.shape.d0 = width;
			record_cmd(cmd);
		}

		void fill_ellipse(const core::recti bounds, const core::color c)
		{
			if (bounds.is_empty()) return;
			scene_command cmd;
			cmd.bounds = bounds.inflate(1);
			cmd.op = cmd_kind::fill_ellipse;
			cmd.p.shape.r0 = bounds;
			cmd.p.shape.c0 = c;
			record_cmd(cmd);
		}

		// The hardware backend inflates by 2, fills the body with c.emphasize() and lets the circle
		// pixel shader fade the outside away: the visible shape is a rounded rect whose edge sits at
		// 0.833 * (radius + 2) from the corner centres, which is what is reproduced here. The four
		// corner vertices that carry the un-emphasized colour are all in the faded-out region.
		void draw_rounded_rect(const core::recti bounds, const core::color c, const int radius)
		{
			const auto edge = 0.83333f * (radius + 2);
			const auto grow = std::max(0, core::round(edge - radius));
			const auto r = core::round(edge);

			scene_command cmd;
			cmd.bounds = bounds.inflate(grow + 1);
			cmd.op = cmd_kind::rounded_rect;
			cmd.p.shape.r0 = bounds.inflate(grow);
			cmd.p.shape.c0 = c.emphasize();
			cmd.p.shape.u0 = static_cast<uint32_t>(std::max(0, r));
			record_cmd(cmd);
		}

		void draw_polygon(const std::span<const core::pointd> outline, const render::polygon_style& style)
		{
			auto polygon = std::make_shared<software_polygon>();
			if (!polygon->prepare(outline, style)) return;

			const auto bounds = polygon->bounds;
			record_custom(bounds, [polygon = std::move(polygon)](replay_state& state) { polygon->draw(state.canvas); });
		}

		void draw_border(const core::recti inside, const core::recti outside, const core::color c_inside,
		                 const core::color c_outside)
		{
			scene_command cmd;
			cmd.bounds = outside;
			cmd.op = cmd_kind::border;
			cmd.p.border.r0 = inside;
			cmd.p.border.r1 = outside;
			cmd.p.border.c0 = c_inside;
			cmd.p.border.c1 = c_outside;
			record_cmd(cmd);
		}

		void draw_vertices(const render::vertices_ptr& v)
		{
			auto vv = render::resource_cast<software_vertices, render::resource_backend::software>(v);
			if (!vv) return;

			// Capture the vertices object (not a snapshot) and read its geometry at replay time. The
			// audio visualizer mutates the same vertices object in place each frame and then calls
			// redraw() (which replays without re-recording), so replay must see the latest bars - the
			// same way a video texture updated in place is re-sampled on replay. What it covers changes
			// with it, so it always runs.
			record_custom({}, [vv = std::move(vv)](replay_state& state)
			{
				const auto& canvas = state.canvas;

				for (const auto& polygon : vv->_polygons)
				{
					polygon.draw(canvas);
				}

				if (!vv->_bars)
				{
					for (size_t i = 0; i < vv->_rects.size(); ++i)
					{
						canvas.fill_rect(vv->_rects[i], vv->_colors[i]);
					}

					return;
				}

				// Every bar's shadow, then the bars over all of them, each as a centre gradient - note the bar carries the
				// plain colour at its corners and the emphasized one in the middle, the opposite of draw_rect. A flat bar
				// casts no shadow.
				constexpr int shadow_width = 8;
				constexpr float shadow_alpha = 0.35f;

				for (size_t i = 0; i < vv->_rects.size(); ++i)
				{
					const auto r = vv->_rects[i];
					if (r.height() < 2) continue;
					canvas.fill_shadow(r.inflate(shadow_width), shadow_width, vv->_colors[i].a * shadow_alpha);
				}

				for (size_t i = 0; i < vv->_rects.size(); ++i)
				{
					const auto c = vv->_colors[i];
					canvas.fill_rect_gradient(vv->_rects[i], c.emphasize(), c);
				}
			});
		}

		render::vertices_ptr create_vertices() { return std::make_shared<software_vertices>(); }

		// textures ------------------------------------------------------------------------------

		render::texture_ptr create_texture()
		{
			core::assert_true(platform::is_ui_thread());
			return std::make_shared<software_texture>();
		}

		// `visible` is the clip as the host saw it when the call was recorded, not the live clip: replay is
		// clipped to the region being repainted, which would reject the whole-destination path below
		// whenever that is part of the destination.
		void draw_texture_impl(const render::software_canvas& canvas, const software_texture_ptr& t,
		                       const core::recti dst, const core::recti src, const float alpha,
		                       const render::texture_sampler sampler, const core::recti visible) const
		{
			if (!t) return;

			if (t->_yuv)
			{
				const auto& yuv = *t->_yuv;
				const auto yuv_dims = yuv.dimensions();
				if (src.extent() == dst.extent() && canvas._opaque && alpha >= 0.999f && src.left >= 0 &&
				    src.top >= 0 && src.right <= yuv_dims.cx && src.bottom <= yuv_dims.cy)
				{
					const auto r = dst.intersection(canvas._clip);
					if (r.is_empty()) return;

					const auto mat = core::compute_yuv_matrix(yuv.color_space());
					const auto p010 = yuv.format() == core::pixel_format::p010;
					const auto norm = p010 ? (1.0f / 65472.0f) : (1.0f / 255.0f);
					const auto& kernels = render::raster::best();
					const auto yuv_stride = yuv.stride();
					const auto* const y_base = yuv.pixels();
					const auto* const c_base = y_base + yuv_stride * static_cast<size_t>(yuv_dims.cy);
					const auto src_x = r.left - dst.left + src.left;
					const auto src_y0 = r.top - dst.top + src.top;
					const auto width = r.width();
					const auto odd_x = (src_x & 1) != 0;
					thread_local std::vector<uint32_t> yuv_row_scratch;
					if (odd_x) yuv_row_scratch.resize(static_cast<size_t>(width) + 2);

					for (auto y = r.top; y < r.bottom; ++y)
					{
						const auto sy = src_y0 + (y - r.top);
						const auto* const y_row = y_base + static_cast<size_t>(sy) * yuv_stride;
						const auto* const c_row = c_base + static_cast<size_t>(sy >> 1) * yuv_stride;
						auto* const out = std::bit_cast<uint32_t*>(canvas.pixel(r.left, y));

						if (!odd_x)
						{
							if (p010)
							{
								kernels.p010_row(out, std::bit_cast<const uint16_t*>(y_row) + src_x,
								                 std::bit_cast<const uint16_t*>(c_row) + src_x, width, mat.m, norm);
							}
							else
							{
								kernels.nv12_row(out, y_row + src_x, c_row + src_x, width, mat.m, norm);
							}
						}
						else
						{
							const auto aligned_x = src_x - 1;
							const auto count = width + 1;
							if (p010)
							{
								kernels.p010_row(yuv_row_scratch.data(),
								                 std::bit_cast<const uint16_t*>(y_row) + aligned_x,
								                 std::bit_cast<const uint16_t*>(c_row) + aligned_x, count, mat.m, norm);
							}
							else
							{
								kernels.nv12_row(yuv_row_scratch.data(), y_row + aligned_x, c_row + aligned_x, count,
								                 mat.m, norm);
							}
							memcpy(out, yuv_row_scratch.data() + 1, static_cast<size_t>(width) * 4);
						}
					}

					return;
				}

				const std::scoped_lock lock(_texture_mutex);
				if (!t->ensure_bgra_locked()) return;
			}

			if (!core::is_valid(t->_surface)) return;

			const auto has_alpha = t->_surface->format() == core::pixel_format::bgra8;
			const auto src_dims = t->_surface->dimensions();
			const bool full_src = src.left <= 0 && src.top <= 0 && src.right >= src_dims.cx &&
			                      src.bottom >= src_dims.cy;
			const bool scaling = dst.width() != src.width() || dst.height() != src.height();
			const bool fully_visible = visible.intersection(dst) == dst;

			// Fast path: an opaque image/video scaled from its full source. Scale once with FFmpeg's SIMD
			// swscale to a display-sized surface, then a 1:1 copy - far faster than the scalar per-pixel
			// bilinear resample below. Keep this to wholly visible destinations: a magnified photo can have
			// a very large nominal destination, while direct sampling below only visits the clipped viewport.
			// Point sampling is excluded because swscale has no point filter here and would blur the
			// deliberately crisp source pixels of a heavily magnified image.
			if (render::make_surface_scaler && !has_alpha && full_src && scaling && fully_visible && alpha >= 0.999f &&
			    sampler != render::texture_sampler::point)
			{
				// The copy is made, and drawn from, one band at a time: another band could otherwise remake it under
				// this one's draw.
				const std::scoped_lock lock(_texture_mutex);
				const auto& scaled = t->display_scaled(dst.extent(), sampler == render::texture_sampler::bicubic);

				if (core::is_valid(scaled) && scaled->dimensions() == dst.extent())
				{
					canvas.blit_copy(*scaled, dst, alpha, false);
					return;
				}
			}

			canvas.blit_surface(*t->_surface, src, dst, alpha, sampler, has_alpha);
		}

		void draw_texture(const render::texture_ptr& t, const core::recti dst, const float alpha,
		                  const render::texture_sampler sampler)
		{
			if (!t) return;
			auto tt = render::resource_cast<software_texture, render::resource_backend::software>(t);
			const core::recti src(core::pointi(0, 0), t->dimensions());
			scene_command cmd;
			cmd.bounds = dst;
			cmd.op = cmd_kind::texture;
			cmd.kind = stage::image;
			cmd.aux = static_cast<uint8_t>(sampler);
			cmd.p.tex.src = src;
			cmd.p.tex.visible = _canvas._clip;
			cmd.p.tex.alpha = alpha;
			cmd.p.tex.tex_index = static_cast<uint32_t>(_scene_textures.size());
			_scene_textures.push_back(std::move(tt));
			_scene.push_back(cmd);
		}

		void draw_texture(const render::texture_ptr& t, const core::recti dst, const core::recti src, const float alpha,
		                  const render::texture_sampler sampler, const float /*radius*/)
		{
			if (!t) return;
			auto tt = render::resource_cast<software_texture, render::resource_backend::software>(t);
			scene_command cmd;
			cmd.bounds = dst;
			cmd.op = cmd_kind::texture;
			cmd.kind = stage::image;
			cmd.aux = static_cast<uint8_t>(sampler);
			cmd.p.tex.src = src;
			cmd.p.tex.visible = _canvas._clip;
			cmd.p.tex.alpha = alpha;
			cmd.p.tex.tex_index = static_cast<uint32_t>(_scene_textures.size());
			_scene_textures.push_back(std::move(tt));
			_scene.push_back(cmd);
		}

		static core::recti quad_bounds(const core::quadd& q)
		{
			core::recti bounds;
			for (auto i = 0; i < 4; ++i) bounds = bounds.make_union(span_bounds(q[i], q[(i + 1) % 4], 0.0));
			return bounds;
		}

		void draw_texture(const render::texture_ptr& t, const core::quadd& dst, const core::recti src,
		                  const float alpha, const render::texture_sampler sampler)
		{
			auto tt = render::resource_cast<software_texture, render::resource_backend::software>(t);
			const auto visible = _canvas._clip;
			record_custom(quad_bounds(dst),
			              [this, tt = std::move(tt), dst, src, alpha, sampler, visible](replay_state& state)
			{
				if (!tt) return;

				// A non-rotated / non-flipped quad is just a rectangle: take the faster rect path (which
				// includes direct YUV conversion and the swscale fast path for full-screen video).
				core::recti rect;
				if (quad_upright_rect(dst, rect))
				{
					draw_texture_impl(state.canvas, tt, rect, src, alpha, sampler, visible);
					return;
				}

				if (tt->_yuv)
				{
					const std::scoped_lock lock(_texture_mutex);
					if (!tt->ensure_bgra_locked()) return;
				}
				if (!core::is_valid(tt->_surface)) return;

				const auto has_alpha = tt->_surface->format() == core::pixel_format::bgra8;
				state.canvas.blit_quad(*tt->_surface, src, dst, alpha, sampler, has_alpha);
			}, stage::image);
		}

		void draw_texture(const render::texture_ptr& t, const core::quadd& dst, const core::recti src,
		                  const float alpha, const render::texture_sampler sampler,
		                  const render::texture_transform& transform)
		{
			auto tt = render::resource_cast<software_texture, render::resource_backend::software>(t);
			record_custom(quad_bounds(dst),
			              [this, tt = std::move(tt), dst, src, alpha, sampler, transform](replay_state& state)
			{
				if (!tt) return;
				if (tt->_yuv)
				{
					const std::scoped_lock lock(_texture_mutex);
					if (!tt->ensure_bgra_locked()) return;
				}
				if (!core::is_valid(tt->_surface)) return;
				const auto& source = tt->_wide ? *tt->_wide : *tt->_surface;
				state.canvas.blit_quad(source, src, dst, alpha, sampler, core::has_alpha(source.format()), &transform);
			}, stage::image);
		}

		// text ----------------------------------------------------------------------------------

		static void fill_text_bg(const render::software_canvas& canvas, const core::recti bounds, const core::color c,
		                         const int radius)
		{
			const auto edge = 0.83333f * (radius + 2);
			const auto grow = std::max(0, core::round(edge - radius));
			const auto r = core::round(edge);
			canvas.fill_rounded_rect(bounds.inflate(grow), c.emphasize(), std::max(0, r));
		}

		// The engine draws into the band's canvas, one string at a time whichever thread asks.
		template <typename Draw> void draw_text_in(replay_state& state, const core::recti bounds, Draw&& draw)
		{
			if (!_text || !state.canvas._clip.intersects(bounds)) return;
			const std::scoped_lock lock(_text_mutex);
			draw(state.canvas);
		}

		// Text the engine laid out as it was submitted: its glyphs blended into whichever band they reach, on any
		// thread, with nothing asked of the engine. False where the engine draws as each band replays instead: one
		// that cannot place glyphs, and text the damage misses - not laid out for nothing, yet there should a redraw
		// reach it.
		template <typename Place> bool record_placed_text(const core::recti bounds, Place&& place)
		{
			if (!_text) return false;

			if (bounds.intersects(_damage) && _placed.size() < UINT32_MAX / 2)
			{
				const auto first = static_cast<uint32_t>(_placed.size());
				const auto started = now_ns();
				const auto placed = place(_placed);
				_layout_ns += now_ns() - started;

				if (placed)
				{
					const auto last = static_cast<uint32_t>(_placed.size());
					if (first == last) return true;

					scene_command cmd;
					cmd.bounds = bounds;
					cmd.op = cmd_kind::placed_text;
					cmd.kind = stage::text;
					cmd.p.text.first = first;
					cmd.p.text.last = last;
					record_cmd(cmd);
					return true;
				}

				_placed.resize(first);
			}

			_engine_text = _engine_text.make_union(bounds);
			return false;
		}

		void draw_text(const std::string_view text, const core::recti bounds, const render::font_face font,
		               const render::text_style style, const core::color c, const core::color bg, const int pad1)
		{
			if (bounds.is_empty()) return;

			static const std::vector<render::text_highlight_t> none;
			const auto record_bg = [this, pad1](const core::recti r, const core::color col)
			{
				draw_rounded_rect(r, col, pad1);
			};
			if (record_placed_text(bounds, [&](render::placed_glyphs& glyphs)
			{ return _text->place_text(record_bg, text, none, bounds, font, style, c, bg, glyphs); }))
				return;

			record_custom(bounds,
			              [this, text = std::string(text), bounds, font, style, c, bg, pad1](replay_state& state)
			{
				draw_text_in(state, bounds, [&](render::software_canvas& canvas)
				{
					const auto bg_fn = [&canvas, pad1](const core::recti r, const core::color col)
					{
						fill_text_bg(canvas, r, col, pad1);
					};
					_text->draw_text(bg_fn, canvas, text, bounds, font, style, c, bg);
				});
			}, stage::text);
		}

		void draw_text(const std::string_view text, const std::span<const render::text_highlight_t> highlights,
		               const core::recti bounds, const render::font_face font, const render::text_style style,
		               const core::color clr, const core::color bg, const int pad1)
		{
			if (bounds.is_empty()) return;

			const auto record_bg = [this, pad1](const core::recti r, const core::color col)
			{
				draw_rounded_rect(r, col, pad1);
			};
			if (record_placed_text(bounds, [&](render::placed_glyphs& glyphs)
			{ return _text->place_text(record_bg, text, highlights, bounds, font, style, clr, bg, glyphs); }))
				return;

			record_custom(bounds,
			              [this, text = std::string(text),
			               highlights = std::vector<render::text_highlight_t>(highlights.begin(), highlights.end()),
			               bounds, font, style, clr, bg, pad1](replay_state& state)
			{
				draw_text_in(state, bounds, [&](render::software_canvas& canvas)
				{
					const auto bg_fn = [&canvas, pad1](const core::recti r, const core::color col)
					{
						fill_text_bg(canvas, r, col, pad1);
					};
					_text->draw_text(bg_fn, canvas, text, highlights, bounds, font, style, clr, bg);
				});
			},
			              stage::text);
		}

		void draw_text(const render::text_layout_ptr& tl, const core::recti bounds, const core::color clr,
		               const core::color bg, const int pad1)
		{
			core::assert_true(platform::is_ui_thread());
			if (!tl || bounds.is_empty()) return;

			const auto record_bg = [this, pad1](const core::recti r, const core::color col)
			{
				draw_rounded_rect(r, col, pad1);
			};
			if (record_placed_text(bounds, [&](render::placed_glyphs& glyphs)
			{ return _text->place_text(record_bg, tl, bounds, clr, bg, glyphs); }))
				return;

			record_custom(bounds, [this, tl, bounds, clr, bg, pad1](replay_state& state)
			{
				draw_text_in(state, bounds, [&](render::software_canvas& canvas)
				{
					const auto bg_fn = [&canvas, pad1](const core::recti r, const core::color col)
					{
						fill_text_bg(canvas, r, col, pad1);
					};
					_text->draw_text(bg_fn, canvas, tl, bounds, clr, bg);
				});
			}, stage::text);
		}

		core::sizei measure_text(const std::string_view text, const render::font_face font,
		                         const render::text_style style, const int width, const int height)
		{
			return _text ? _text->measure_text(text, font, style, width, height) : core::sizei{};
		}

		int text_line_height(const render::font_face font) { return _text ? _text->text_line_height(font) : 0; }

		int text_baseline(const render::font_face font) { return _text ? _text->text_baseline(font) : 0; }

		render::text_layout_ptr create_text_layout(const render::font_face font)
		{
			core::assert_true(platform::is_ui_thread());
			return _text ? _text->create_text_layout(font) : nullptr;
		}
	};

}

render::draw_context_device_ptr render::create_software_draw_context(render::software_text_engine_ptr text,
                                                                     render::software_present_target_ptr target,
                                                                     const int base_font_size)
{
	return make_draw_context_device(std::make_shared<software_draw_context>(std::move(text), std::move(target),
	                                                                        base_font_size),
	                                false);
}

void render::test_set_software_band_rows(const int rows)
{
	forced_band_rows.store(rows, std::memory_order_relaxed);
}

void render::test_set_software_threads(const int threads)
{
	forced_threads.store(threads, std::memory_order_relaxed);
}

namespace
{
	// A target that keeps its pixels and counts what the context asks of it, which is all
	// render::probe_software_present needs of a window.
	class counting_present_target final : public render::software_present_target
	{
	public:
		std::vector<uint8_t> _pixels;
		core::sizei _extent;
		int _allocations = 0;
		int _begun = 0;
		int _presents = 0;
		int _ended = 0;
		core::recti _presented;
		// The next buffer acquired is reported fresh, as a window surface the system recreated would be.
		bool _recreated = false;

		bool is_layered() const override { return false; }

		render::software_buffer acquire_buffer(const core::sizei extent) override
		{
			auto fresh = std::exchange(_recreated, false);

			if (_extent != extent)
			{
				_pixels.assign(static_cast<size_t>(extent.cx) * extent.cy * 4, 0);
				_extent = extent;
				++_allocations;
				fresh = true;
			}

			return {_pixels.data(), _extent, _extent.cx * 4, fresh};
		}

		void release_buffer() override
		{
			_pixels.clear();
			_extent = {};
		}

		bool begin_present() override
		{
			++_begun;
			return true;
		}

		void present(const core::recti region) override
		{
			++_presents;
			_presented = region;
		}

		void end_present(int) override { ++_ended; }

		bool pixel_is(const int x, const int y, const core::color c) const
		{
			const auto* const p = _pixels.data() + (static_cast<size_t>(y) * _extent.cx + x) * 4;
			return p[0] == render::to_byte(c.b) && p[1] == render::to_byte(c.g) && p[2] == render::to_byte(c.r) &&
			       p[3] == 255;
		}
	};
}

// What the context asks of its target, which only a real draw context can be asked. Whether the rasterizer may
// be clipped at all is render::probe_software_rasterizer.
render::software_present_probe render::probe_software_present()
{
	render::software_present_probe result;

	const auto target = std::make_shared<counting_present_target>();
	software_draw_context ctx(nullptr, target, render::default_font_size);

	// A dozen bands to a frame, so the one present is the context's doing and not for want of a second band.
	const auto bands_before = forced_band_rows.exchange(32);
	const core::scope_exit restore_bands([bands_before] { forced_band_rows = bands_before; });

	const auto red = core::color(1.0f, 0.0f, 0.0f, 1.0f);
	const auto green = core::color(0.0f, 1.0f, 0.0f, 1.0f);
	const auto blue = core::color(0.0f, 0.0f, 1.0f, 1.0f);

	// A frame that clears the whole client to c, of which only the damage is drawn.
	const auto frame = [&](const core::sizei client, const core::recti damage, const core::color c)
	{
		ctx.begin_draw(client, render::default_font_size, damage);
		ctx.clear(c);
		ctx.render({});
	};

	const auto reallocations = [&](const core::sizei client)
	{
		const auto before = target->_allocations;
		frame(client, {}, red);
		return target->_allocations - before;
	};

	constexpr auto q = buffer_quantum;

	// Wide enough that a context presenting a frame a piece at a time would present it more than once.
	const core::sizei started{600, 400};
	const core::recti damage(20, 20, 580, 380);
	frame(started, {}, red);
	const auto held = ctx._buffer.extent;
	target->_begun = target->_presents = target->_ended = 0;
	frame(started, damage, green);

	result.presents_begun = target->_begun;
	result.presents = target->_presents;
	result.presents_ended = target->_ended;
	result.presented_the_damage = target->_presented == damage;
	result.kept_pixels_outside_damage = target->pixel_is(damage.left, damage.top, green) &&
	                                    target->pixel_is(damage.right - 1, damage.bottom - 1, green) &&
	                                    target->pixel_is(damage.right, damage.top, red) &&
	                                    target->pixel_is(0, 0, red) &&
	                                    target->pixel_is(started.cx - 1, started.cy - 1, red);

	// A client just under the buffer fits it, and three quarters of it is still over half; one under half of it is
	// worth a smaller buffer, and one twice its size needs a larger.
	result.reallocations_growing_within_step = reallocations({held.cx - 1, held.cy - 1});
	result.reallocations_shrinking_a_little = reallocations({held.cx * 3 / 4, held.cy * 3 / 4});
	result.reallocations_shrinking_to_half = reallocations({held.cx / 2 - q, held.cy / 2 - q});

	const core::sizei grown{held.cx * 2, held.cy * 2};
	const core::recti client(0, 0, grown.cx, grown.cy);
	result.reallocations_growing_past_buffer = reallocations(grown);
	result.grown_client_pixels = client.area();
	result.grown_buffer_pixels = ctx._buffer.extent.cx * ctx._buffer.extent.cy;
	ctx._canvas._clip = client;
	result.grown_writable_pixels = ctx._canvas.clamp_to_clip(client).area();

	target->_recreated = true;
	target->_presents = 0;
	frame(grown, core::recti(8, 8, 16, 16), blue);
	result.repainted_client_into_fresh_buffer = target->_presents == 1 && target->_presented == client &&
	                                            target->pixel_is(0, 0, blue) &&
	                                            target->pixel_is(grown.cx - 1, grown.cy - 1, blue);

	return result;
}
