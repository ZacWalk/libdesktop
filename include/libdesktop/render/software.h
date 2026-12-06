// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The CPU rasterizer and the seam between it and whatever shows its pixels.
// software_canvas owns a BGRA buffer and a clip and knows how to fill, blend and sample into it;
// a present target owns only where that buffer comes from and where a finished frame goes. Windows
// presents through GDI, a port supplies its own, and a target that presents nothing is what makes
// a headless render possible.

#pragma once

#include "libdesktop/render/context.h"

#include <utility>

#include "libdesktop/core/simd.h"

namespace render
{
	//////////////////////////////////////////////////////////////////////////////////////////////
	// Pixel helpers - the software canvas is a top-down 32-bit BGRA buffer (straight alpha).
	//////////////////////////////////////////////////////////////////////////////////////////////

	inline uint8_t to_byte(const float f) noexcept
	{
		const auto i = static_cast<int>(f * 255.0f + 0.5f);
		return static_cast<uint8_t>(i < 0 ? 0 : (i > 255 ? 255 : i));
	}

	// Porter-Duff "over" of a straight-alpha source colour onto a BGRA pixel. When opaque is set
	// the destination is treated as fully opaque (the case for a surface presented by copy, where
	// the alpha channel is ignored). Treating the destination as opaque is essential: it makes
	// anti-aliased glyph edges and semi-transparent panel overlays composite against the real
	// background instead of an empty (alpha 0) canvas.
	inline void blend_over(uint8_t* p, const core::color& c, const float coverage, const bool opaque) noexcept
	{
		const auto sa = c.a * coverage;

		if (sa <= 0.0f) return;

		if (sa >= 1.0f)
		{
			p[0] = to_byte(c.b);
			p[1] = to_byte(c.g);
			p[2] = to_byte(c.r);
			p[3] = 255;
			return;
		}

		const auto da = opaque ? 1.0f : p[3] / 255.0f;
		const auto out_a = sa + da * (1.0f - sa);

		if (out_a <= 0.0001f)
		{
			p[0] = p[1] = p[2] = p[3] = 0;
			return;
		}

		const auto inv = da * (1.0f - sa);
		const auto out_b = (c.b * sa + (p[0] / 255.0f) * inv) / out_a;
		const auto out_g = (c.g * sa + (p[1] / 255.0f) * inv) / out_a;
		const auto out_r = (c.r * sa + (p[2] / 255.0f) * inv) / out_a;

		p[0] = to_byte(out_b);
		p[1] = to_byte(out_g);
		p[2] = to_byte(out_r);
		p[3] = opaque ? 255 : to_byte(out_a);
	}

	// Blend a straight-alpha BGRA source sample (0-255 components) onto a BGRA pixel.
	inline void blend_over_bgra(uint8_t* p, const int sb, const int sg, const int sr, const float sa,
	                            const bool opaque) noexcept
	{
		if (sa <= 0.0f) return;

		if (sa >= 1.0f)
		{
			p[0] = static_cast<uint8_t>(sb);
			p[1] = static_cast<uint8_t>(sg);
			p[2] = static_cast<uint8_t>(sr);
			p[3] = 255;
			return;
		}

		const auto da = opaque ? 1.0f : p[3] / 255.0f;
		const auto out_a = sa + da * (1.0f - sa);

		if (out_a <= 0.0001f)
		{
			p[0] = p[1] = p[2] = p[3] = 0;
			return;
		}

		const auto inv = da * (1.0f - sa);
		const auto out_b = (sb * sa + p[0] * inv) / out_a;
		const auto out_g = (sg * sa + p[1] * inv) / out_a;
		const auto out_r = (sr * sa + p[2] * inv) / out_a;

		p[0] = to_byte(out_b / 255.0f);
		p[1] = to_byte(out_g / 255.0f);
		p[2] = to_byte(out_r / 255.0f);
		p[3] = opaque ? 255 : to_byte(out_a);
	}

	// Linear interpolation between two colours, matching the vertex-colour interpolation the
	// hardware backend gets for free from the rasteriser.
	inline core::color lerp_color(const core::color& a, const core::color& b, const float t) noexcept
	{
		return {
			a.r + (b.r - a.r) * t,
			a.g + (b.g - a.g) * t,
			a.b + (b.b - a.b) * t,
			a.a + (b.a - a.a) * t,
		};
	}

