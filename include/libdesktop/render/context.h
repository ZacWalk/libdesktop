// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Draw and measure contexts, textures, text layout, and render hooks.

#pragma once

#include "libdesktop/platform.h"
#include "libdesktop/render/color_adjust.h"
#include "libdesktop/render/paint.h"
#include "libdesktop/render/text_highlights.h"

#include <utility>

namespace render
{
	// Whether fades run, or each change takes its end at once: what the renderer can afford - the GPU's, not the
	// CPU's - which sets it as it starts, and what a test asks for.
	bool animations_enabled();
	void enable_animations(bool enabled);

	// The text size the scale factor is reckoned from: an application that sets a larger base size scales
	// its whole interface up with it.
	constexpr int default_font_size = 16;
	static constexpr int default_ticks_per_second = 5;

	struct screen_units
	{
		int n;

		int operator*(const double scale) const noexcept { return core::round(n * scale * 10.0); }
	};

	// The widths a form's columns of labels and values align to, shared by its rows as they are measured
	// and drawn.
	struct column_widths
	{
		int c1 = 0;
		int c2 = 0;
		int c3 = 0;
	};
	// What a backend needs to invert a destination pixel back onto the sphere. Packed to the layout
	// pano_project.hlsli declares, and built by panorama_shader_params in ui_panorama.h so the
	// software rasteriser and the shader are handed the same camera.
	struct panorama_params
	{
		float yaw = 0.0f;
		float pitch = 0.0f;
		float tan_half_fov = 0.0f;
		float aspect = 1.0f;

		float longitude_left = 0.0f;
		float u_scale = 1.0f;
		float latitude_top = 0.0f;
		float v_scale = 1.0f;

		// Decides the addressing mode, not the arithmetic: only the blend at the join reads across it.
		bool wraps = false;
	};
	struct color_style
	{
		core::color32 background = 0;
		core::color32 foreground = 0;
		core::color32 selected = 0;

		float alpha = 1.0f;
		float overlay_alpha = 1.0f;
		float bg_alpha = 0.22f;
	};

	enum class font_face : int
	{
		code = 1,
		dialog,
		title,
		mega,
		icons,
		small_icons
	};

	enum class text_style
	{
		none,
		single_line,
		single_line_center,
		single_line_far,
		multiline,
		multiline_center
	};

	enum class texture_sampler
	{
		point,
		bilinear,
		bicubic,
	};

	constexpr std::string_view to_string(const texture_sampler sampler)
	{
		switch (sampler)
		{
		case texture_sampler::point: return "point";
		case texture_sampler::bicubic: return "bicubic";
		case texture_sampler::bilinear: return "bilinear";
		default: break;
		}

		return "?";
	}

	enum class texture_update_result
	{
		tex_created,
		tex_updated,
		failed
	};

	// Identifies which native GPU surface format video_picture::texture holds so each renderer backend can safely
	// bind zero-copy hardware decode frames (Direct3D 11 texture array slice on Windows, CVPixelBufferRef from
	// VideoToolbox on macOS, or DMA-BUF on Linux) without assuming a single OS handle shape.
	enum class video_handle_kind : uint8_t
	{
		none,
		d3d11_texture2d,
		cv_pixel_buffer,
		dmabuf,
	};

	// What a renderer needs to present a video frame: its size, orientation, colour and HDR mapping and -
	// while the decoder still holds the picture on the GPU - the texture it is in and the lock the decode
	// device takes around any use of it. On Windows the texture is an ID3D11Texture2D array and index the
	// slice of it; on macOS texture is a CVPixelBufferRef; texture is null for a picture in system memory.
	struct video_picture
	{
		int width = 0;
		int height = 0;
		core::orientation orientation = core::orientation::top_left;
		core::color_space color_space = core::color_space::rec601_limited;
		core::chroma_siting chroma_siting = core::chroma_siting::center;
		core::tone_map_lut_ptr tone_map;
		video_handle_kind handle_kind = video_handle_kind::none;
		void* texture = nullptr;
		uintptr_t index = 0;
		void (*lock)(void* context) = nullptr;
		void (*unlock)(void* context) = nullptr;
		void* lock_context = nullptr;

		[[nodiscard]] bool has_d3d11_texture() const noexcept
		{
			return texture != nullptr &&
			       (handle_kind == video_handle_kind::d3d11_texture2d || handle_kind == video_handle_kind::none);
		}
	};

	// A decoded video frame, as the application hands one to a texture.
	class video_frame
	{
	public:
		virtual ~video_frame() = default;

		// The picture the decode thread converted for upload, or null while the frame still holds the
		// decoder's own buffers.
		virtual core::const_surface_ptr prepared_surface() const = 0;
		virtual video_picture picture() const = 0;
		// Asked by a renderer that cannot share the decoder's hardware pictures, so from then on the
		// decode thread downloads and converts them.
		virtual void request_cpu_frames() const = 0;
	};

	using video_frame_ptr = std::shared_ptr<const video_frame>;

	// Scales and converts pixels with the application's scaler - FFmpeg's swscale, say - which
	// keeps state from one call to the next, so a texture holds one. make_surface_scaler makes them.
	class surface_scaler
	{
	public:
		virtual ~surface_scaler() = default;

		// A packed surface scaled to dimensions_out.
		virtual bool scale_surface(const core::const_surface_ptr& surface_in, core::surface_ptr& surface_out,
		                           core::sizei dimensions_out, bool high_quality = true) = 0;
		// NV12 or P010 planes converted to packed BGRA at their own size.
		virtual bool convert_yuv_surface(const core::surface& surface_in, const core::surface_ptr& surface_out) = 0;
		// A video frame converted to packed BGRA, a hardware picture downloaded first.
		virtual bool scale_surface(const video_frame& frame, const core::surface_ptr& surface_out) = 0;
	};

	// Identifies which backend created a render resource so replay loops downcast via a 1-byte tag check
	// instead of RTTI dynamic_pointer_cast.
	enum class resource_backend : uint8_t
	{
		custom,
		d3d11,
		software,
		dwrite,
		pango,
		coretext,
		metal,
		recording,
	};

