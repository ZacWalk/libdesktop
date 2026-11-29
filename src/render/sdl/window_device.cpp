// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The SDL3 software renderer bound to one platform::window.

#include "libdesktop/render.h"
#include "libdesktop/render/software.h"

#include <SDL3/SDL.h>

namespace render::detail
{
	bool backend_startup(bool use_gpu);
	void backend_shutdown();
	bool backend_downgrade();
	bool backend_gpu_active();

	void register_window_device(void* key, std::function<void()> prepare_loss, std::function<void()> rebuild_loss,
	                            std::function<void()> update_font, std::function<void()> invalidate);
	void unregister_window_device(void* key);
	void perf_tick();
}

namespace
{
	constexpr uint32_t hidden_standby_timer_id = 0xD1FF;
	constexpr std::chrono::milliseconds hidden_standby_poll{250};

	// Presents through SDL's window surface. Where that is BGRA in memory and needs no locking, the context
	// rasterises straight into it and a present is only the update call. Otherwise - a layered window, another
	// pixel format - it draws into a buffer of this target's own, and the presented region is converted across.
	class sdl_present_target final : public render::software_present_target
	{
		SDL_Window* _window = nullptr;
		bool _layered = false;
		std::vector<uint8_t> _pixels;
		core::sizei _extent;
		// The window surface the buffer was last acquired for: SDL replaces it when the window is resized, and
		// what was drawn on the old one is not on the new.
		SDL_Surface* _surface = nullptr;
		core::sizei _surface_extent;
		bool _direct = false;
		bool _locked = false;
		std::vector<SDL_Rect> _rects;

		static bool is_bgra(const SDL_Surface& surface)
		{
			return surface.format == SDL_PIXELFORMAT_ARGB8888 || surface.format == SDL_PIXELFORMAT_XRGB8888;
		}

		void release_pixels()
		{
			if (_pixels.empty()) return;
			_pixels.clear();
			_pixels.shrink_to_fit();
			_extent = {};
		}

		// Rows of the target's own buffer into the surface, premultiplied where the window is layered and in
		// the surface's own format where that is not BGRA.
		void convert(const core::recti region) const
		{
			const auto stride = _extent.cx * 4;

			for (auto y = region.top; y < region.bottom; ++y)
			{
				const auto* const src = _pixels.data() + static_cast<ptrdiff_t>(y) * stride +
				                        static_cast<ptrdiff_t>(region.left) * 4;
				auto* const dst = static_cast<uint8_t*>(_surface->pixels) +
				                  static_cast<ptrdiff_t>(y) * _surface->pitch +
				                  static_cast<ptrdiff_t>(region.left) * SDL_BYTESPERPIXEL(_surface->format);

				if (_layered)
				{
					for (auto x = 0; x < region.width(); ++x)
					{
						const auto* const source = src + x * 4;
						auto* const destination = dst + x * 4;
						const auto alpha = source[3];
						destination[0] = static_cast<uint8_t>(source[0] * alpha / 255);
						destination[1] = static_cast<uint8_t>(source[1] * alpha / 255);
						destination[2] = static_cast<uint8_t>(source[2] * alpha / 255);
						destination[3] = alpha;
					}
				}
				else if (is_bgra(*_surface))
				{
					memcpy(dst, src, static_cast<size_t>(region.width()) * 4);
				}
				else
				{
					SDL_ConvertPixels(region.width(), 1, SDL_PIXELFORMAT_ARGB8888, src, stride, _surface->format, dst,
					                  _surface->pitch);
				}
			}
		}

	public:
		sdl_present_target(SDL_Window* window, const bool layered) : _window(window), _layered(layered) {}

		bool is_layered() const override { return _layered; }