	constexpr int tap_count(const texture_sampler sampler) noexcept
	{
		if (sampler == texture_sampler::point) return 1;
		return sampler == texture_sampler::bilinear ? 2 : 4;
	}

	// Footprint (byte offsets into the source, scaled by `step`) and filter weights for one source
	// coordinate. Offsets are clamped to the source extent, matching software_canvas::sample.
	inline void build_taps(const double s, const int limit, const int step, const int taps, int* offsets,
	                       float* weights) noexcept
	{
		if (taps == 1)
		{
			offsets[0] = std::clamp(static_cast<int>(std::floor(s + 0.5)), 0, limit - 1) * step;
			weights[0] = 1.0f;
			return;
		}

		const auto p0 = static_cast<int>(std::floor(s));
		const auto f = s - p0;

		if (taps == 2)
		{
			weights[0] = static_cast<float>(1.0 - f);
			weights[1] = static_cast<float>(f);
			offsets[0] = std::clamp(p0, 0, limit - 1) * step;
			offsets[1] = std::clamp(p0 + 1, 0, limit - 1) * step;
			return;
		}

		weights[0] = static_cast<float>(f * (-0.5 + f * (1.0 - 0.5 * f)));
		weights[1] = static_cast<float>(1.0 + f * f * (1.5 * f - 2.5));
		weights[2] = static_cast<float>(f * (0.5 + f * (2.0 - 1.5 * f)));
		weights[3] = static_cast<float>(f * f * (-0.5 + 0.5 * f));

		for (auto t = 0; t < 4; ++t)
		{
			offsets[t] = std::clamp(p0 + t - 1, 0, limit - 1) * step;
		}
	}

	//////////////////////////////////////////////////////////////////////////////////////////////
	// software_canvas - owns the BGRA buffer + clip, provides primitive rasterisation.
	//////////////////////////////////////////////////////////////////////////////////////////////

	// Every primitive derives its colour, coverage and source mapping from its own bounds and uses the clip only as a
	// write mask, so a clipped canvas draws exactly what the whole one does inside its clip. Onto an opaque canvas the
	// blends are integer arithmetic in the processor's widest vectors (software_kernels names them), within a level of
	// blend_over and the same bytes wherever a pixel lies.
	class software_canvas
	{
	public:
		struct sampled_pixel
		{
			int b;
			int g;
			int r;
			int a;
		};

		uint8_t* _bits = nullptr;
		int _stride = 0;
		// The allocation, not the window: callers pass window-space coordinates, and the buffer behind
		// _bits may be larger than the window, or a part of it.
		core::sizei _buffer_extent;
		// Window-space position of buffer pixel (0,0).
		core::pointi _origin;
		core::recti _clip;
		// When true the canvas is treated as fully opaque (a surface presented by copy).
		// When false (layered bubble popups) real per-pixel alpha is preserved.
		bool _opaque = true;

		software_canvas() = default;

		// Over the whole of a packed, top-down surface, keeping its alpha: how a picture of one's own - a bubble, a
		// chart - is rasterised to be drawn as a texture, the same pixels whichever backend then draws it.
		explicit software_canvas(core::surface& target) noexcept :
			_bits(target.pixels()), _stride(static_cast<int>(target.stride())), _buffer_extent(target.dimensions()),
			_clip(core::pointi(0, 0), target.dimensions()), _opaque(false)
		{
		}

		uint8_t* pixel(const int x, const int y) const noexcept
		{
			return _bits + static_cast<ptrdiff_t>(y - _origin.y) * _stride + static_cast<ptrdiff_t>(x - _origin.x) * 4;
		}

		// The buffer in window space. Every write is clamped to it, so it is the bounds check on the
		// allocation - deriving it from the same fields pixel() uses is what stops the two drifting.
		core::recti buffer_bounds() const noexcept
		{
			return {_origin.x, _origin.y, _origin.x + _buffer_extent.cx, _origin.y + _buffer_extent.cy};
		}

		core::recti clamp_to_clip(const core::recti r) const noexcept
		{
			return r.intersection(_clip).intersection(buffer_bounds());
		}

		// A packed surface's pixel at a source position, clamped to its edges, through the sampler.
		static sampled_pixel sample(const uint8_t* pixels, int stride, int width, int height, double x, double y,
		                            texture_sampler sampler) noexcept;

