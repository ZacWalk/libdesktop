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
	bool backend_recover_gpu();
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

	// Process-wide SDL_GPU device (Metal on macOS, Vulkan on Linux), created when render::startup(true) runs on a
	// non-offscreen video driver and torn down on render::shutdown() or device-loss downgrade.
	SDL_GPUDevice* gpu_device = nullptr;

	bool is_offscreen_video_driver()
	{
		const auto* const driver = SDL_GetCurrentVideoDriver();
		if (!driver) return true;
		const std::string_view name(driver);
		return name == "offscreen" || name == "dummy";
	}

	SDL_GPUDevice* create_gpu_device()
	{
		if (SDL_WasInit(SDL_INIT_VIDEO) == 0 || is_offscreen_video_driver()) return nullptr;
		const auto formats = static_cast<SDL_GPUShaderFormat>(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL);
		auto* const device = SDL_CreateGPUDevice(formats, false, nullptr);
		if (!device) return nullptr;
		if (!SDL_GPUTextureSupportsFormat(device, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTURETYPE_2D,
		                                  SDL_GPU_TEXTUREUSAGE_SAMPLER))
		{
			SDL_DestroyGPUDevice(device);
			return nullptr;
		}
		if (const auto* const name = SDL_GetGPUDeviceDriver(device))
			core::log("render::sdl", std::format("SDL_GPU active ({})", name));
		return device;
	}

	// Presents through an SDL_GPU Metal/Vulkan swapchain. The CPU rasterizer draws into a retained BGRA buffer, only
	// the frame's damaged region is uploaded via a cycled transfer buffer into a persistent GPU texture, and
	// SDL_BlitGPUTexture presents it onto the swapchain (no external shader compiler needed at build time). Keeping
	// the BGRA buffer also lets capture() return window pixels even though SDL_GetWindowSurface is null on
	// GPU-claimed windows.
	class sdl_gpu_present_target final : public render::software_present_target
	{
		SDL_GPUDevice* _device = nullptr;
		SDL_Window* _window = nullptr;
		bool _claimed = false;
		std::vector<uint8_t> _pixels;
		core::sizei _extent;
		SDL_GPUTexture* _texture = nullptr;
		SDL_GPUTransferBuffer* _transfer = nullptr;
		uint32_t _transfer_bytes = 0;
		core::recti _dirty;
		bool _full_upload = true;

		void release_gpu_resources()
		{
			if (_device && gpu_device == _device && _texture)
			{
				SDL_ReleaseGPUTexture(_device, _texture);
			}
			_texture = nullptr;
			if (_device && gpu_device == _device && _transfer)
			{
				SDL_ReleaseGPUTransferBuffer(_device, _transfer);
			}
			_transfer = nullptr;
			_transfer_bytes = 0;
		}

		bool ensure_gpu_resources(const core::sizei extent)
		{
			if (!_device || !_claimed || extent.cx < 1 || extent.cy < 1) return false;

			if (!_texture || _extent != extent)
			{
				release_gpu_resources();

				SDL_GPUTextureCreateInfo tex_info{};
				tex_info.type = SDL_GPU_TEXTURETYPE_2D;
				tex_info.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
				tex_info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
				tex_info.width = static_cast<Uint32>(extent.cx);
				tex_info.height = static_cast<Uint32>(extent.cy);
				tex_info.layer_count_or_depth = 1;
				tex_info.num_levels = 1;
				tex_info.sample_count = SDL_GPU_SAMPLECOUNT_1;

				_texture = SDL_CreateGPUTexture(_device, &tex_info);
				if (!_texture) return false;

				const auto bytes = static_cast<uint32_t>(static_cast<size_t>(extent.cx) * extent.cy * 4u);
				SDL_GPUTransferBufferCreateInfo tb_info{};
				tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
				tb_info.size = bytes;

				_transfer = SDL_CreateGPUTransferBuffer(_device, &tb_info);
				if (!_transfer)
				{
					release_gpu_resources();
					return false;
				}
				_transfer_bytes = bytes;
				_full_upload = true;
			}
			return true;
		}

	public:
		sdl_gpu_present_target(SDL_GPUDevice* device, SDL_Window* window) : _device(device), _window(window)
		{
			if (_device && _window && SDL_ClaimWindowForGPUDevice(_device, _window))
			{
				_claimed = true;
				SDL_SetGPUSwapchainParameters(_device, _window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
				                              SDL_GPU_PRESENTMODE_VSYNC);
			}
		}

		~sdl_gpu_present_target() override
		{
			release_gpu_resources();
			if (_claimed && _device && gpu_device == _device && _window)
				SDL_ReleaseWindowFromGPUDevice(_device, _window);
		}

		[[nodiscard]] bool claimed() const noexcept { return _claimed; }

		bool is_layered() const override { return false; }

		render::software_buffer acquire_buffer(const core::sizei extent) override
		{
			if (extent.cx < 1 || extent.cy < 1)
			{
				release_buffer();
				return {};
			}

			auto fresh = false;
			if (_extent != extent || !_texture || !_transfer)
			{
				if (!ensure_gpu_resources(extent))
				{
					release_buffer();
					return {};
				}
				_pixels.assign(static_cast<size_t>(extent.cx) * extent.cy * 4u, 0);
				_extent = extent;
				_full_upload = true;
				fresh = true;
			}

			return {_pixels.data(), _extent, _extent.cx * 4, fresh};
		}

		void release_buffer() override
		{
			release_gpu_resources();
			_pixels.clear();
			_pixels.shrink_to_fit();
			_extent = {};
			_dirty = {};
			_full_upload = true;
		}

		bool begin_present() override
		{
			return _claimed && _device && _window && _texture && _transfer && !_pixels.empty();
		}

		void present(const core::recti region) override
		{
			const auto clipped = region.intersection(core::recti(0, 0, _extent.cx, _extent.cy));
			if (clipped.is_empty()) return;
			if (_dirty.is_empty())
			{
				_dirty = clipped;
			}
			else
			{
				_dirty.left = std::min(_dirty.left, clipped.left);
				_dirty.top = std::min(_dirty.top, clipped.top);
				_dirty.right = std::max(_dirty.right, clipped.right);
				_dirty.bottom = std::max(_dirty.bottom, clipped.bottom);
			}
		}

		void end_present(int) override
		{
			if (!_claimed || !_device || !_window || !_texture || !_transfer || _extent.cx < 1 || _extent.cy < 1)
				return;

			const auto upload_rect = _full_upload ? core::recti{0, 0, _extent.cx, _extent.cy} : _dirty;

			auto* const cmd = SDL_AcquireGPUCommandBuffer(_device);
			if (!cmd) return;

			SDL_GPUTexture* swapchain = nullptr;
			Uint32 sw = 0;
			Uint32 sh = 0;
			if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, _window, &swapchain, &sw, &sh) || !swapchain || sw == 0 ||
			    sh == 0)
			{
				SDL_SubmitGPUCommandBuffer(cmd);
				return;
			}

			if (!upload_rect.is_empty())
			{
				const auto upload_w = static_cast<uint32_t>(upload_rect.width());
				const auto upload_h = static_cast<uint32_t>(upload_rect.height());
				const auto row_bytes = static_cast<size_t>(upload_w) * 4u;
				const auto total_bytes = row_bytes * upload_h;

				if (total_bytes <= _transfer_bytes)
				{
					if (auto* const mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(_device, _transfer, true)))
					{
						const auto src_stride = static_cast<size_t>(_extent.cx) * 4u;
						for (int y = 0; y < upload_rect.height(); ++y)
						{
							const auto* const src = _pixels.data() +
							                        static_cast<size_t>(upload_rect.top + y) * src_stride +
							                        static_cast<size_t>(upload_rect.left) * 4u;
							std::memcpy(mapped + static_cast<size_t>(y) * row_bytes, src, row_bytes);
						}
						SDL_UnmapGPUTransferBuffer(_device, _transfer);

						if (auto* const copy = SDL_BeginGPUCopyPass(cmd))
						{
							SDL_GPUTextureTransferInfo src_info{};
							src_info.transfer_buffer = _transfer;
							src_info.offset = 0;
							src_info.pixels_per_row = upload_w;
							src_info.rows_per_layer = upload_h;

							SDL_GPUTextureRegion dst_region{};
							dst_region.texture = _texture;
							dst_region.x = static_cast<Uint32>(upload_rect.left);
							dst_region.y = static_cast<Uint32>(upload_rect.top);
							dst_region.w = upload_w;
							dst_region.h = upload_h;
							dst_region.d = 1;

							SDL_UploadToGPUTexture(copy, &src_info, &dst_region, false);
							SDL_EndGPUCopyPass(copy);
							_dirty = {};
							_full_upload = false;
						}
					}
				}
			}

			SDL_GPUBlitInfo blit{};
			blit.source.texture = _texture;
			blit.source.w = static_cast<Uint32>(_extent.cx);
			blit.source.h = static_cast<Uint32>(_extent.cy);
			blit.destination.texture = swapchain;
			blit.destination.w = sw;
			blit.destination.h = sh;
			blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
			blit.flip_mode = SDL_FLIP_NONE;
			blit.filter = (sw == static_cast<Uint32>(_extent.cx) && sh == static_cast<Uint32>(_extent.cy))
			                  ? SDL_GPU_FILTER_NEAREST
			                  : SDL_GPU_FILTER_LINEAR;
			blit.cycle = false;
			SDL_BlitGPUTexture(cmd, &blit);
			SDL_SubmitGPUCommandBuffer(cmd);
		}

		[[nodiscard]] core::surface_ptr capture() const
		{
			if (_pixels.empty() || _extent.cx < 1 || _extent.cy < 1) return {};
			auto result = std::make_shared<core::surface>();
			const auto stride = static_cast<std::ptrdiff_t>(_extent.cx) * 4;
			result->assign({_pixels.data(), stride, _extent.cx, _extent.cy, core::pixel_format::bgrx8});
			return result;
		}
	};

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
			std::vector<uint8_t> premul_row;
			const auto layered_non_bgra = _layered && !is_bgra(*_surface);
			if (layered_non_bgra) premul_row.resize(static_cast<size_t>(region.width()) * 4);

			for (auto y = region.top; y < region.bottom; ++y)
			{
				const auto* const src = _pixels.data() + static_cast<ptrdiff_t>(y) * stride +
				                        static_cast<ptrdiff_t>(region.left) * 4;
				auto* const dst = static_cast<uint8_t*>(_surface->pixels) +
				                  static_cast<ptrdiff_t>(y) * _surface->pitch +
				                  static_cast<ptrdiff_t>(region.left) * SDL_BYTESPERPIXEL(_surface->format);

				if (_layered)
				{
					auto* const out = layered_non_bgra ? premul_row.data() : dst;
					for (auto x = 0; x < region.width(); ++x)
					{
						const auto* const source = src + x * 4;
						auto* const destination = out + x * 4;
						const auto alpha = source[3];
						destination[0] = static_cast<uint8_t>(source[0] * alpha / 255);
						destination[1] = static_cast<uint8_t>(source[1] * alpha / 255);
						destination[2] = static_cast<uint8_t>(source[2] * alpha / 255);
						destination[3] = alpha;
					}
					if (layered_non_bgra)
					{
						SDL_ConvertPixels(region.width(), 1, SDL_PIXELFORMAT_ARGB8888, premul_row.data(),
						                  region.width() * 4, _surface->format, dst, _surface->pitch);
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
	struct window_device::impl final
	{
		platform::window& _window;
		double _scale = 1.0;
		device_options _options;
		SDL_Window* _sdl = nullptr;
		std::shared_ptr<sdl_gpu_present_target> _gpu_target;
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
			_gpu_target.reset();
			_target.reset();
			if (_options.gpu && !_options.layered && gpu_device && _sdl)
			{
				auto gpu = std::make_shared<sdl_gpu_present_target>(gpu_device, _sdl);
				if (gpu->claimed())
				{
					_gpu_target = gpu;
					_target = std::move(gpu);
				}
			}

			if (!_target)
			{
				// Request the SDL software window surface only on the CPU path so SDL_GPU-claimed windows never touch
				// SDL_GetWindowSurface.
				if (_sdl) SDL_GetWindowSurface(_sdl);
				_target = std::make_shared<sdl_present_target>(_sdl, _options.layered);
			}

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
			_gpu_target.reset();
			_target.reset();
		}

		void rebuild_device()
		{
			create_context();
			if (_context && !_extent.is_empty()) _context->resize(_extent);
			update_font_and_metrics();
		}

	public:
		impl(platform::window& window, const device_options& options) :
			_window(window), _scale(window.scale()), _options(options),
			_sdl(window.native_handle().as<SDL_Window*>(platform::native_window_kind::sdl)),
			_extent(window.client_extent())
		{
			detail::register_window_device(this, [this] { prepare_device_loss(); }, [this] { rebuild_device(); },
			                               [this] { update_font_and_metrics(); }, [this] { _window.invalidate(); });
			create_context();
			if (_context && !_extent.is_empty()) _context->resize(_extent);
		}

		~impl()
		{
			if (_hidden_standby) _window.stop_timer(hidden_standby_timer_id);
			detail::unregister_window_device(this);
			prepare_device_loss();
		}

		void paint(const core::recti damage, const core::function_ref<void(draw_context_device&)> draw)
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
			auto& context = *_context;
			context.begin_draw(_extent, font_size_for_window(), actual_damage);
			context.time_now = core::now();

			{
				core::perf_timer build(render::ui_perf.scene_build_us, &render::ui_perf.scene_build_max_us,
				                       &render::ui_perf.scene_build_latency);
				if (draw) draw(context);
			}

			{
				core::perf_timer backend(render::ui_perf.backend_render_us, &render::ui_perf.backend_render_max_us,
				                         &render::ui_perf.backend_render_latency);
				context.render();
			}
		}

		void redraw(const core::recti changed)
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

		void resize(const core::sizei client, const bool minimized)
		{
			if (_extent == client) return;
			_extent = client;
			if (_context && !minimized && !_extent.is_empty()) _context->resize(_extent);
			_window.invalidate();
		}

		void scale_changed(const double scale)
		{
			_scale = scale;
			update_font_and_metrics();
			_window.invalidate();
		}

		bool timer(const uint32_t id)
		{
			if (id != hidden_standby_timer_id) return false;
			if (can_be_seen()) end_hidden_standby();
			return true;
		}

		void set_layer_alpha(const int)
		{
			// SDL's software surface keeps the bubble's per-pixel alpha, and no fade alpha is applied over it: this
			// backend draws without animations.
		}

		core::surface_ptr capture() const
		{
			if (_gpu_target) return _gpu_target->capture();
			return platform::capture_window_surface(_window.native_handle());
		}

		draw_context_device& context()
		{
			core::assert_true(_context != nullptr);
			return *_context;
		}
	};

	window_device::window_device(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
	{
	}
	window_device::~window_device() = default;
	void window_device::paint(const core::recti damage, const core::function_ref<void(draw_context_device&)> draw)
	{
		_impl->paint(damage, draw);
	}
	void window_device::redraw(const core::recti changed)
	{
		_impl->redraw(changed);
	}
	void window_device::resize(const core::sizei client, const bool minimized)
	{
		_impl->resize(client, minimized);
	}
	void window_device::scale_changed(const double scale)
	{
		_impl->scale_changed(scale);
	}
	bool window_device::timer(const uint32_t id)
	{
		return _impl->timer(id);
	}
	void window_device::set_layer_alpha(const int alpha)
	{
		_impl->set_layer_alpha(alpha);
	}
	core::surface_ptr window_device::capture() const
	{
		return _impl->capture();
	}
	draw_context_device& window_device::context()
	{
		return _impl->context();
	}
}

namespace render::detail
{
	bool backend_startup(const bool use_gpu)
	{
		if (use_gpu && !gpu_device) gpu_device = create_gpu_device();
		render::enable_animations(gpu_device != nullptr);
		return true;
	}

	bool backend_gpu_active()
	{
		return gpu_device != nullptr;
	}

	void backend_shutdown()
	{
		if (gpu_device)
		{
			SDL_DestroyGPUDevice(gpu_device);
			gpu_device = nullptr;
		}
	}

	bool backend_recover_gpu()
	{
		backend_shutdown();
		gpu_device = create_gpu_device();
		render::enable_animations(gpu_device != nullptr);
		return gpu_device != nullptr;
	}

	bool backend_downgrade()
	{
		backend_shutdown();
		render::enable_animations(false);
		return true;
	}
}

render::window_device_ptr render::create_window_device(platform::window& window, const render::device_options& options)
{
	return window_device_ptr(new window_device(std::make_unique<window_device::impl>(window, options)));
}