	template <class Derived, resource_backend Kind, class Base>
	[[nodiscard]] Derived* resource_cast(Base* const base) noexcept
	{
		return base && base->backend() == Kind ? static_cast<Derived*>(base) : nullptr;
	}

	template <class Derived, resource_backend Kind, class Base>
	[[nodiscard]] const Derived* resource_cast(const Base* const base) noexcept
	{
		return base && base->backend() == Kind ? static_cast<const Derived*>(base) : nullptr;
	}

	template <class Derived, resource_backend Kind, class Base>
	[[nodiscard]] std::shared_ptr<Derived> resource_cast(const std::shared_ptr<Base>& base) noexcept
	{
		return base && base->backend() == Kind ? std::static_pointer_cast<Derived>(base) : nullptr;
	}

	class texture
	{
	protected:
		resource_backend _backend = resource_backend::custom;
		core::sizei _dimensions;
		core::sizei _src_extent;
		core::pixel_format _format = core::pixel_format::none;
		core::orientation _orientation = core::orientation::top_left;
		core::color_space _cs = core::color_space::rec601_limited;
		core::chroma_siting _chroma = core::chroma_siting::center;

		explicit texture(const resource_backend backend = resource_backend::custom) noexcept : _backend(backend) {}

	public:
		virtual ~texture() = default;

		[[nodiscard]] resource_backend backend() const noexcept { return _backend; }

		const core::sizei dimensions() const { return _dimensions; }

		core::pixel_format format() const { return _format; }

		core::orientation orientation() const { return _orientation; }

		core::color_space color_space() const { return _cs; }

		core::chroma_siting chroma() const { return _chroma; }

		bool has_alpha() const { return core::has_alpha(_format); }

		core::sizei source_extent() const { return _src_extent.is_empty() ? _dimensions : _src_extent; }

		virtual texture_update_result update(const video_frame_ptr& frame) = 0;
		virtual texture_update_result update(const core::const_surface_ptr& surface) = 0;
		virtual texture_update_result update(core::sizei dims, core::pixel_format format, core::orientation orientation,
		                                     const uint8_t* pixels, size_t stride, size_t buffer_size) = 0;

		// Uploads with a full mip chain, for a source that will be minified a long way - a projected
		// panorama samples thousands of pixels of sphere into one viewport. Separate from update()
		// because every other texture in the app is drawn at or near its own size and would pay for a
		// chain it never reads. A backend with no answer refuses, and the caller rasterises instead.
		virtual texture_update_result update_mipped(const core::const_surface_ptr& /*surface*/)
		{
			return texture_update_result::failed;
		}

		virtual bool is_valid() const = 0;
	};

	class text_layout
	{
	protected:
		resource_backend _backend = resource_backend::custom;

		explicit text_layout(const resource_backend backend = resource_backend::custom) noexcept : _backend(backend) {}

	public:
		virtual ~text_layout() = default;
		[[nodiscard]] resource_backend backend() const noexcept { return _backend; }
		virtual void update(std::string_view text, render::text_style style) = 0;
		virtual core::sizei measure_text(int cx, int cy = 1000) = 0;
		virtual std::vector<int> offset_xs(std::span<const size_t> utf8_offsets, int cx, int cy = 1000) = 0;
		std::vector<int> offset_xs(const std::initializer_list<size_t> utf8_offsets, const int cx, const int cy = 1000)
		{
			return offset_xs(std::span<const size_t>(utf8_offsets.begin(), utf8_offsets.size()), cx, cy);
		}
	};

	// A rectangle vertices fill with one colour, flat or raised.
	struct vertex_rect
	{
		core::recti bounds;
		core::color fill;
	};

	// A polygon a vertices object draws: an outline, read during the update and not kept, and its style.
	struct vertex_polygon
	{
		std::span<const core::pointd> outline;
		polygon_style style;
	};

	// Geometry a scene draws by reference, so an owner can change it and re-present the scene with
	// redraw() rather than recording the scene again. Each update replaces what the last one drew.
	class vertices
	{
	protected:
		resource_backend _backend = resource_backend::custom;
		// Origin applied when created inside an offset draw_context (e.g. a pane), eliminating wrapper allocations
		// and runtime dynamic_pointer_cast unwrapping.
		core::pointi _origin;

		explicit vertices(const resource_backend backend = resource_backend::custom) noexcept : _backend(backend) {}

	public:
		virtual ~vertices() = default;
		[[nodiscard]] resource_backend backend() const noexcept { return _backend; }
		void set_origin(const core::pointi origin) noexcept { _origin = origin; }
		[[nodiscard]] core::pointi origin() const noexcept { return _origin; }
		// Bars, drawn in order, each set off the wall by its shadow. The software renderer draws the classic bars:
		// raised over a soft shadow and brightening toward their centres. Direct3D draws each as a rounded block of
		// coloured glass, a little narrower than its rect - flat-faced, bevelled and lit from the upper left - whose
		// soft shadow falls down and to the right, tinted with its colour: the backends' one deliberate difference.
		// The hardware backend draws up to 1,024.
		virtual void update_bars(std::span<const vertex_rect> bars) = 0;
		// Flat rectangles, drawn in order. The hardware backend draws up to 16,384 of them.
		virtual void update_rects(std::span<const vertex_rect> rects) = 0;
		// Polygons, drawn in order as draw_polygon draws them.
		virtual void update_polygons(std::span<const vertex_polygon> polygons) = 0;
	};

	using texture_ptr = std::shared_ptr<texture>;
	using vertices_ptr = std::shared_ptr<vertices>;
	using text_layout_ptr = std::shared_ptr<text_layout>;

	class measure_context;
	class draw_context;