		render::software_buffer acquire_buffer(const core::sizei extent) override
		{
			if (extent.cx < 1 || extent.cy < 1)
			{
				release_buffer();
				return {};
			}

			auto* const surface = _window ? SDL_GetWindowSurface(_window) : nullptr;
			const auto surface_extent = surface ? core::sizei{surface->w, surface->h} : core::sizei{};
			auto fresh = surface != _surface || surface_extent != _surface_extent;
			_surface = surface;
			_surface_extent = surface_extent;

			// A surface that must be locked has pixels only while it is, which the context's drawing is not.
			if (surface && !_layered && !SDL_MUSTLOCK(surface) && is_bgra(*surface) && surface->pixels)
			{
				fresh = fresh || !_direct;
				_direct = true;
				release_pixels();
				return {static_cast<uint8_t*>(surface->pixels), surface_extent, surface->pitch, fresh};
			}

			fresh = fresh || _direct;
			_direct = false;

			if (_extent != extent)
			{
				_pixels.assign(static_cast<size_t>(extent.cx) * extent.cy * 4, 0);
				_extent = extent;
				fresh = true;
			}

			return {_pixels.data(), _extent, _extent.cx * 4, fresh};
		}

		void release_buffer() override
		{
			release_pixels();
			_surface = nullptr;
			_surface_extent = {};
			_direct = false;
		}

		bool begin_present() override
		{
			_rects.clear();
			if (!_surface || (!_direct && _pixels.empty())) return false;

			if (!_direct && SDL_MUSTLOCK(_surface))
			{
				if (!SDL_LockSurface(_surface)) return false;
				_locked = true;
			}

			return true;
		}

		void present(const core::recti region) override
		{
			if (!_surface) return;

			// The surface is the window's own size, which can briefly differ from the client during a resize.
			auto clipped = region.intersection(core::recti(0, 0, _surface_extent.cx, _surface_extent.cy));
			if (!_direct) clipped = clipped.intersection(core::recti(0, 0, _extent.cx, _extent.cy));
			if (clipped.is_empty()) return;

			if (!_direct) convert(clipped);
			_rects.push_back({clipped.left, clipped.top, clipped.width(), clipped.height()});
		}

		void end_present(int) override
		{
			if (!_surface) return;

			if (_locked)
			{
				SDL_UnlockSurface(_surface);
				_locked = false;
			}

			if (!_rects.empty()) SDL_UpdateWindowSurfaceRects(_window, _rects.data(), static_cast<int>(_rects.size()));
			_rects.clear();
		}
	};
}

namespace render
{
	class sdl_window_device final : public window_device
	{
		platform::window& _window;
		double _scale = 1.0;
		device_options _options;
		SDL_Window* _sdl = nullptr;
		software_present_target_ptr _target;
		draw_context_device_ptr _context;
		core::sizei _extent;
		bool _hidden_standby = false;

		int font_size_for_window() const { return core::round(_scale * static_cast<double>(render::base_font_size())); }

		void update_metrics()
		{
			if (!_context) return;

			_context->scale_metrics(_scale * render::base_font_size() / static_cast<double>(render::default_font_size));
		}

		void update_font_and_metrics()
		{
			if (_context) _context->update_font_size(font_size_for_window());
			update_metrics();
		}

		void create_context()
		{
			_target = std::make_shared<sdl_present_target>(_sdl, _options.layered);
			_context = render::create_software_draw_context(render::create_text_engine(font_size_for_window()), _target,
			                                                font_size_for_window());
			update_metrics();
		}

		bool can_be_seen()
		{
			const auto root = _window.root();
			return !(root && root->is_minimized()) && !_window.is_minimized() && !_window.is_occluded();
		}

		bool skip_hidden_frame()
		{
			if (can_be_seen())
			{
				end_hidden_standby();
				return false;
			}

			if (!_hidden_standby)
			{
				_window.start_timer(hidden_standby_timer_id, hidden_standby_poll);
				_hidden_standby = true;
			}

			if (_hidden_standby) core::bump(render::ui_perf.hidden_skips);
			return _hidden_standby;
		}

