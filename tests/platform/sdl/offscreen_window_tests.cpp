// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026 Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: An offscreen window of the SDL backend, over SDL's offscreen video driver, which is a display with no
// screen: it is shown to the application - visible, painted and sized - as Windows' cloaked window is, and never to a
// display; and the windows of their own that stand in for its popups, which that driver cannot make.

#include "libdesktop/platform.h"
#include "test.h"
#include "window_internal.h"

#include <SDL3/SDL.h>

namespace
{
	// What a window heard, in order.
	class recorded_events final : public platform::window_events
	{
	public:
		std::vector<std::string> heard;

		bool key_down(const char32_t key, const platform::key_state keys, const bool system) override
		{
			heard.push_back(std::format("down {}{}{}", static_cast<uint32_t>(key), keys.repeat ? " repeat" : "",
			                            system ? " system" : ""));
			return true;
		}

		bool key_up(const char32_t key, platform::key_state, const bool system) override
		{
			heard.push_back(std::format("up {}{}", static_cast<uint32_t>(key), system ? " system" : ""));
			return true;
		}

		void pointer_move(const core::pointi loc, platform::key_state) override
		{
			heard.push_back(std::format("move {} {}", loc.x, loc.y));
		}

		void pointer_down(platform::pointer_button, const core::pointi loc, platform::key_state) override
		{
			heard.push_back(std::format("press {} {}", loc.x, loc.y));
		}

		void pointer_up(platform::pointer_button, const core::pointi loc, platform::key_state) override
		{
			heard.push_back(std::format("release {} {}", loc.x, loc.y));
		}

		void focus_changed(const bool has_focus) override { heard.push_back(has_focus ? "focus" : "blur"); }
	};

	// What SDL holds, handed to the window it names, as the event loop hands it.
	void deliver_posted_events()
	{
		SDL_PumpEvents();
		SDL_Event event{};
		while (SDL_PollEvent(&event))
			if (auto* const target = platform::sdl_detail::window_for(event.window.windowID)) target->dispatch(event);
	}

	void should_take_posted_input_through_the_event_queue()
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		const auto display = SDL_InitSubSystem(SDL_INIT_VIDEO);
		assert_equal(true, display, "the offscreen video driver starts where no display is");
		if (!display) return;
		const core::scope_exit quit([] { SDL_QuitSubSystem(SDL_INIT_VIDEO); });

		platform::window_options options;
		options.kind = platform::window_kind::app;
		options.offscreen = true;
		options.client_size = {240, 160};
		const auto events = std::make_shared<recorded_events>();
		const auto window = platform::create_window(options, events);
		assert_equal(true, window != nullptr, "an offscreen application window is created");
		if (!window) return;
		const core::scope_exit destroy([&] { window->destroy(); });
		window->set_bounds({10, 20, 250, 180}, true);
		deliver_posted_events();
		events->heard.clear();

		assert_equal(true, window->is_hidden_from_desktop(), "an offscreen window is kept from the desktop");
		const auto placement = window->placement();
		assert_equal(true, placement.bounds == window->bounds() && !placement.maximized,
		             "and returns, when restored, to where it is");

		assert_equal(true, window->post_focus(true), "the keyboard arriving is queued");
		assert_equal(true, window->post_key('A', true, false) && window->post_key('A', true, true), "a key and its repeat");
		assert_equal(true, window->post_key('A', false, false), "and its release");
		assert_equal(true, window->post_key(platform::keys::ALT, true, false) && window->post_key('X', true, false),
		             "a key with Alt held");
		window->post_key('X', false, false);
		window->post_key(platform::keys::ALT, false, false);
		assert_equal(true, window->post_pointer(platform::pointer_action::move, platform::pointer_button::left, {20, 30}),
		             "the pointer moving");
		window->post_pointer(platform::pointer_action::down, platform::pointer_button::left, {20, 30});
		window->post_pointer(platform::pointer_action::up, platform::pointer_button::left, {21, 31});
		assert_equal(true, events->heard.empty(), "nothing arrives until the queue is read");