	namespace detail
	{
		struct measure_ops
		{
			core::sizei (*measure_text)(void*, std::string_view, font_face, text_style, int, int) = nullptr;
			int (*text_line_height)(void*, font_face) = nullptr;
			int (*text_baseline)(void*, font_face) = nullptr;
			text_layout_ptr (*create_text_layout)(void*, font_face) = nullptr;
		};

		template <class T> struct measure_ops_for
		{
			static core::sizei measure_text(void* s, const std::string_view text, const font_face font,
			                                const text_style style, const int cx, const int cy)
			{
				return static_cast<T*>(s)->measure_text(text, font, style, cx, cy);
			}
			static int text_line_height(void* s, const font_face font)
			{
				return static_cast<T*>(s)->text_line_height(font);
			}
			static int text_baseline(void* s, const font_face font)
			{
				if constexpr (!std::derived_from<T, measure_context> && requires(T& t) { t.text_baseline(font); })
				{
					return static_cast<T*>(s)->text_baseline(font);
				}
				else if constexpr (std::derived_from<T, measure_context> && requires { &T::text_baseline; })
				{
					if constexpr (!std::is_same_v<decltype(&T::text_baseline), int (measure_context::*)(font_face)>)
						return static_cast<T*>(s)->text_baseline(font);
					else return core::mul_div(static_cast<T*>(s)->text_line_height(font), 4, 5);
				}
				else
				{
					return core::mul_div(static_cast<T*>(s)->text_line_height(font), 4, 5);
				}
			}
			static text_layout_ptr create_text_layout(void* s, const font_face font)
			{
				if constexpr (!std::derived_from<T, measure_context> && requires(T& t) { t.create_text_layout(font); })
				{
					return static_cast<T*>(s)->create_text_layout(font);
				}
				else if constexpr (std::derived_from<T, measure_context> && requires { &T::create_text_layout; })
				{
					if constexpr (!std::is_same_v<decltype(&T::create_text_layout),
					                              text_layout_ptr (measure_context::*)(font_face)>)
						return static_cast<T*>(s)->create_text_layout(font);
					else return nullptr;
				}
				else
				{
					(void)s;
					(void)font;
					return nullptr;
				}
			}

			static constexpr measure_ops value{&measure_text, &text_line_height, &text_baseline, &create_text_layout};
		};

		struct resource_ops
		{
			texture_ptr (*create_texture)(void*) = nullptr;
			vertices_ptr (*create_vertices)(void*) = nullptr;
		};

		template <class T> struct resource_ops_for
		{
			static texture_ptr create_texture(void* s)
			{
				if constexpr (!std::derived_from<T, draw_context> && requires(T& t) { t.create_texture(); })
				{
					return static_cast<T*>(s)->create_texture();
				}
				else if constexpr (std::derived_from<T, draw_context> && requires { &T::create_texture; })
				{
					if constexpr (!std::is_same_v<decltype(&T::create_texture), texture_ptr (draw_context::*)()>)
						return static_cast<T*>(s)->create_texture();
					else return nullptr;
				}
				else
				{
					(void)s;
					return nullptr;
				}
			}
			static vertices_ptr create_vertices(void* s)
			{
				if constexpr (!std::derived_from<T, draw_context> && requires(T& t) { t.create_vertices(); })
				{
					return static_cast<T*>(s)->create_vertices();
				}
				else if constexpr (std::derived_from<T, draw_context> && requires { &T::create_vertices; })
				{
					if constexpr (!std::is_same_v<decltype(&T::create_vertices), vertices_ptr (draw_context::*)()>)
						return static_cast<T*>(s)->create_vertices();
					else return nullptr;
				}
				else
				{
					(void)s;
					return nullptr;
				}
			}

			static constexpr resource_ops value{&create_texture, &create_vertices};
		};
	}

	class measure_context : public core::no_copy
	{
	public:
		measure_context() noexcept = default;
		~measure_context() = default;

		template <class Backend> void bind_measure(Backend& backend) noexcept
		{
			_measure_state = &backend;
			_measure_ops = &detail::measure_ops_for<Backend>::value;
		}

		void bind_measure(void* state, const detail::measure_ops* ops) noexcept
		{
			_measure_state = state;
			_measure_ops = ops;
		}

		core::sizei measure_text(const std::string_view text, const render::font_face font,
		                         const render::text_style style, const int cx, const int cy = 0)
		{
			return _measure_ops ? _measure_ops->measure_text(_measure_state, text, font, style, cx, cy) : core::sizei{};
		}

		int text_line_height(const render::font_face font)
		{
			return _measure_ops ? _measure_ops->text_line_height(_measure_state, font) : 0;
		}

		// From the top of a line of this face to its baseline, in context pixels: the font's ascent with
		// any line gap above it, so text_line_height less this is the descent. Every text backend knows
		// its font and answers exactly; the default is the usual Latin proportion, for contexts that only
		// stand in for one.
		int text_baseline(const render::font_face font)
		{
			return _measure_ops ? _measure_ops->text_baseline(_measure_state, font) : 0;
		}

		text_layout_ptr create_text_layout(const render::font_face font)
		{
			return _measure_ops ? _measure_ops->create_text_layout(_measure_state, font) : nullptr;
		}

		// The sizes below at a UI scale of 1, which a window multiplies by its display's scale and the user's
		// font size.
		static constexpr int base_icon_cxy = 18;
		static constexpr int base_padding2 = 8;
		static constexpr int base_padding1 = 4;
		static constexpr int base_handle_cxy = 12;
		static constexpr int base_scroll_width = 20;

		// Measures at a UI scale, as a window does at its display's scale and the user's font size, and as a
		// picture drawn at another size than a window's does.
		void scale_metrics(const double ui_scale)
		{
			scale_factor = ui_scale;
			icon_cxy = core::round(base_icon_cxy * ui_scale);
			padding2 = core::round(base_padding2 * ui_scale);
			padding1 = core::round(base_padding1 * ui_scale);
			handle_cxy = core::round(base_handle_cxy * ui_scale);
			scroll_width = core::round(base_scroll_width * ui_scale);
		}

		double scale_factor = 1.0;