		struct sampled_wide_pixel
		{
			float r;
			float g;
			float b;
			float a;
		};

		// sample() for a wide surface - four 16-bit channels, red first - with the same filters, answered 0 to 1
		// and unrounded.
		static sampled_wide_pixel sample_wide(const uint8_t* pixels, int stride, int width, int height, double x,
		                                      double y, texture_sampler sampler) noexcept;

		// Unconditional write of the clipped region: unlike fill_rect this ignores source alpha and
		// stamps the destination, which is what a render-target clear means.
		void clear(core::color c) const;

		void fill_rect(core::recti bounds, core::color c) const;

		// Matches the hardware backend's audio visualizer bars, each a four-triangle fan from the
		// centre vertex: the centre carries c_centre and all four corners c_corner, so the colour the
		// rasteriser interpolates at a point is lerp(c_centre, c_corner, max(|dx|/hw, |dy|/hh)).
		// Each row is split into a constant middle span (where the vertical term dominates) and a
		// horizontal ramp either side, so most of a large fill is still a straight run.
		void fill_rect_gradient(core::recti bounds, core::color c_centre, core::color c_corner) const;

		// Matches the hardware backend, which fills the border ring with four mitred trapezoids that
		// interpolate c_outside on the outer edge to c_inside on the inner edge. Deciding which
		// trapezoid a pixel falls in by the 45-degree mitres is the same as taking the smallest of
		// the four normalised edge distances, which is also the interpolation factor.
		void fill_border_gradient(core::recti inside, core::recti outside, core::color c_inside,
		                          core::color c_outside) const;

		// A soft shadow in the width-pixel band just inside bounds: black, alpha against the rectangle the band
		// encloses and nothing at bounds, falling away as (1 - d^2)^3 of the distance d past that rectangle in band
		// widths, so round at the corners. The enclosed rectangle is left alone for whatever casts the shadow, so an
		// object's shadow is drawn in its bounds inflated by the width.
		void fill_shadow(core::recti bounds, int width, float alpha) const;

		void fill_rounded_rect(core::recti bounds, core::color c, int radius) const;

		// Fills the union of closed contours - their points one after another, each contour ending at an index
		// in ends - by the non-zero rule. Smooth covers each pixel by how much of it is inside, sampling sixteen
		// lines a row and each exactly across; crisp fills the pixels whose centres are inside, a centre on a
		// left or top edge counting as inside. Every value comes from the contours, so a clipped canvas draws
		// exactly what the whole one would inside its clip.
		void fill_contours(std::span<const core::pointd> points, std::span<const uint32_t> ends, const paint& fill,
		                   bool smooth) const;

		// Fill a triangle (used for the bubble pointer).
		void fill_triangle(core::pointd a, core::pointd b, core::pointd c, core::color clr) const;

		// A small fixed supersample keeps one-pixel strokes and ellipse edges smooth while making the
		// result independent of the clip that happens to contain them.
		static double distance_to_segment_sq(const double px, const double py, const core::pointd a,
		                                     const core::pointd b) noexcept
		{
			const auto dx = b.X - a.X;
			const auto dy = b.Y - a.Y;
			const auto length_sq = dx * dx + dy * dy;
			const auto t = length_sq > 0.0 ? std::clamp(((px - a.X) * dx + (py - a.Y) * dy) / length_sq, 0.0, 1.0)
			                               : 0.0;
			const auto x = a.X + t * dx;
			const auto y = a.Y + t * dy;
			const auto ox = px - x;
			const auto oy = py - y;
			return ox * ox + oy * oy;
		}

		// The pixels of row y that a stroke of this radius along a-b can reach: the segment, clipped to the rows
		// its radius reaches from the row, widened by the radius and a pixel. False when it reaches none of them.
		static bool stroke_reach(core::pointd a, core::pointd b, double radius, int y, int& left, int& right) noexcept;

		void draw_line(core::pointd a, core::pointd b, core::color c, double width = 1.0) const;
		void draw_polyline(std::span<const core::pointd> points, core::color c, double width = 1.0) const;
		void fill_ellipse(core::recti bounds, core::color c) const;
		void draw_ellipse(core::recti bounds, core::color c, double width = 1.0) const;