		void end_hidden_standby()
		{
			if (!_hidden_standby) return;
			_hidden_standby = false;
			_window.stop_timer(hidden_standby_timer_id);
			_window.invalidate();
		}

		void prepare_device_loss()
		{
			if (_context)
			{
				_context->destroy();
				_context.reset();
			}
			_target.reset();
		}

		void rebuild_device()
		{
			create_context();
			if (_context && !_extent.is_empty()) _context->resize(_extent);
			update_font_and_metrics();
		}

	public:
		sdl_window_device(platform::window& window, const device_options& options) :
			_window(window), _scale(window.scale()), _options(options),
			_sdl(std::any_cast<SDL_Window*>(window.native_handle())), _extent(window.client_extent())
		{
			detail::register_window_device(this, [this] { prepare_device_loss(); }, [this] { rebuild_device(); },
			                               [this] { update_font_and_metrics(); }, [this] { _window.invalidate(); });
			create_context();
			if (_context && !_extent.is_empty()) _context->resize(_extent);
		}

		~sdl_window_device() override
		{
			if (_hidden_standby) _window.stop_timer(hidden_standby_timer_id);
			detail::unregister_window_device(this);
			prepare_device_loss();
		}

		void paint(const core::recti damage, const std::function<void(draw_context_device&)>& draw) override
		{
			detail::perf_tick();

			if (!_context)
			{
				_window.invalidate();
				return;
			}

			const auto was_hidden = _hidden_standby;
			if (skip_hidden_frame()) return;
			const auto actual_damage = was_hidden ? core::recti{} : damage;

			core::bump(render::ui_perf.paints);
			core::perf_timer timer(render::ui_perf.paint_us, &render::ui_perf.paint_max_us,
			                       &render::ui_perf.paint_latency);
			auto context = _context;
			context->begin_draw(_extent, font_size_for_window(), actual_damage);
			context->time_now = core::now();

			{
				core::perf_timer build(render::ui_perf.scene_build_us, &render::ui_perf.scene_build_max_us,
				                       &render::ui_perf.scene_build_latency);
				if (draw) draw(*context);
			}

			{
				core::perf_timer backend(render::ui_perf.backend_render_us, &render::ui_perf.backend_render_max_us,
				                         &render::ui_perf.backend_render_latency);
				context->render();
			}
		}

		void redraw(const core::recti changed) override
		{
			detail::perf_tick();
			core::bump(render::ui_perf.redraws);
			if (!_context || !_context->is_valid())
			{
				_window.invalidate();
				return;
			}

			if (skip_hidden_frame()) return;
			_context->reset_damage(changed);
			_context->render();
		}

		void resize(const core::sizei client, const bool minimized) override
		{
			if (_extent == client) return;
			_extent = client;
			if (_context && !minimized && !_extent.is_empty()) _context->resize(_extent);
			_window.invalidate();
		}

		void scale_changed(const double scale) override
		{
			_scale = scale;
			update_font_and_metrics();
			_window.invalidate();
		}

		bool timer(const uint32_t id) override
		{
			if (id != hidden_standby_timer_id) return false;
			if (can_be_seen()) end_hidden_standby();
			return true;
		}

		void set_layer_alpha(const int) override
		{
			// SDL's software surface keeps the bubble's per-pixel alpha, and no fade alpha is applied over it: this
			// backend draws without animations.
		}

		draw_context_device& context() override
		{
			core::assert_true(_context != nullptr);
			return *_context;
		}
	};
}

namespace render::detail
{
	bool backend_startup(const bool)
	{
		// Every SDL window is presented by the CPU renderer, so per-frame fades are disabled.
		render::enable_animations(false);
		return true;
	}

	bool backend_gpu_active()
	{
		return false;
	}

	void backend_shutdown()
	{
	}

	bool backend_downgrade()
	{
		return false;
	}
}

render::window_device_ptr render::create_window_device(platform::window& window, const render::device_options& options)
{
	return std::make_shared<render::sdl_window_device>(window, options);
}