		int icon_cxy = base_icon_cxy;
		int padding2 = base_padding2;
		int padding1 = base_padding1;
		int handle_cxy = base_handle_cxy;
		int scroll_width = base_scroll_width;
		column_widths col_widths;

	private:
		void* _measure_state = nullptr;
		const detail::measure_ops* _measure_ops = nullptr;
	};

	enum class draw_op : uint8_t
	{
		clear,
		fill_rect,
		rounded_rect,
		polygon,
		line,
		polyline,
		ellipse,
		fill_ellipse,
		text,
		text_highlights,
		text_layout,
		border,
		texture_rect,
		texture_src,
		texture_quad,
		texture_transform,
		panorama,
		vertices,
		push_clip,
		pop_clip,
	};

	struct draw_cmd
	{
		draw_op op = draw_op::fill_rect;
		uint8_t aux = 0;  // text_style or texture_sampler
		int16_t pad1 = 0; // padding1 snapshot for text background boxes
		font_face font = font_face::dialog;
		union payload_t
		{
			struct
			{
				core::recti rect;
				core::color color;
				double extra;
			} shape;
			struct
			{
				core::pointd a;
				core::pointd b;
				core::color color;
				double width;
			} line;
			struct
			{
				uint32_t first;
				uint32_t count;
				core::color color;
				double width;
			} polyline;
			struct
			{
				uint32_t first;
				uint32_t count;
				uint32_t style_index;
			} polygon;
			struct
			{
				core::recti bounds;
				core::color color;
				core::color bg;
				uint32_t text_first;
				uint32_t text_len;
				uint32_t hl_first;
				uint32_t hl_count;
			} text;
			struct
			{
				core::recti bounds;
				core::color color;
				core::color bg;
				uint32_t layout_index;
			} layout;
			struct
			{
				core::recti inside;
				core::recti outside;
				core::color c_inside;
				core::color c_outside;
			} border;
			struct
			{
				core::recti dst;
				core::recti src;
				float alpha;
				float radius;
				uint32_t tex_index;
				uint32_t extra_index;
			} tex;
			struct
			{
				uint32_t quad_index;
				uint32_t tex_index;
				uint32_t transform_index;
				core::recti src;
				float alpha;
			} tex_quad;
			uint32_t index;

			payload_t() noexcept : index(0) {}
		} p;
	};
	static_assert(std::is_trivially_destructible_v<draw_cmd>);

	// Flat retained command stream recorded by draw_context with zero virtual calls and zero per-draw heap
	// allocations once warmed up. Consumed by every renderer backend (D3D11, software, future Metal/SDL_GPU) and
	// inspected directly by headless tests.
	struct draw_list
	{
		std::vector<draw_cmd> cmds;
		std::vector<char> strings;
		std::vector<core::pointd> points;
		std::vector<text_highlight_t> highlights;
		std::vector<polygon_style> polygon_styles;
		std::vector<texture_ptr> textures;
		std::vector<text_layout_ptr> text_layouts;
		std::vector<vertices_ptr> vertices;
		std::vector<core::quadd> quads;
		std::vector<texture_transform> transforms;
		std::vector<panorama_params> panoramas;

		[[nodiscard]] bool empty() const noexcept { return cmds.empty(); }

		void clear() noexcept
		{
			cmds.clear();
			strings.clear();
			points.clear();
			highlights.clear();
			polygon_styles.clear();
			textures.clear();
			text_layouts.clear();
			vertices.clear();
			quads.clear();
			transforms.clear();
			panoramas.clear();
		}

		[[nodiscard]] std::string_view text_of(const draw_cmd& c) const noexcept
		{
			return {strings.data() + c.p.text.text_first, c.p.text.text_len};
		}

		[[nodiscard]] std::span<const text_highlight_t> highlights_of(const draw_cmd& c) const noexcept
		{
			return {highlights.data() + c.p.text.hl_first, c.p.text.hl_count};
		}

		[[nodiscard]] std::span<const core::pointd> points_of(const uint32_t first, const uint32_t count) const noexcept
		{
			return {points.data() + first, count};
		}
	};

	class draw_context : public measure_context
	{
	public:
		using command_observer_fn = void (*)(void*, const draw_list&, size_t);

		double time_now = 0.0;
		color_style colors;
		bool frame_has_focus = false;

		draw_context() noexcept = default;
		~draw_context() = default;

		template <class Backend> void bind_resources(Backend& backend) noexcept
		{
			_resource_state = &backend;
			_resource_ops = &detail::resource_ops_for<Backend>::value;
		}

		void bind_resources(void* state, const detail::resource_ops* ops) noexcept
		{
			_resource_state = state;
			_resource_ops = ops;
		}

		void set_supports_panorama(const bool supported) noexcept { _supports_panorama = supported; }
		void set_command_observer(void* state, const command_observer_fn fn) noexcept
		{
			_observer_state = state;
			_observer = fn;
		}

		[[nodiscard]] const draw_list& commands() const noexcept { return _list; }
		void clear_commands() noexcept { _list.clear(); }

		[[nodiscard]] core::pointi origin() const noexcept { return _origin; }
		void set_origin(const core::pointi o) noexcept { _origin = o; }
		[[nodiscard]] bool in_offset() const noexcept { return _in_offset; }
		void set_in_offset(const bool v) noexcept { _in_offset = v; }
		void reset_origin() noexcept
		{
			_origin = {};
			_in_offset = false;
		}

		void reset_clip(const core::recti clip) noexcept
		{
			_clip_stack.clear();
			_clip = clip;
		}

		void clear(const core::color c)
		{
			if (_in_offset)
			{
				draw_rect(clip_bounds(), c);
				return;
			}
			draw_cmd cmd;
			cmd.op = draw_op::clear;
			cmd.p.shape.rect = _clip;
			cmd.p.shape.color = c;
			cmd.p.shape.extra = 0.0;
			emit(cmd);
		}