		// Blend an 8-bit alpha coverage bitmap using colour clr. Takes the bitmap rather than a glyph
		// type: what produced the coverage is the text layer's business, and the text layer is the
		// half of this backend that is still per-platform.
		void blend_glyph(int px, int py, const uint8_t* coverage, core::sizei extent, core::color clr) const;

		// Blit (with scaling) a BGRA source surface region into a destination rect. Filtered separably - each
		// source row across, then the rows down - so an enlargement filters each source row once; a draw at the
		// source's own size is a copy.
		void blit_surface(const core::surface& src, core::recti src_rect, core::recti dst_rect, float alpha,
		                  texture_sampler sampler, bool has_alpha) const;

		// 1:1 copy of a source surface (already at destination size) into dst_rect, honouring the clip.
		// The opaque case is a per-row memcpy - the fast tail after swscale has scaled the source to the
		// destination size (see software_texture::display_scaled).
		void blit_copy(const core::surface& src, core::recti dst_rect, float alpha, bool has_alpha) const;

		// rotated / transformed images (e.g. the edit view). The transforms in use (rotate / scale /
		// translate) are affine, so the quad is a parallelogram and dest->source is an exact linear map.
		// A wide source is sampled at its own precision.
		void blit_quad(const core::surface& src, core::recti src_rect, const core::quadd& q, float alpha,
		               texture_sampler sampler, bool has_alpha, const texture_transform* transform = nullptr) const;

	private:
		// Rows of 1:1 source pixels from src_row onward, as blit_copy draws them.
		void copy_rows(const uint8_t* src_row, size_t src_stride, core::recti r, float alpha, bool has_alpha) const;
	};

	// The pixel kernels the software renderer runs on this processor: "AVX2", "SSE2", "NEON" or "plain".
	std::string_view software_kernels();

	//////////////////////////////////////////////////////////////////////////////////////////////
	// The present seam - where the buffer comes from, and where a finished frame goes.
	//////////////////////////////////////////////////////////////////////////////////////////////

	// A top-down 32-bit BGRA view onto memory the target owns. Null bits means the frame has
	// nowhere to go, which is a dropped frame rather than an error.
	struct software_buffer
	{
		uint8_t* bits = nullptr;
		core::sizei extent;
		int stride = 0;
		// Set by the call that replaced what the context last drew on - a new allocation, one made again
		// at another size, a window surface the system recreated. Its pixels are not the previous frame's,
		// so the next render repaints the whole client, whatever damage it was asked for.
		bool fresh = false;
	};

	class software_present_target
	{
	public:
		virtual ~software_present_target() = default;

		// A shell-composited surface keeps real per-pixel alpha and is presented whole, so its buffer
		// is exactly the size of the window.
		virtual bool is_layered() const = 0;

		// The buffer the whole client is drawn into, which keeps its pixels from one frame to the next, so
		// a partial repaint writes only its damage. extent is the client, rounded up to a step unless the
		// target is layered, and a target may answer with another - a window surface is the window's own
		// size, and one already held may be larger. The context follows the extent and stride it is given.
		// Idempotent for an extent already held: the rasterizer asks every frame.
		virtual software_buffer acquire_buffer(core::sizei extent) = 0;
		virtual void release_buffer() = 0;

		// False drops the frame. The destination was unavailable, which is not the same as the
		// drawing being wrong, so nothing is rasterised and nothing is reported.
		virtual bool begin_present() = 0;
		// Shows region, in client pixels, of what has been drawn: once a frame, between begin_present and
		// end_present. A target may hold the region until end_present, so a frame appears whole.
		virtual void present(core::recti region) = 0;
		virtual void end_present(int layer_alpha) = 0;
	};

	using software_present_target_ptr = std::shared_ptr<software_present_target>;

	// Keeps the pixels and shows them to nobody. This is what a render with no window targets, and
	// it is the whole of the seam a port has to satisfy before it has a window at all.
	software_present_target_ptr create_memory_present_target();

	//////////////////////////////////////////////////////////////////////////////////////////////
	// The text seam - what the software draw context asks of the platform's text stack. The
	// context records draws and replays them a band of the region being repainted at a time, so an
	// engine rasterises into the canvas it is handed and treats the canvas clip as a write mask, as
	// every primitive does. DirectWrite answers on Windows and Pango on Linux.
	//////////////////////////////////////////////////////////////////////////////////////////////

