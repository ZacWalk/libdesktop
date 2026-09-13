// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A Direct3D or software renderer bound to one platform::window.

#include "libdesktop/render.h"
#include "libdesktop/platform/win32.h"
#include "internal.h"

bool is_device_loss_error(const HRESULT hr)
{
	return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG ||
	       hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

namespace render::detail
{
	bool backend_startup(bool use_gpu);
	void backend_shutdown();
	bool backend_recover_gpu();
	bool backend_downgrade();
	bool backend_gpu_active();
	factories_ptr backend_factories();

	void register_window_device(void* key, std::function<void()> prepare_loss, std::function<void()> rebuild_loss,
	                            std::function<void()> update_font, std::function<void()> invalidate);
	void unregister_window_device(void* key);
	void perf_tick();
	void device_lost();
}

namespace
{
	constexpr uint32_t hidden_standby_timer_id = 0xD1FF;
	constexpr std::chrono::milliseconds hidden_standby_poll{250};

	core::sizei quantise_back_buffer_extent(const core::sizei extent)
	{
		const auto round_up = [](const int value)
		{
			return std::max(back_buffer_quantum,
			                (value + back_buffer_quantum - 1) / back_buffer_quantum * back_buffer_quantum);
		};

		return {round_up(extent.cx), round_up(extent.cy)};
	}

	// The dirty rects a D3D11 frame renders and presents: none for the whole frame. Outside the device class, since
	// Clang cannot use a nested class's member initializers - as a default argument does - before its enclosing class
	// is complete.
	struct d3d_damage_plan
	{
		std::array<core::recti, 2> rects{};
		int count = 0;

		std::span<const core::recti> span() const { return {rects.data(), static_cast<size_t>(count)}; }
	};
}

namespace render
{
	struct window_device::impl final
	{
		platform::window& _window;
		double _scale = 1.0;
		device_options _options;
		factories_ptr _factories;
		draw_context_device_ptr _context;
		ComPtr<IDXGISwapChain> _swap_chain;
		ComPtr<IDXGISwapChain1> _swap_chain1;

		core::sizei _extent;
		core::sizei _buffer_extent;
		bool _use_d3d = false;
		bool _device_loss_handled = false;
		// Once per window: a failure that is not device loss does not stop the next frame, and repeats.
		bool _failure_logged = false;
		bool _present_occluded = false;
		bool _hidden_standby = false;
		int _full_frames_needed = swap_buffer_count;
		core::recti _prev_damage;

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

		// Returns true when the requested D3D path could not make a context and the whole process
		// should switch to software, rather than only this window doing so temporarily.
		bool create_draw_context()
		{
			_context.reset();
			_swap_chain.Reset();
			_swap_chain1.Reset();
			_buffer_extent = {};
			_full_frames_needed = swap_buffer_count;
			_prev_damage = {};

			bool d3d_failed = false;
			const auto hwnd = _window.native_handle().as<HWND>(platform::native_window_kind::win32);

			if (_use_d3d && _factories && _factories->d3d_device && _factories->dxgi && hwnd)
			{
				HRESULT hr = S_OK;
				ComPtr<IDXGIFactory2> factory2;

				hr = _factories->dxgi.As(&factory2);
				if (SUCCEEDED(hr))
				{
					DXGI_SWAP_CHAIN_DESC1 desc = {};
					desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
					desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_BACK_BUFFER;
					desc.Scaling = DXGI_SCALING_NONE;
					desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
					desc.BufferCount = swap_buffer_count;
					desc.SampleDesc.Count = 1;
					desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
					_buffer_extent = quantise_back_buffer_extent(_extent);
					desc.Width = _buffer_extent.cx;
					desc.Height = _buffer_extent.cy;

					ComPtr<IDXGISwapChain1> swap_chain1;
					hr = factory2->CreateSwapChainForHwnd(_factories->d3d_device.Get(), hwnd, &desc, nullptr, nullptr,
					                                      &swap_chain1);
					if (SUCCEEDED(hr))
					{
						_swap_chain1 = swap_chain1;
						_swap_chain = swap_chain1;
					}
				}

				if (SUCCEEDED(hr) && _swap_chain)
				{
					_factories->dxgi->MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES);
					_context = ::d3d11_create_context(_factories, _swap_chain, font_size_for_window());
				}

				if (!_context)
				{
					core::log(__FUNCTION__, "Direct3D draw context unavailable - falling back to software rendering");
					_swap_chain.Reset();
					_swap_chain1.Reset();
					d3d_failed = true;

					// A failed context did not fault the process, so keep the crash guard from blaming a
					// later unrelated shutdown for this deliberate software fallback.
					if (!platform::crash_guard_failed(platform::crash_guard::gpu_render))
					{
						platform::set_crash_guard(platform::crash_guard::gpu_render, false);
					}
				}
			}

			if (!_context)
			{
				_context = ::create_software_draw_context(_factories, hwnd, _options.layered, font_size_for_window());
			}

			update_metrics();
			return d3d_failed;
		}

		bool can_be_seen()
		{
			const auto root = _window.root();
			if ((root && root->is_minimized()) || _window.is_minimized() || _window.is_occluded()) return false;

			if (_present_occluded)
			{
				if (_swap_chain && _swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) return false;
				_present_occluded = false;
			}

			return true;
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

		void poll_hidden_standby()
		{
			if (can_be_seen()) end_hidden_standby();
		}

		void end_hidden_standby()
		{
			if (!_hidden_standby) return;

			_hidden_standby = false;
			_window.stop_timer(hidden_standby_timer_id);
			_window.invalidate();
		}

		void handle_device_loss(const HRESULT hr, const std::string_view operation)
		{
			if (!::is_device_loss_error(hr))
			{
				if (FAILED(hr) && !_failure_logged)
				{
					_failure_logged = true;
					core::log(__FUNCTION__, std::format("{} failed with HRESULT 0x{:08x}, not a device loss.",
					                                    operation, static_cast<uint32_t>(hr)));
				}

				return;
			}

			if (_device_loss_handled) return;
			_device_loss_handled = true;

			ComPtr<ID3D11Device> device;
			const auto reason = _swap_chain && SUCCEEDED(_swap_chain->GetDevice(IID_PPV_ARGS(&device))) && device
			                        ? device->GetDeviceRemovedReason()
			                        : hr;
			core::log(__FUNCTION__, std::format("{} failed with HRESULT 0x{:08x}; device reason 0x{:08x}.", operation,
			                                    static_cast<uint32_t>(hr), static_cast<uint32_t>(reason)));

			detail::device_lost();
		}

		void prepare_device_loss()
		{
			if (_context)
			{
				_context->destroy();
				_context.reset();
			}

			_swap_chain.Reset();
			_swap_chain1.Reset();
			_buffer_extent = {};
			_full_frames_needed = swap_buffer_count;
			_prev_damage = {};
		}

		void rebuild_device()
		{
			_factories = detail::backend_factories();
			create_draw_context();
			if (_context && !_extent.is_empty()) _context->resize(_extent);
			update_font_and_metrics();
			_device_loss_handled = false;
			_present_occluded = false;
		}

		// Plans 1 or 2 disjoint dirty rects to render & present on D3D11 (count == 0 means full frame), and
		// records next_prev for the other flip-sequential back buffer. Keeping disjoint rects separate prevents
		// two small updates at opposite corners (e.g. title-bar logo + right-side visualizer/video) from
		// exploding into a full-screen bounding box.
		d3d_damage_plan plan_d3d_damage(const core::recti requested, core::recti& next_prev) const
		{
			next_prev = {};
			d3d_damage_plan plan;
			if (!_swap_chain1 || _full_frames_needed > 0 || requested.is_empty() || _extent.is_empty()) return plan;

			const core::recti client(_extent);
			const auto req = requested.intersection(client);
			if (req.is_empty()) return plan;

			const auto prev = _prev_damage.intersection(client);
			int64_t dirty_area = 0;

			if (prev.is_empty())
			{
				plan.rects[0] = req;
				plan.count = 1;
				dirty_area = static_cast<int64_t>(req.width()) * req.height();
			}
			else if (req.intersects(prev))
			{
				const auto merged = req.make_union(prev).intersection(client);
				plan.rects[0] = merged;
				plan.count = 1;
				dirty_area = static_cast<int64_t>(merged.width()) * merged.height();
			}
			else
			{
				plan.rects[0] = req;
				plan.rects[1] = prev;
				plan.count = 2;
				dirty_area = static_cast<int64_t>(req.width()) * req.height() +
				             static_cast<int64_t>(prev.width()) * prev.height();
			}

			const auto client_area = static_cast<int64_t>(client.width()) * client.height();
			if (dirty_area * 4 >= client_area * 3) return {};

			next_prev = req;
			return plan;
		}

		void present(const d3d_damage_plan& dirty = {})
		{
			if (!_swap_chain) return;

			// Pace visible windows to vblank so rapid input/redraws never spin past the monitor refresh rate;
			// offscreen windows (headless tests and agent sessions) present immediately.
			const UINT sync = _window.is_hidden_from_desktop() ? 0u : 1u;

			HRESULT hr;
			{
				core::perf_timer timer(render::gpu_perf.present_us, &render::gpu_perf.present_max_us,
				                       &render::gpu_perf.present_latency);
				if (_swap_chain1 && _full_frames_needed == 0 && dirty.count > 0)
				{
					RECT rects[2]{};
					for (int i = 0; i < dirty.count; ++i)
					{
						rects[i] = {dirty.rects[i].left, dirty.rects[i].top, dirty.rects[i].right,
						            dirty.rects[i].bottom};
					}
					DXGI_PRESENT_PARAMETERS params{static_cast<UINT>(dirty.count), rects, nullptr, nullptr};
					hr = _swap_chain1->Present1(sync, 0, &params);
					if (hr == DXGI_ERROR_INVALID_CALL)
					{
						_full_frames_needed = swap_buffer_count;
						_prev_damage = {};
						hr = _swap_chain->Present(sync, 0);
					}
				}
				else
				{
					hr = _swap_chain->Present(sync, 0);
					if (SUCCEEDED(hr) && _full_frames_needed > 0) --_full_frames_needed;
				}
			}

			if (FAILED(hr))
			{
				handle_device_loss(hr, "Present");
				return;
			}

			if (hr == DXGI_STATUS_OCCLUDED) _present_occluded = true;

			static std::atomic_bool gpu_render_confirmed{false};
			if (!gpu_render_confirmed.exchange(true))
			{
				platform::set_crash_guard(platform::crash_guard::gpu_render, false);
			}
		}

	public:
		impl(platform::window& window, const device_options& options) :
			_window(window), _scale(window.scale()), _options(options), _factories(detail::backend_factories()),
			_extent(window.client_extent()), _use_d3d(options.gpu && !options.layered)
		{
			detail::register_window_device(this, [this] { prepare_device_loss(); }, [this] { rebuild_device(); },
			                               [this] { update_font_and_metrics(); }, [this] { _window.invalidate(); });

			if (create_draw_context() && render::gpu_active()) detail::device_lost();
			if (_context && !_extent.is_empty()) _context->resize(_extent);
		}

		~impl()
		{
			if (_hidden_standby) _window.stop_timer(hidden_standby_timer_id);
			detail::unregister_window_device(this);
			prepare_device_loss();
			_factories.reset();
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
			core::recti next_prev;
			const auto d3d_plan = _swap_chain ? plan_d3d_damage(actual_damage, next_prev) : d3d_damage_plan{};

			core::bump(render::ui_perf.paints);
			core::perf_timer timer(render::ui_perf.paint_us, &render::ui_perf.paint_max_us,
			                       &render::ui_perf.paint_latency);
			auto& context = *_context;
			context.begin_draw(_extent, font_size_for_window(), _swap_chain ? core::recti{} : actual_damage);
			if (_swap_chain) context.reset_damage_rects(d3d_plan.span());

			{
				core::perf_timer build(render::ui_perf.scene_build_us, &render::ui_perf.scene_build_max_us,
				                       &render::ui_perf.scene_build_latency);
				if (draw) draw(context);
			}

			const auto presented = [&context]
			{
				core::perf_timer backend(render::ui_perf.backend_render_us, &render::ui_perf.backend_render_max_us,
				                         &render::ui_perf.backend_render_latency);
				return context.render();
			}();

			if (presented.failed)
			{
				handle_device_loss(presented.backend_code, "render");
				return;
			}

			if (_swap_chain) _prev_damage = next_prev;
			present(d3d_plan);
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
			core::recti next_prev;
			const auto d3d_plan = _swap_chain ? plan_d3d_damage(changed, next_prev) : d3d_damage_plan{};
			if (_swap_chain) _context->reset_damage_rects(d3d_plan.span());
			else _context->reset_damage(changed);
			const auto presented = _context->render();
			if (presented.failed)
			{
				handle_device_loss(presented.backend_code, "redraw");
				return;
			}

			if (_swap_chain) _prev_damage = next_prev;
			present(d3d_plan);
		}

		void resize(const core::sizei client, const bool minimized)
		{
			const auto changed = _extent != client;
			if (!changed) return;

			_extent = client;
			_full_frames_needed = swap_buffer_count;
			_prev_damage = {};
			if (_extent.is_empty() || minimized) return;

			if (_swap_chain)
			{
				const auto wanted = quantise_back_buffer_extent(_extent);
				const auto must_grow = _extent.cx > _buffer_extent.cx || _extent.cy > _buffer_extent.cy;
				const auto worth_shrinking = wanted.cx * 2 <= _buffer_extent.cx && wanted.cy * 2 <= _buffer_extent.cy;

				if (must_grow || worth_shrinking)
				{
					if (_context) _context->release_back_buffer_references();
					const auto hr = _swap_chain->ResizeBuffers(swap_buffer_count, wanted.cx, wanted.cy,
					                                           back_buffer_format, 0);
					if (FAILED(hr))
					{
						core::log(__FUNCTION__,
						          std::format("ResizeBuffers failed 0x{:08x}", static_cast<uint32_t>(hr)));
						handle_device_loss(hr, "ResizeBuffers");
					}
					else
					{
						_buffer_extent = wanted;
					}
				}
			}

			if (_context) _context->resize(_extent);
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
			poll_hidden_standby();
			return true;
		}

		void set_layer_alpha(const int alpha)
		{
			if (_context) _context->set_layer_alpha(alpha);
		}

		core::surface_ptr capture() const { return platform::capture_window_surface(_window.native_handle()); }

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
	static factories_ptr process_factories;

	bool backend_startup(const bool use_gpu)
	{
		process_factories = std::make_shared<factories>();
		if (!process_factories->init(use_gpu))
		{
			process_factories->destroy();
			process_factories.reset();
			return false;
		}

		// Initialisation succeeding is distinct from choosing the GPU. WARP/software mode is a
		// valid renderer and must not make render::startup report failure.
		return true;
	}

	void backend_shutdown()
	{
		if (process_factories)
		{
			process_factories->destroy();
			process_factories.reset();
		}
	}

	bool backend_recover_gpu()
	{
		return process_factories && process_factories->recover_gpu();
	}

	bool backend_downgrade()
	{
		if (!process_factories || process_factories->software_mode) return false;
		process_factories->downgrade_to_software();
		return true;
	}

	bool backend_gpu_active()
	{
		return process_factories && !process_factories->software_mode && process_factories->d3d_device != nullptr;
	}

	factories_ptr backend_factories()
	{
		return process_factories;
	}
}

render::window_device_ptr render::create_window_device(platform::window& window, const render::device_options& options)
{
	return window_device_ptr(new window_device(std::make_unique<window_device::impl>(window, options)));
}