		// The UI's highlight shape: its colour emphasized and its soft edge a little outside bounds, the same on
		// every renderer. A shape that must be exactly its bounds and colour is a draw_polygon.
		void draw_rounded_rect(const core::recti bounds, const core::color c, const int radius)
		{
			draw_cmd cmd;
			cmd.op = draw_op::rounded_rect;
			cmd.p.shape.rect = bounds.offset(_origin);
			cmd.p.shape.color = c;
			cmd.p.shape.extra = static_cast<double>(radius);
			emit(cmd);
		}

		// A polygon - convex or concave, but not crossing itself - closed from its last point to its first, and
		// filled and bordered as style says. An outline that encloses nothing draws nothing.
		void draw_polygon(const std::span<const core::pointd> outline, const polygon_style& style)
		{
			const auto first = static_cast<uint32_t>(_list.points.size());
			const auto count = static_cast<uint32_t>(outline.size());
			if (_origin.x == 0 && _origin.y == 0)
			{
				_list.points.insert(_list.points.end(), outline.begin(), outline.end());
				_list.polygon_styles.push_back(style);
			}
			else
			{
				_list.points.reserve(_list.points.size() + outline.size());
				for (const auto pt : outline) _list.points.emplace_back(pt.offset(_origin.x, _origin.y));
				auto moved = style;
				moved.fill = moved.fill.offset(_origin.x, _origin.y);
				_list.polygon_styles.push_back(moved);
			}
			draw_cmd cmd;
			cmd.op = draw_op::polygon;
			cmd.p.polygon.first = first;
			cmd.p.polygon.count = count;
			cmd.p.polygon.style_index = static_cast<uint32_t>(_list.polygon_styles.size() - 1);
			emit(cmd);
		}

		void draw_rect(const core::recti bounds, const core::color c)
		{
			draw_cmd cmd;
			cmd.op = draw_op::fill_rect;
			cmd.p.shape.rect = bounds.offset(_origin);
			cmd.p.shape.color = c;
			cmd.p.shape.extra = 0.0;
			emit(cmd);
		}

		void draw_line(const core::pointd a, const core::pointd b, const core::color c, const double width = 1.0)
		{
			draw_cmd cmd;
			cmd.op = draw_op::line;
			cmd.p.line.a = a.offset(_origin.x, _origin.y);
			cmd.p.line.b = b.offset(_origin.x, _origin.y);
			cmd.p.line.color = c;
			cmd.p.line.width = width;
			emit(cmd);
		}

		void draw_polyline(const std::span<const core::pointd> points, const core::color c, const double width = 1.0)
		{
			const auto first = static_cast<uint32_t>(_list.points.size());
			const auto count = static_cast<uint32_t>(points.size());
			if (_origin.x == 0 && _origin.y == 0)
			{
				_list.points.insert(_list.points.end(), points.begin(), points.end());
			}
			else
			{
				_list.points.reserve(_list.points.size() + points.size());
				for (const auto pt : points) _list.points.emplace_back(pt.offset(_origin.x, _origin.y));
			}
			draw_cmd cmd;
			cmd.op = draw_op::polyline;
			cmd.p.polyline.first = first;
			cmd.p.polyline.count = count;
			cmd.p.polyline.color = c;
			cmd.p.polyline.width = width;
			emit(cmd);
		}

		void draw_ellipse(const core::recti bounds, const core::color c, const double width = 1.0)
		{
			draw_cmd cmd;
			cmd.op = draw_op::ellipse;
			cmd.p.shape.rect = bounds.offset(_origin);
			cmd.p.shape.color = c;
			cmd.p.shape.extra = width;
			emit(cmd);
		}

		void fill_ellipse(const core::recti bounds, const core::color c)
		{
			draw_cmd cmd;
			cmd.op = draw_op::fill_ellipse;
			cmd.p.shape.rect = bounds.offset(_origin);
			cmd.p.shape.color = c;
			cmd.p.shape.extra = 0.0;
			emit(cmd);
		}

		void draw_text(const std::string_view text, const core::recti bounds, const render::font_face font,
		               const render::text_style style, const core::color c, const core::color bg)
		{
			const auto first = static_cast<uint32_t>(_list.strings.size());
			_list.strings.insert(_list.strings.end(), text.begin(), text.end());
			draw_cmd cmd;
			cmd.op = draw_op::text;
			cmd.aux = static_cast<uint8_t>(style);
			cmd.pad1 = static_cast<int16_t>(padding1);
			cmd.font = font;
			cmd.p.text.bounds = bounds.offset(_origin);
			cmd.p.text.color = c;
			cmd.p.text.bg = bg;
			cmd.p.text.text_first = first;
			cmd.p.text.text_len = static_cast<uint32_t>(text.size());
			cmd.p.text.hl_first = 0;
			cmd.p.text.hl_count = 0;
			emit(cmd);
		}

		void draw_text(const std::string_view text, const std::span<const text_highlight_t> highlights,
		               const core::recti bounds, const render::font_face font, const render::text_style style,
		               const core::color clr, const core::color bg)
		{
			const auto first = static_cast<uint32_t>(_list.strings.size());
			_list.strings.insert(_list.strings.end(), text.begin(), text.end());
			const auto hl_first = static_cast<uint32_t>(_list.highlights.size());
			_list.highlights.insert(_list.highlights.end(), highlights.begin(), highlights.end());
			draw_cmd cmd;
			cmd.op = draw_op::text_highlights;
			cmd.aux = static_cast<uint8_t>(style);
			cmd.pad1 = static_cast<int16_t>(padding1);
			cmd.font = font;
			cmd.p.text.bounds = bounds.offset(_origin);
			cmd.p.text.color = clr;
			cmd.p.text.bg = bg;
			cmd.p.text.text_first = first;
			cmd.p.text.text_len = static_cast<uint32_t>(text.size());
			cmd.p.text.hl_first = hl_first;
			cmd.p.text.hl_count = static_cast<uint32_t>(highlights.size());
			emit(cmd);
		}