	// A glyph's coverage as a text engine rasterised it: a byte a pixel, rows packed. Shared, so a draw laid out for
	// replay keeps what it blends even after the engine's cache lets it go.
	struct glyph_bitmap
	{
		std::vector<uint8_t> coverage;
		core::sizei extent;
	};

	using glyph_bitmap_ptr = std::shared_ptr<const glyph_bitmap>;

	// A glyph a text draw blends: its coverage, where the coverage's top-left corner goes, and in what colour.
	struct placed_glyph
	{
		glyph_bitmap_ptr bitmap;
		core::pointi at;
		core::color color;
	};

	using placed_glyphs = std::vector<placed_glyph>;

	using text_bg_fn = core::function_ref<void(core::recti, core::color)>;

	namespace detail
	{
		struct text_engine_ops
		{
			void (*destroy)(void*) noexcept = nullptr;
			void (*base_font_size)(void*, int) = nullptr;
			core::sizei (*measure_text)(void*, std::string_view, render::font_face, render::text_style, int,
			                            int) = nullptr;
			int (*text_line_height)(void*, render::font_face) = nullptr;
			int (*text_baseline)(void*, render::font_face) = nullptr;
			text_layout_ptr (*create_text_layout)(void*, render::font_face) = nullptr;
			void (*draw_text_plain)(void*, text_bg_fn, software_canvas&, std::string_view, core::recti,
			                        render::font_face, render::text_style, core::color, core::color) = nullptr;
			void (*draw_text_hi)(void*, text_bg_fn, software_canvas&, std::string_view,
			                     std::span<const text_highlight_t>, core::recti, render::font_face, render::text_style,
			                     core::color, core::color) = nullptr;
			void (*draw_text_layout)(void*, text_bg_fn, software_canvas&, const text_layout_ptr&, core::recti,
			                         core::color, core::color) = nullptr;
			bool (*place_text_hi)(void*, text_bg_fn, std::string_view, std::span<const text_highlight_t>, core::recti,
			                      render::font_face, render::text_style, core::color, core::color,
			                      placed_glyphs&) = nullptr;
			bool (*place_text_layout)(void*, text_bg_fn, const text_layout_ptr&, core::recti, core::color, core::color,
			                          placed_glyphs&) = nullptr;
			bool (*any_thread)(const void*) = nullptr;
		};
	}

	// Non-virtual handle to a platform text engine (DirectWrite on Windows, Pango on Linux, CoreText on macOS) or
	// test recorder, bound at compile time via make_software_text_engine.
	class software_text_engine final
	{
	public:
		software_text_engine(void* state, const detail::text_engine_ops* ops) noexcept : _state(state), _ops(ops) {}
		~software_text_engine()
		{
			if (_state && _ops && _ops->destroy) _ops->destroy(_state);
		}
		software_text_engine(const software_text_engine&) = delete;
		software_text_engine& operator=(const software_text_engine&) = delete;

		// Named faces are sized relative to this, and a change drops whatever was made for the old size;
		// custom descriptors carry their own pixel size.
		void base_font_size(const int size) { _ops->base_font_size(_state, size); }

		core::sizei measure_text(const std::string_view text, const render::font_face font,
		                         const render::text_style style, const int cx, const int cy)
		{
			return _ops->measure_text(_state, text, font, style, cx, cy);
		}
		int text_line_height(const render::font_face font) { return _ops->text_line_height(_state, font); }
		// As measure_context::text_baseline: the face's ascent, with any line gap, in pixels.
		int text_baseline(const render::font_face font) { return _ops->text_baseline(_state, font); }
		text_layout_ptr create_text_layout(const render::font_face font)
		{
			return _ops->create_text_layout(_state, font);
		}

		// draw_bg paints a rounded background box behind the text when bg is visible; glyphs go straight into canvas.
		void draw_text(const text_bg_fn draw_bg, software_canvas& canvas, const std::string_view text,
		               const core::recti bounds, const render::font_face font, const render::text_style style,
		               const core::color c, const core::color bg)
		{
			_ops->draw_text_plain(_state, draw_bg, canvas, text, bounds, font, style, c, bg);
		}
		void draw_text(const text_bg_fn draw_bg, software_canvas& canvas, const std::string_view text,
		               const std::span<const text_highlight_t> highlights, const core::recti bounds,
		               const render::font_face font, const render::text_style style, const core::color c,
		               const core::color bg)
		{
			_ops->draw_text_hi(_state, draw_bg, canvas, text, highlights, bounds, font, style, c, bg);
		}
		void draw_text(const text_bg_fn draw_bg, software_canvas& canvas, const text_layout_ptr& layout,
		               const core::recti bounds, const core::color c, const core::color bg)
		{
			_ops->draw_text_layout(_state, draw_bg, canvas, layout, bounds, c, bg);
		}

