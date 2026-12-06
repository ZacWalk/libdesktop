// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Drawing on a window's surface. A window device presents what is drawn to a
// platform::window - a swap chain on Direct3D, a present target on the software renderer - follows
// its size and scale, waits out the time nothing drawn could be seen, and survives a lost graphics
// device by drawing with the software renderer from then on.

#pragma once

#include "libdesktop/render/context.h"

namespace render
{
	// Process-wide renderer configuration: prefers passing options explicitly over mutating globals.
	struct startup_config
	{
		bool gpu = false;
		bool yuv_textures_allowed = true;
		void (*on_yuv_fault)() = nullptr;
		std::function<std::unique_ptr<surface_scaler>()> make_surface_scaler;
	};

	// Read-only view of the active renderer's runtime capabilities.
	struct renderer_capabilities
	{
		bool gpu_active = false;
		bool animations_enabled = false;
		bool yuv_textures_enabled = false;
		bool p010_textures_enabled = false;
	};

	// Chooses the renderer for the process, once, before the first device: Direct3D 11 where gpu is
	// asked for and works, otherwise the software renderer. Later calls change nothing.
	bool startup(bool gpu);
	bool startup(startup_config config);
	void shutdown();
	// False after startup(false), when Direct3D failed, and for the rest of the session after a loss.
	bool gpu_active();
	renderer_capabilities capabilities();

	// The text size everything is scaled from, in pixels at 96 DPI; default_font_size until set.
	// Every device follows a change, and its windows are repainted.
	void set_base_font_size(int size);
	int base_font_size();

	struct device_options
	{
		// Direct3D where the renderer has it; dialogs and popups draw with the software renderer.
		bool gpu = false;
		// Per-pixel alpha, presented as a layered window: a bubble.
		bool layered = false;
	};

	class window_device final
	{
	public:
		~window_device();
		window_device(const window_device&) = delete;
		window_device& operator=(const window_device&) = delete;

		// Draws a frame with draw, between begin_draw and the present, unless nothing drawn now could
		// be seen: then the device skips it and repaints the whole window once it can. Damage is in
		// client pixels; empty is the whole window, and pixels outside it must not depend on it.
		void paint(core::recti damage, core::function_ref<void(draw_context_device&)> draw);
		// Presents the last scene again without drawing it: its vertices or textures changed. Only changed, in
		// client pixels, need be painted again - the software renderer replays just that region - and
		// empty is the whole window.
		void redraw(core::recti changed = {});
		void resize(core::sizei client, bool minimized);
		void scale_changed(double scale);
		// A timer the device started on its window - its wait for the window to be seen again. True
		// when the id was the device's.
		bool timer(uint32_t id);
		// Sets the process-wide alpha of a layered presentation. Non-layered devices ignore it.
		void set_layer_alpha(int alpha);
		// Captures the rendered client surface (from the GPU swapchain/render target or software buffer) so
		// screenshots and agent mode keep working on backends like SDL_GPU/Metal where SDL_GetWindowSurface is null.
		core::surface_ptr capture() const;

		// The context layout measures with, and painting draws with; its metrics follow the scale.
		draw_context_device& context();

	private:
		struct impl;
		explicit window_device(std::unique_ptr<impl> state) noexcept;
		std::unique_ptr<impl> _impl;

		friend std::unique_ptr<window_device> create_window_device(platform::window&, const device_options&);
	};

	using window_device_ptr = std::unique_ptr<window_device>;

	window_device_ptr create_window_device(platform::window& window, const device_options& options);
}