		void draw_text(const std::string_view text, const std::initializer_list<text_highlight_t> highlights,
		               const core::recti bounds, const render::font_face font, const render::text_style style,
		               const core::color clr, const core::color bg)
		{
			draw_text(text, std::span<const text_highlight_t>(highlights.begin(), highlights.size()), bounds, font,
			          style, clr, bg);
		}

		void draw_text(const text_layout_ptr& tl, const core::recti bounds, const core::color clr, const core::color bg)
		{
			const auto idx = static_cast<uint32_t>(_list.text_layouts.size());
			_list.text_layouts.push_back(tl);
			draw_cmd cmd;
			cmd.op = draw_op::text_layout;
			cmd.pad1 = static_cast<int16_t>(padding1);
			cmd.p.layout.bounds = bounds.offset(_origin);
			cmd.p.layout.color = clr;
			cmd.p.layout.bg = bg;
			cmd.p.layout.layout_index = idx;
			emit(cmd);
		}

		void draw_border(const core::recti inside, const core::recti outside, const core::color c_inside,
		                 const core::color c_outside)
		{
			draw_cmd cmd;
			cmd.op = draw_op::border;
			cmd.p.border.inside = inside.offset(_origin);
			cmd.p.border.outside = outside.offset(_origin);
			cmd.p.border.c_inside = c_inside;
			cmd.p.border.c_outside = c_outside;
			emit(cmd);
		}

		void draw_texture(const texture_ptr& t, const core::recti dst, const float alpha = 1.0f,
		                  const texture_sampler sampler = texture_sampler::point)
		{
			const auto idx = static_cast<uint32_t>(_list.textures.size());
			_list.textures.push_back(t);
			draw_cmd cmd;
			cmd.op = draw_op::texture_rect;
			cmd.aux = static_cast<uint8_t>(sampler);
			cmd.p.tex.dst = dst.offset(_origin);
			cmd.p.tex.src = {};
			cmd.p.tex.alpha = alpha;
			cmd.p.tex.radius = 0.0f;
			cmd.p.tex.tex_index = idx;
			cmd.p.tex.extra_index = 0;
			emit(cmd);
		}

		void draw_texture(const texture_ptr& t, const core::recti dst, const core::recti src, const float alpha = 1.0f,
		                  const texture_sampler sampler = texture_sampler::point, const float radius = 0.0f)
		{
			const auto idx = static_cast<uint32_t>(_list.textures.size());
			_list.textures.push_back(t);
			draw_cmd cmd;
			cmd.op = draw_op::texture_src;
			cmd.aux = static_cast<uint8_t>(sampler);
			cmd.p.tex.dst = dst.offset(_origin);
			cmd.p.tex.src = src;
			cmd.p.tex.alpha = alpha;
			cmd.p.tex.radius = radius;
			cmd.p.tex.tex_index = idx;
			cmd.p.tex.extra_index = 0;
			emit(cmd);
		}

		void draw_texture(const texture_ptr& t, const core::quadd& dst, const core::recti src, const float alpha,
		                  const texture_sampler sampler)
		{
			const auto tex_idx = static_cast<uint32_t>(_list.textures.size());
			_list.textures.push_back(t);
			const auto quad_idx = static_cast<uint32_t>(_list.quads.size());
			_list.quads.push_back(dst.offset(_origin.x, _origin.y));
			draw_cmd cmd;
			cmd.op = draw_op::texture_quad;
			cmd.aux = static_cast<uint8_t>(sampler);
			cmd.p.tex_quad.quad_index = quad_idx;
			cmd.p.tex_quad.tex_index = tex_idx;
			cmd.p.tex_quad.transform_index = 0;
			cmd.p.tex_quad.src = src;
			cmd.p.tex_quad.alpha = alpha;
			emit(cmd);
		}

		void draw_texture(const texture_ptr& t, const core::quadd& dst, const core::recti src, const float alpha,
		                  const texture_sampler sampler, const texture_transform& transform)
		{
			const auto tex_idx = static_cast<uint32_t>(_list.textures.size());
			_list.textures.push_back(t);
			const auto quad_idx = static_cast<uint32_t>(_list.quads.size());
			_list.quads.push_back(dst.offset(_origin.x, _origin.y));
			const auto xform_idx = static_cast<uint32_t>(_list.transforms.size());
			_list.transforms.push_back(transform);
			draw_cmd cmd;
			cmd.op = draw_op::texture_transform;
			cmd.aux = static_cast<uint8_t>(sampler);
			cmd.p.tex_quad.quad_index = quad_idx;
			cmd.p.tex_quad.tex_index = tex_idx;
			cmd.p.tex_quad.transform_index = xform_idx;
			cmd.p.tex_quad.src = src;
			cmd.p.tex_quad.alpha = alpha;
			emit(cmd);
		}

		// Draws an equirectangular panorama as the sphere it describes, through the camera in params.
		// False when the backend has no projection of its own, which is the CPU renderer's answer: the
		// caller then rasterises it in software.
		bool draw_panorama(const texture_ptr& t, const core::recti dst, const panorama_params& params,
		                   const float alpha)
		{
			if (!_supports_panorama) return false;
			const auto tex_idx = static_cast<uint32_t>(_list.textures.size());
			_list.textures.push_back(t);
			const auto pano_idx = static_cast<uint32_t>(_list.panoramas.size());
			_list.panoramas.push_back(params);
			draw_cmd cmd;
			cmd.op = draw_op::panorama;
			cmd.p.tex.dst = dst.offset(_origin);
			cmd.p.tex.src = {};
			cmd.p.tex.alpha = alpha;
			cmd.p.tex.radius = 0.0f;
			cmd.p.tex.tex_index = tex_idx;
			cmd.p.tex.extra_index = pano_idx;
			emit(cmd);
			return true;
		}

		void draw_vertices(const vertices_ptr& v)
		{
			const auto idx = static_cast<uint32_t>(_list.vertices.size());
			_list.vertices.push_back(v);
			draw_cmd cmd;
			cmd.op = draw_op::vertices;
			cmd.p.index = idx;
			emit(cmd);
		}