		// What draw_text would blend, laid out as the draw is submitted: the glyphs placed and coloured, appended to
		// glyphs, and any box behind them emitted through draw_bg, so a frame's bands blend the glyphs on any thread
		// with no call into the engine. False, having appended nothing, where the engine only draws through draw_text.
		bool place_text(const text_bg_fn draw_bg, const std::string_view text,
		                const std::span<const text_highlight_t> highlights, const core::recti bounds,
		                const render::font_face font, const render::text_style style, const core::color c,
		                const core::color bg, placed_glyphs& glyphs)
		{
			return _ops->place_text_hi
			           ? _ops->place_text_hi(_state, draw_bg, text, highlights, bounds, font, style, c, bg, glyphs)
			           : false;
		}

		bool place_text(const text_bg_fn draw_bg, const text_layout_ptr& layout, const core::recti bounds,
		                const core::color c, const core::color bg, placed_glyphs& glyphs)
		{
			return _ops->place_text_layout ? _ops->place_text_layout(_state, draw_bg, layout, bounds, c, bg, glyphs)
			                               : false;
		}

		// True when the engine may draw on threads other than the one that made it, one draw at a time - the
		// context then replays a large frame's bands on several threads, a lock around each draw_text. False keeps
		// every band on the thread rendering the frame wherever the scene draws text it could not place.
		bool any_thread() const { return _ops->any_thread ? _ops->any_thread(_state) : false; }

	private:
		void* _state = nullptr;
		const detail::text_engine_ops* _ops = nullptr;
	};

	using software_text_engine_ptr = std::unique_ptr<software_text_engine>;

	// Binds any concrete text-engine implementation into a non-virtual software_text_engine at compile time.
	// Optional place_text and any_thread methods are detected via requires expressions.
	template <class Engine, class... Args> software_text_engine_ptr make_software_text_engine(Args&&... args)
	{
		static constexpr detail::text_engine_ops ops = []() consteval
		{
			detail::text_engine_ops t{};
			t.destroy = [](void* p) noexcept
			{
				delete static_cast<Engine*>(p);
			};
			t.base_font_size = [](void* p, int s)
			{
				static_cast<Engine*>(p)->base_font_size(s);
			};
			t.measure_text =
				[](void* p, std::string_view text, render::font_face font, render::text_style style, int cx, int cy)
			{
				return static_cast<Engine*>(p)->measure_text(text, font, style, cx, cy);
			};
			t.text_line_height = [](void* p, render::font_face font)
			{
				return static_cast<Engine*>(p)->text_line_height(font);
			};
			t.text_baseline = [](void* p, render::font_face font)
			{
				return static_cast<Engine*>(p)->text_baseline(font);
			};
			t.create_text_layout = [](void* p, render::font_face font)
			{
				return static_cast<Engine*>(p)->create_text_layout(font);
			};
			t.draw_text_plain = [](void* p, text_bg_fn draw_bg, software_canvas& canvas, std::string_view text,
			                       core::recti bounds, render::font_face font, render::text_style style, core::color c,
			                       core::color bg)
			{
				static_cast<Engine*>(p)->draw_text(draw_bg, canvas, text, bounds, font, style, c, bg);
			};
			t.draw_text_hi = [](void* p, text_bg_fn draw_bg, software_canvas& canvas, std::string_view text,
			                    std::span<const text_highlight_t> hi, core::recti bounds, render::font_face font,
			                    render::text_style style, core::color c, core::color bg)
			{
				static_cast<Engine*>(p)->draw_text(draw_bg, canvas, text, hi, bounds, font, style, c, bg);
			};
			t.draw_text_layout = [](void* p, text_bg_fn draw_bg, software_canvas& canvas, const text_layout_ptr& layout,
			                        core::recti bounds, core::color c, core::color bg)
			{
				static_cast<Engine*>(p)->draw_text(draw_bg, canvas, layout, bounds, c, bg);
			};
			if constexpr (requires(Engine& e, text_bg_fn draw_bg, std::string_view text,
			                       std::span<const text_highlight_t> hi, core::recti bounds, render::font_face font,
			                       render::text_style style, core::color c, core::color bg, placed_glyphs& glyphs) {
							  e.place_text(draw_bg, text, hi, bounds, font, style, c, bg, glyphs);
						  })
			{
				t.place_text_hi = [](void* p, text_bg_fn draw_bg, std::string_view text,
				                     std::span<const text_highlight_t> hi, core::recti bounds, render::font_face font,
				                     render::text_style style, core::color c, core::color bg, placed_glyphs& glyphs)
				{
					return static_cast<Engine*>(p)->place_text(draw_bg, text, hi, bounds, font, style, c, bg, glyphs);
				};
			}
			if constexpr (requires(Engine& e, text_bg_fn draw_bg, const text_layout_ptr& layout, core::recti bounds,
			                       core::color c, core::color bg,
			                       placed_glyphs& glyphs) { e.place_text(draw_bg, layout, bounds, c, bg, glyphs); })
			{
				t.place_text_layout = [](void* p, text_bg_fn draw_bg, const text_layout_ptr& layout, core::recti bounds,
				                         core::color c, core::color bg, placed_glyphs& glyphs)
				{
					return static_cast<Engine*>(p)->place_text(draw_bg, layout, bounds, c, bg, glyphs);
				};
			}
			if constexpr (requires(const Engine& e) { e.any_thread(); })
			{
				t.any_thread = [](const void* p)
				{
					return static_cast<const Engine*>(p)->any_thread();
				};
			}
			return t;
		}();
		return std::make_unique<software_text_engine>(new Engine(std::forward<Args>(args)...), &ops);
	}