		deliver_posted_events();
		const auto alt = static_cast<uint32_t>(platform::keys::ALT);
		const std::vector<std::string> expected{"focus",
		                                        "down 65",
		                                        "down 65 repeat",
		                                        "up 65",
		                                        std::format("down {} system", alt),
		                                        "down 88 system",
		                                        "up 88 system",
		                                        std::format("up {}", alt),
		                                        "move 20 30",
		                                        "press 20 30",
		                                        "release 21 31"};
		if (events->heard != expected)
		{
			std::printf("  heard %zu:\n", events->heard.size());
			for (const auto& heard : events->heard) std::printf("  heard: %s\n", heard.c_str());
		}
		assert_equal(true, events->heard == expected,
		             "each arrives through the queue, in order, as the keyboard and mouse send it");
	}

	void should_show_an_offscreen_window_to_the_application_and_never_to_a_display()
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		const auto display = SDL_InitSubSystem(SDL_INIT_VIDEO);
		assert_equal(true, display, "the offscreen video driver starts where no display is");
		if (!display) return;
		const core::scope_exit quit([] { SDL_QuitSubSystem(SDL_INIT_VIDEO); });

		platform::window_options options;
		options.kind = platform::window_kind::app;
		options.offscreen = true;
		options.client_size = {240, 160};
		const auto window = platform::create_window(options, std::make_shared<platform::window_events>());
		assert_equal(true, window != nullptr, "an offscreen application window is created");
		if (!window) return;
		const core::scope_exit destroy([&] { window->destroy(); });

		window->show(true);
		assert_equal(true, window->is_visible(), "it is visible to the application once shown");
		assert_equal(false, window->is_occluded(), "and paints, as a window on the desktop does");
		const auto native = std::any_cast<SDL_Window*>(window->native_handle());
		assert_equal(true, (SDL_GetWindowFlags(native) & SDL_WINDOW_HIDDEN) != 0, "while no display ever shows it");

		window->set_bounds({10, 20, 410, 320}, true);
		assert_equal(true, window->is_visible(), "placed visible, it stays so");
		assert_equal(true, window->client_extent() == core::sizei(400, 300), "and has its size once placed");

		window->show(false);
		assert_equal(false, window->is_visible(), "hidden, it is not visible");
	}

	void should_hit_resize_edges_only_for_custom_captions()
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		const auto display = SDL_InitSubSystem(SDL_INIT_VIDEO);
		assert_equal(true, display, "the offscreen video driver starts where no display is");
		if (!display) return;
		const core::scope_exit quit([] { SDL_QuitSubSystem(SDL_INIT_VIDEO); });
		const auto events = std::make_shared<recorded_events>();
		platform::window_options options;
		options.kind = platform::window_kind::app;
		options.offscreen = true;
		options.client_size = {640, 360};
		options.drawn_caption = true;
		const auto window = platform::create_window(options, events);
		assert_equal(true, window != nullptr, "the custom-caption window opens");
		if (!window) return;
		const auto native = std::any_cast<SDL_Window*>(window->native_handle());
		const auto* implementation = platform::sdl_detail::window_for(SDL_GetWindowID(native));
		assert_equal(true, implementation != nullptr, "the native hit-test callback has a window");
		if (!implementation) return;
		const auto extent = window->client_extent();
		const auto side = core::round(9 * window->scale());
		const auto y = extent.cy / 2;
		assert_equal(SDL_HITTEST_RESIZE_LEFT, implementation->hit_test({side - 1, y}),
		             "the left edge of the drawn client resizes");
		assert_equal(SDL_HITTEST_RESIZE_RIGHT, implementation->hit_test({extent.cx - side, y}),
		             "the right resize band starts inside the drawn client");
		assert_equal(SDL_HITTEST_NORMAL, implementation->hit_test({extent.cx - side - 1, y}),
		             "the inner part of a scrollbar remains interactive");
		assert_equal(SDL_HITTEST_RESIZE_BOTTOMRIGHT, implementation->hit_test({extent.cx - 1, extent.cy - 1}),
		             "the corner resizes diagonally");
		window->set_resize_scale(2);
		assert_equal(SDL_HITTEST_RESIZE_RIGHT, implementation->hit_test({extent.cx - core::round(18 * window->scale()), y}),
		             "the invisible band scales with large text");
		assert_equal(true, window->client_extent() == extent, "the band does not inset the client area");
		window->full_screen(true);
		const auto full = window->client_extent();
		assert_equal(SDL_HITTEST_NORMAL, implementation->hit_test({full.cx - 1, full.cy / 2}),
		             "a fullscreen window has no custom resize band");
		options.drawn_caption = false;
		const auto decorated = platform::create_window(options, events);
		assert_equal(true, decorated != nullptr, "a native-caption window opens too");
		if (!decorated) return;
		const auto handle = std::any_cast<SDL_Window*>(decorated->native_handle());
		const auto* decorated_window = platform::sdl_detail::window_for(SDL_GetWindowID(handle));
		const auto area = decorated->client_extent();
		assert_equal(true, decorated_window && decorated_window->hit_test({area.cx - 1, area.cy / 2}) == SDL_HITTEST_NORMAL,
		             "native decorations keep the resize band outside the client");
	}

	// The driver has no popup windows: a menu, its submenu and a tooltip are windows of their own there, placed where the
	// popups would be, painted and given input as any window, and destroyed with what they open from.
	void should_open_popups_the_driver_has_none_of()
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		const auto display = SDL_InitSubSystem(SDL_INIT_VIDEO);
		assert_equal(true, display, "the offscreen video driver starts where no display is");
		if (!display) return;
		const core::scope_exit quit([] { SDL_QuitSubSystem(SDL_INIT_VIDEO); });

		platform::window_options options;
		options.kind = platform::window_kind::app;
		options.offscreen = true;
		options.client_size = {240, 160};
		const auto window = platform::create_window(options, std::make_shared<platform::window_events>());
		assert_equal(true, window != nullptr, "an offscreen application window is created");
		if (!window) return;
		const core::scope_exit destroy([&] { window->destroy(); });
		window->set_bounds({100, 50, 340, 210}, true);

		const auto open = [](platform::window& parent, const bool menu, const std::shared_ptr<recorded_events>& events,
		                     const core::recti bounds)
		{
			platform::window_options popup;
			popup.kind = platform::window_kind::popup;
			popup.parent = &parent;
			popup.offscreen = true;
			popup.menu = menu;
			popup.can_focus = menu;
			popup.layered = !menu;
			auto result = platform::create_window(popup, events);
			if (result) result->set_bounds(bounds, true);
			return result;
		};

		const auto heard = std::make_shared<recorded_events>();
		const auto at = window->client_to_screen({30, 40});
		const auto menu = open(*window, true, heard, {at, core::sizei{80, 60}});
		assert_equal(true, menu != nullptr, "a menu opens");
		if (!menu) return;
		assert_equal(true, menu->kind() == platform::window_kind::popup, "as a popup");
		assert_equal(true, menu->is_visible() && menu->is_hidden_from_desktop(),
		             "shown to the application and kept from the display");
		assert_equal(true, menu->client_to_screen({}) == at && menu->client_extent() == core::sizei(80, 60),
		             "where in its window it was opened, at its size");
		const auto captured = platform::capture_window_surface(menu->native_handle());
		assert_equal(true, captured && captured->dimensions() == core::sizei(80, 60), "and is captured as drawn");

		const auto beside = menu->client_to_screen({70, 10});
		const auto submenu = open(*menu, true, std::make_shared<recorded_events>(), {beside, core::sizei{50, 40}});
		assert_equal(true, submenu && submenu->client_to_screen({}) == beside, "a submenu opens where its menu says");
		const auto tooltip = open(*window, false, std::make_shared<recorded_events>(), {at, core::sizei{60, 20}});
		assert_equal(true, tooltip && tooltip->is_visible() && tooltip->client_to_screen({}) == at,
		             "and a tooltip where its window says");

		menu->post_pointer(platform::pointer_action::move, platform::pointer_button::left, {10, 12});
		menu->post_pointer(platform::pointer_action::down, platform::pointer_button::left, {10, 12});
		menu->post_pointer(platform::pointer_action::up, platform::pointer_button::left, {10, 12});
		deliver_posted_events();
		const std::vector<std::string> pressed{"move 10 12", "press 10 12", "release 10 12"};
		assert_equal(true, heard->heard == pressed, "the menu takes input posted to it");

		window->destroy();
		assert_equal(false,
		             menu->is_visible() || (submenu && submenu->is_visible()) || (tooltip && tooltip->is_visible()),
		             "and each goes with the window it opened from");
	}
}

void register_offscreen_window_tests(test_registry& tests)
{
	tests.add("Should show an offscreen window to the application and never to a display",
	          should_show_an_offscreen_window_to_the_application_and_never_to_a_display);
	tests.add("Should take posted input through the event queue", should_take_posted_input_through_the_event_queue);
	tests.add("Should hit resize edges inside custom captions", should_hit_resize_edges_only_for_custom_captions);
	tests.add("Should open popups the driver has none of", should_open_popups_the_driver_has_none_of);
}