		texture_ptr create_texture()
		{
			return _resource_ops && _resource_ops->create_texture ? _resource_ops->create_texture(_resource_state)
			                                                      : nullptr;
		}

		vertices_ptr create_vertices()
		{
			auto v = _resource_ops && _resource_ops->create_vertices ? _resource_ops->create_vertices(_resource_state)
			                                                         : nullptr;
			if (v && (_origin.x != 0 || _origin.y != 0)) v->set_origin(_origin);
			return v;
		}

		[[nodiscard]] core::recti clip_bounds() const noexcept { return _clip.offset(-_origin.x, -_origin.y); }

		void clip_bounds(const core::recti bounds)
		{
			const auto moved = bounds.offset(_origin);
			_clip_stack.push_back(_clip);
			_clip = _clip.intersection(moved);
			draw_cmd cmd;
			cmd.op = draw_op::push_clip;
			cmd.p.shape.rect = moved;
			cmd.p.shape.color = {};
			cmd.p.shape.extra = 0.0;
			emit(cmd);
		}

		void restore_clip()
		{
			if (!_clip_stack.empty())
			{
				_clip = _clip_stack.back();
				_clip_stack.pop_back();
			}
			draw_cmd cmd;
			cmd.op = draw_op::pop_clip;
			emit(cmd);
		}

	protected:
		void emit(const draw_cmd& cmd)
		{
			const auto index = _list.cmds.size();
			_list.cmds.push_back(cmd);
			if (_observer) _observer(_observer_state, _list, index);
		}

		core::pointi _origin;
		bool _in_offset = false;
		bool _supports_panorama = false;
		core::recti _clip;
		std::vector<core::recti> _clip_stack;
		draw_list _list;
		void* _resource_state = nullptr;
		const detail::resource_ops* _resource_ops = nullptr;
		void* _observer_state = nullptr;
		command_observer_fn _observer = nullptr;
	};

	// The outcome of flushing a scene. `backend_code` is the graphics API's own result, carried so
	// the window layer can log it and decide whether the device was lost; portable code reads only
	// `failed`. A CPU backend has no device to lose and always succeeds.
	struct present_result
	{
		bool failed = false;
		int32_t backend_code = 0;
	};

	// Colour every render target is cleared to before the scene is drawn. Every backend must use
	// this, otherwise anything the scene does not explicitly paint shows through as black on one
	// backend and as this grey on another.
	constexpr float scene_clear_shade = 0.222f;

	namespace detail
	{
		struct device_ops
		{
			void (*destroy)(void*) = nullptr;
			void (*update_font_size)(void*, int) = nullptr;
			core::recti (*begin_draw)(void*, core::sizei, int, core::recti) = nullptr;
			present_result (*render)(void*, const draw_list&) = nullptr;
			void (*reset_damage)(void*, core::recti) = nullptr;
			void (*reset_damage_rects)(void*, std::span<const core::recti>) = nullptr;
			void (*resize)(void*, core::sizei) = nullptr;
			bool (*is_valid)(const void*) = nullptr;
			void (*release_back_buffer_references)(void*) = nullptr;
			void (*set_layer_alpha)(void*, int) = nullptr;
		};

		template <class Backend> struct device_ops_for
		{
			static void destroy(void* s) { static_cast<Backend*>(s)->destroy(); }
			static void update_font_size(void* s, const int sz) { static_cast<Backend*>(s)->update_font_size(sz); }
			static core::recti begin_draw(void* s, const core::sizei extent, const int sz, const core::recti damage)
			{
				return static_cast<Backend*>(s)->begin_draw(extent, sz, damage);
			}
			static present_result render(void* s, const draw_list& list)
			{
				return static_cast<Backend*>(s)->render(list);
			}
			static void reset_damage(void* s, const core::recti r)
			{
				if constexpr (requires(Backend& b) { b.reset_damage(r); }) static_cast<Backend*>(s)->reset_damage(r);
				else (void)s;
			}
			static void reset_damage_rects(void* s, const std::span<const core::recti> rects)
			{
				if constexpr (requires(Backend& b) { b.reset_damage_rects(rects); })
					static_cast<Backend*>(s)->reset_damage_rects(rects);
				else (void)s;
			}
			static void resize(void* s, const core::sizei sz) { static_cast<Backend*>(s)->resize(sz); }
			static bool is_valid(const void* s) { return static_cast<const Backend*>(s)->is_valid(); }
			static void release_back_buffer_references(void* s)
			{
				if constexpr (requires(Backend& b) { b.release_back_buffer_references(); })
					static_cast<Backend*>(s)->release_back_buffer_references();
				else (void)s;
			}
			static void set_layer_alpha(void* s, const int a)
			{
				if constexpr (requires(Backend& b) { b.set_layer_alpha(a); })
					static_cast<Backend*>(s)->set_layer_alpha(a);
				else (void)s;
			}

			static constexpr bool has_reset_damage = requires(Backend& b, core::recti r) { b.reset_damage(r); };
			static constexpr bool has_reset_damage_rects = requires(Backend& b, std::span<const core::recti> rects) {
				b.reset_damage_rects(rects);
			};
			static constexpr bool has_release_bb = requires(Backend& b) { b.release_back_buffer_references(); };
			static constexpr bool has_layer_alpha = requires(Backend& b, int a) { b.set_layer_alpha(a); };

			static constexpr device_ops value{
				&destroy,
				&update_font_size,
				&begin_draw,
				&render,
				has_reset_damage ? &reset_damage : nullptr,
				has_reset_damage_rects ? &reset_damage_rects : nullptr,
				&resize,
				&is_valid,
				has_release_bb ? &release_back_buffer_references : nullptr,
				has_layer_alpha ? &set_layer_alpha : nullptr,
			};
		};
	}