	// The platform's own text engine at a base font size, standing alone: what the window layer gives
	// each software context, and what a test measures text with. Null when there is no text stack.
	software_text_engine_ptr create_text_engine(int base_font_size);

	// The CPU draw context: records the scene, then replays it into the target's window-sized buffer a cache-sized
	// band of rows at a time, each clipped to the damage, and presents that region once when every band is drawn.
	// Text goes through the engine, which may be null where nothing draws text.
	draw_context_device_ptr create_software_draw_context(software_text_engine_ptr text,
	                                                     software_present_target_ptr target, int base_font_size);

	// Test seam: the rows of the buffer a frame is replayed in at a time, in place of the cache-sized default; zero
	// restores the default.
	void test_set_software_band_rows(int rows);

	// Test seam: the threads a frame's bands are replayed on, the rendering thread included and however small the
	// frame, in place of the default - half the processor's, up to eight, or LIBDESKTOP_RENDER_THREADS - for a frame
	// of at least 512x512 pixels; zero restores the default.
	void test_set_software_threads(int threads);

	// Draws directly into a caller-owned BGRA surface, including software text.
	draw_context_device_ptr create_surface_context(const core::surface_ptr& target);

	//////////////////////////////////////////////////////////////////////////////////////////////
	// The rasterizer probe. A partial repaint is sound only while every primitive derives its colour,
	// coverage and source mapping from its own bounds and treats the clip purely as a write mask, so
	// this draws one representative scene whole and again tile by tile, each tile a clip of its own,
	// and compares the two. It is also the backend's only content-independent artifact: `samples` is
	// a fixed spread of pixels from the whole-surface rendering, which is what a second platform's
	// rasterizer has to agree with.
	//////////////////////////////////////////////////////////////////////////////////////////////

	constexpr int rasterizer_sample_count = 24;

	struct rasterizer_probe
	{
		int painted_pixels = 0;    // pixels the scene changed from the initial fill
		int mismatched_pixels = 0; // pixels where the tiled result differs from the untiled one
		int tiles = 0;             // tiles the scene was rasterised in
		// Evenly spaced pixels of the whole-surface rendering, packed BGRA. Sampled rather than
		// hashed because the rasterizer is float arithmetic that an optimiser may reassociate, so an
		// exact digest differs between two builds of one compiler and says nothing about portability.
		std::array<uint32_t, rasterizer_sample_count> samples{};
	};

	rasterizer_probe probe_software_rasterizer();
}