	// A draw context backed by a graphics device and a window, rather than the drawing interface
	// alone. Every backend binds at compile time through make_draw_context_device - Direct3D,
	// the CPU rasterizer, and any future Metal/SDL_GPU port - with zero virtual dispatch.
	class draw_context_device final : public draw_context
	{
	public:
		draw_context_device(std::shared_ptr<void> state, const detail::measure_ops* measure,
		                    const detail::resource_ops* resources, const detail::device_ops* device,
		                    const bool supports_panorama) noexcept :
			_device_state(std::move(state)), _device_ops(device)
		{
			bind_measure(_device_state.get(), measure);
			bind_resources(_device_state.get(), resources);
			set_supports_panorama(supports_panorama);
		}

		~draw_context_device() = default;

		void destroy()
		{
			_list.clear();
			if (_device_ops) _device_ops->destroy(_device_state.get());
		}

		void update_font_size(const int base_font_size)
		{
			if (_device_ops) _device_ops->update_font_size(_device_state.get(), base_font_size);
		}

		// damage is the region the window layer knows needs repainting; empty means the whole
		// client. It is an optimisation hint only - a backend may redraw more, but the resulting
		// pixels inside damage must not depend on how much was redrawn.
		void begin_draw(const core::sizei client_extent, const int base_font_size, const core::recti damage = {})
		{
			reset_origin();
			_list.clear();
			const auto initial_clip = _device_ops ? _device_ops->begin_draw(_device_state.get(), client_extent,
			                                                                base_font_size, damage)
			                                      : core::recti(0, 0, client_extent.cx, client_extent.cy);
			reset_clip(initial_clip);
		}

		present_result render()
		{
			const auto result = _device_ops ? _device_ops->render(_device_state.get(), _list) : present_result{true, 0};
			_list.clear();
			return result;
		}

		// The damage the next render covers when it re-presents the scene already recorded - because its
		// textures or vertices changed underneath it - region, or the whole client when region is empty.
		void reset_damage(const core::recti region = {})
		{
			if (_device_ops && _device_ops->reset_damage) _device_ops->reset_damage(_device_state.get(), region);
		}

		// Multi-rect variant for backends (such as D3D11 Present1) that can update disjoint regions without
		// collapsing them into a single oversized bounding box.
		void reset_damage_rects(const std::span<const core::recti> rects)
		{
			if (_device_ops && _device_ops->reset_damage_rects)
			{
				_device_ops->reset_damage_rects(_device_state.get(), rects);
				return;
			}
			core::recti combined;
			for (const auto& r : rects)
				if (!r.is_empty()) combined = combined.is_empty() ? r : combined.make_union(r);
			reset_damage(combined);
		}

		void resize(const core::sizei size)
		{
			if (_device_ops) _device_ops->resize(_device_state.get(), size);
			if (_clip_stack.empty()) _clip = core::recti(0, 0, size.cx, size.cy);
		}

		[[nodiscard]] bool is_valid() const
		{
			return _device_state && _device_ops && _device_ops->is_valid(_device_state.get());
		}

		// Releases every reference this context holds on the swap-chain back buffer. Must be
		// called before the buffers are resized - a still-bound render target view makes that fail.
		// No-op on a CPU backend.
		void release_back_buffer_references()
		{
			if (_device_ops && _device_ops->release_back_buffer_references)
				_device_ops->release_back_buffer_references(_device_state.get());
		}

		// Software-rendering extension (only implemented by the CPU backend used for layered
		// bubble popups; no-op on a hardware backend).
		void set_layer_alpha(const int alpha)
		{
			if (_device_ops && _device_ops->set_layer_alpha) _device_ops->set_layer_alpha(_device_state.get(), alpha);
		}

	private:
		std::shared_ptr<void> _device_state;
		const detail::device_ops* _device_ops = nullptr;
	};

	using draw_context_device_ptr = std::unique_ptr<draw_context_device>;

	template <class Backend>
	draw_context_device_ptr make_draw_context_device(std::shared_ptr<Backend> state,
	                                                 const bool supports_panorama = false)
	{
		if (!state) return nullptr;
		return std::make_unique<draw_context_device>(std::move(state), &detail::measure_ops_for<Backend>::value,
		                                             &detail::resource_ops_for<Backend>::value,
		                                             &detail::device_ops_for<Backend>::value, supports_panorama);
	}

	// Uploads a CPU surface for one draw, deliberately leaving texture lifetime with the call.
	void draw_surface(draw_context& dc, const core::const_surface_ptr& surface, core::recti dst, float alpha = 1.0f,
	                  texture_sampler sampler = texture_sampler::bilinear);

	class scoped_clip final : public core::no_copy
	{
		draw_context& _dc;

	public:
		scoped_clip(draw_context& dc, const core::recti bounds) : _dc(dc) { _dc.clip_bounds(bounds); }

		~scoped_clip() { _dc.restore_clip(); }
	};

	// Makes a texture's scaler, the application's. The application sets it at startup; a renderer
	// without one converts with its own plain code where it has some, and refuses what it cannot.
	extern std::function<std::unique_ptr<surface_scaler>()> make_surface_scaler;

	// Whether a decoder may hand this backend a planar YUV surface. False for the CPU renderer,
	// which presents BGRA and would only convert it straight back, and false on a device whose
	// driver cannot sample NV12 or has already faulted uploading one. Asked by whoever decodes for
	// a texture; a decode read for its luma or its bytes does not consult it.
	extern bool yuv_textures_enabled;

	// The latch a driver fault clears: false once a driver has faulted uploading a planar texture.
	// The application sets it from what it kept of earlier runs before a backend starts, and a
	// backend reads it then; on_yuv_fault, when set, is called as a fault clears it, for the
	// application to keep.
	extern bool yuv_textures_allowed;
	extern void (*on_yuv_fault)();

	// Whether that surface may be 10-bit P010 as well as NV12. A device can sample NV12 and still
	// refuse P010, and a texture it refuses leaves the picture blank, so 10-bit frames are converted
	// to BGRA instead. Never true without yuv_textures_enabled.
	extern bool p010_textures_enabled;
}
