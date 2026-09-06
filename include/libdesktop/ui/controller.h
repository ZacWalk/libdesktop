// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Pointer hit-testing controllers and element hosts. Interactive UI in libdesktop has two distinct roles:
// retained focusable widgets (ui::control, discovered via visit_children and routed by ui::input_manager) and
// transient pointer-gesture handlers over custom-drawn regions (ui::controller, produced by element_host hit-testing
// and cached inside a hit_test_context stability rectangle).

#pragma once

#include "libdesktop/ui.h"

#include <optional>
#include <span>

namespace ui
{
	class controller;
	class elements;
	class element_host;
	class element_host_base;
	class scroll_map;
	struct hit_test_context;
	struct hover_bubble;

	using controller_ptr = std::unique_ptr<controller>;
	using elements_ptr = std::unique_ptr<elements>;

	enum class element_event_type
	{
		invoke,
		click,
		double_click,
		tick,
		populate,
		dpi_changed,
		initialise,
		update_command_state,
		free_graphics_resources,
	};

	// What an element or controller asks of the host it is drawn in. The host may coalesce the requests
	// with its own work, so they say what is needed rather than doing it.
	enum class host_invalid : uint32_t
	{
		none = 0,
		redraw = 1 << 0,
		layout = 1 << 1,
		// What is under the pointer may have changed, so the hit test runs again.
		controller = 1 << 2,
		tooltip = 1 << 3,
		// An animation is running, so the host keeps ticking.
		animations = 1 << 4,
	};

	constexpr host_invalid operator|(const host_invalid a, const host_invalid b) noexcept
	{
		return static_cast<host_invalid>(std::to_underlying(a) | std::to_underlying(b));
	}

	constexpr bool operator&&(const host_invalid a, const host_invalid b) noexcept
	{
		return (std::to_underlying(a) & std::to_underlying(b)) != 0;
	}

	// What happens to the elements of a host's tree, passed down from the host, which outlives them.
	// What happened to an element, and the host it happened in: null where no host sends it - an assistive technology's
	// invoke in a frame that hosts no element tree. The host is for the length of the event, never to keep.
	struct element_event
	{
		element_event_type type;
		element_host* host = nullptr;
	};

	// How many elements have been deleted so far, as a count that only grows: what keeps an element_id to find again
	// need look for it only once this has moved on.
	[[nodiscard]] uint64_t elements_released() noexcept;

	// Whether root, or anything under it, is the element with this id.
	[[nodiscard]] bool holds_element(const element& root, element_id id);
	// Root, or the element under it, with this id: null where there is none. What keeps an id finds the element again
	// with this when it needs it, for that use alone.
	[[nodiscard]] element* find_element(element& root, element_id id);

	struct interaction_context
	{
		const core::pointi loc;
		const core::pointi element_offset;
		const bool tracking;
		// Set by an element whose look changed, so its bounds are drawn again.
		bool redraw = false;
	};

	// Threaded through one hit test. It accumulates the region within which element_host may reuse the
	// controller the test produces: anything tested at higher precedence and passed over is cut out of
	// it, so moving the pointer onto that region forces a fresh test. Recording is a side effect of
	// testing, which is what stops a new tool from being hit tested but forgotten here.
	//
	// Every rect is device space, the space _loc is in.
	struct hit_test_context
	{
		hit_test_context(const core::pointi loc, const core::recti extent) : _loc(loc), _stability(extent) {}

		// The region a controller found at this location remains the right answer for.
		core::recti stability() const { return _stability; }

		// Answers whether the pointer is inside a region that takes precedence, so nothing beneath it
		// may claim the pointer. When it is not, the region is cut away instead.
		bool occluded(const core::recti bounds)
		{
			if (bounds.is_empty()) return false;
			if (bounds.contains(_loc)) return true;
			_stability.exclude(_loc, bounds);
			return false;
		}

		// For a region that was tested and missed by some other means, so it still has to be cut away.
		// Prefer occluded(): a caller that tests one way and records another can disagree with itself.
		void passed_over(const core::recti bounds)
		{
			if (!bounds.is_empty()) _stability.exclude(_loc, bounds);
		}

		// Narrows the region to one the answer provably cannot travel outside of, for a caller that has
		// already chosen between panes or regions rather than between overlapping targets.
		void confine(const core::recti bounds)
		{
			if (!bounds.is_empty()) _stability = _stability.intersection(bounds);
		}

	private:
		core::pointi _loc;
		core::recti _stability;
	};

	inline core::color handle_color(const bool selected, const bool hover, const bool tracking,
	                                const bool view_has_focus, const bool text_over,
	                                const core::color bg_clr = core::color(ui::style::colors.group_background))
	{
		if (tracking)
		{
			const auto clr = selected ? core::color(ui::style::colors.view_selected_background)
			                          : bg_clr.average(core::color(ui::style::colors.view_text));

			return clr.scale(hover ? 1.22f : 1.0f).aa(0.9f);
		}

		if (selected)
		{
			const auto clr = view_has_focus
			                     ? core::color(ui::style::colors.view_selected_background).scale(hover ? 1.22f : 1.0f)
			                     : bg_clr.average(core::color(ui::style::colors.view_selected_background))
			                           .scale(hover ? 1.33f : 1.0f);
			return clr.aa(0.9f);
		}

		if (hover)
		{
			const auto clr = bg_clr.average(core::color(ui::style::colors.view_text));
			return text_over ? clr.scale(0.8f).aa(0.9f) : clr.aa(0.9f);
		}

		return bg_clr.scale(text_over ? 1.22f : 1.44f).aa(0.9f);
	}

	// The looks the entries of every list, grid and strip are drawn in, so a state reads the same wherever it shows.
	// What is selected is full while the pane holding it has the keyboard and muted while it has not, so a
	// selection never reads as a hover; the pointer lightens it.
	inline core::color selection_fill(const bool pane_active, const bool hover = false)
	{
		return handle_color(true, hover, false, pane_active, true);
	}

	// What the pointer is over, when it is not selected.
	inline core::color hover_fill()
	{
		return handle_color(false, true, false, true, true);
	}

	// The band a drag from between entries draws over what it will take in.
	inline core::color marquee_fill(const float alpha)
	{
		return core::color(ui::style::colors.dialog_selected_background, alpha * 0.5f);
	}

	// Where the keyboard is, as a focused control shows it: a ring round what it is on, drawn inside its bounds where
	// there is no room outside them.
	inline void draw_keyboard_ring(render::draw_context& dc, const core::recti bounds, const bool inside = false)
	{
		const auto width = std::max(1, core::round(2 * dc.scale_factor));
		const auto c = core::color(ui::style::colors.dialog_selected_background, dc.colors.alpha);
		if (inside) dc.draw_border(bounds.inflate(-width), bounds, c, c);
		else dc.draw_border(bounds, bounds.inflate(width), c, c);
	}

	// What an area with nothing to show says in its place - a list not yet filled, a search that found nothing, a
	// view still reading - in one look wherever it shows: faint, centred both ways, wrapping where it must.
	inline void draw_empty_message(render::draw_context& dc, const core::recti bounds, const std::string_view message)
	{
		dc.draw_text(message, bounds, render::font_face::dialog, render::text_style::multiline_center,
		             core::color(dc.colors.foreground, dc.colors.alpha * 0.6f), {});
	}

	// Every draggable splitter draws through this so the handle and its hover and drag highlights
	// are identical wherever a pane can be resized.
	inline void draw_splitter_handle(render::draw_context& dc, const core::recti bounds, const int splitter_thickness,
	                                 const bool active, const bool tracking, const bool horizontal = false)
	{
		const auto scale1 = core::round(1 * dc.scale_factor);
		const auto visual_thickness = std::max(scale1, splitter_thickness);
		const auto handle_margin = tracking || active ? scale1
		                                              : std::max(scale1, core::mul_div(visual_thickness, 2, 9));

		core::recti draw_bounds;
		if (horizontal)
		{
			const auto visual_top = bounds.top + (bounds.height() - visual_thickness) / 2;
			draw_bounds.left = bounds.left + dc.handle_cxy;
			draw_bounds.right = bounds.right - dc.handle_cxy;
			draw_bounds.top = visual_top + handle_margin;
			draw_bounds.bottom = visual_top + visual_thickness - handle_margin;
		}
		else
		{
			const auto visual_left = bounds.left + (bounds.width() - visual_thickness) / 2;
			draw_bounds.left = visual_left + handle_margin;
			draw_bounds.right = visual_left + visual_thickness - handle_margin;
			draw_bounds.top = bounds.top + dc.handle_cxy;
			draw_bounds.bottom = bounds.bottom - dc.handle_cxy;
		}

		if ((horizontal ? draw_bounds.width() : draw_bounds.height()) > 8)
		{
			dc.draw_rounded_rect(draw_bounds, core::color(0x000000, dc.colors.alpha * dc.colors.bg_alpha), dc.padding1);
		}

		if (active)
		{
			const auto clr = handle_color(false, active, tracking, dc.frame_has_focus, false).aa(dc.colors.alpha);
			dc.draw_rounded_rect(draw_bounds.inflate(-scale1), clr, dc.padding1);
		}
	}

	// A gesture over custom-drawn content: the pointer's press, drag and release, and the hover before them. Its
	// element_host owns it while the pointer is over its region, and it refers to that host, which lets it go before
	// tearing anything down. One made for an element names it as its target, and may refer to that element and to
	// what holds it: deleting the element, or anything that holds it, lets the gesture go first. Letting go is in two
	// steps. released() runs as the host lets go, while the host, the target and what holds them are all still there:
	// what a gesture undoes - a highlight, a drag half done, a splitter's state - it undoes there. Its destructor may
	// run later, once the event that let it go has returned, when they may have gone, so it reaches none of them. One
	// with no target refers only to what outlives its host.
	class controller : public platform::deferred_deletion<controller>
	{
	protected:
		element_host& _host;
		// The controller's own region: what it paints over, and what a release has to land in for the
		// gesture to count. Never the region the host caches it for -- that is hit_test_context's job,
		// and clipping this to it silently drops clicks and hover highlights on a partly covered target.
		core::recti _bounds;
		core::pointi _last_loc;
		core::pointi _start_loc;
		float _alpha = 1.0f;

	public:
		controller(element_host& host, const core::recti bounds) : _host(host), _bounds(bounds) {}
		controller(element_host& host, const element& target, const core::recti bounds);

		~controller() override;
		controller(const controller&) = delete;
		controller& operator=(const controller&) = delete;

		element_host& host() const { return _host; }
		const core::recti bounds() const { return _bounds; }
		// The element the gesture acts on, or 0 for one that acts on what outlives it.
		element_id target() const { return _target; }

		virtual void draw(render::draw_context& /*rc*/) {}

		virtual platform::cursor cursor() const { return platform::cursor::normal; }

		// All pointer, keyboard, escape and tick notifications arrive through one typed variant event. Returns true
		// when handled (meaningful for key_event and escape_event).
		virtual bool on_event(const controller_event& /*e*/) { return false; }

		// Delivers an event to this controller, recording _start_loc/_last_loc on a left press before dispatching.
		bool send_event(const controller_event& e)
		{
			if (const auto* down = std::get_if<pointer_down_event>(&e);
			    down && down->button == platform::pointer_button::left)
				_last_loc = _start_loc = down->loc;
			return on_event(e);
		}

		virtual void popup_from_location(hover_bubble& /*hover*/) {}

	private:
		element_id _target = 0;
	};

	// What an element reports its own changes to: the host it is drawn in, or a model standing in
	// for one.
	class element_host_base
	{
	public:
		// Stops the fades of the elements drawn in it, which could outlast it where they are kept elsewhere.
		virtual ~element_host_base();
		virtual void invalidate_element(const element& e) = 0;
		virtual void invalidate(ui::host_invalid what) = 0;
		// Non-RTTI downcast for hosts that inherit ui::element_host.
		virtual const element_host* as_element_host() const noexcept { return nullptr; }
	};

	// A frame host whose content is a tree of elements. It hit tests the pointer into a controller and
	// keeps that controller for as long as the hit test says it remains the answer - and its target, where it names
	// one, is still in the tree.
	class element_host : public ui::frame_host, public element_host_base
	{
		controller_ptr _active_controller;
		// How many elements had been released when the active controller's target was last found in the tree.
		uint64_t _controller_checked = 0;

		// Lets go of a gesture whose target has left the tree: looked for only once an element has gone since.
		void check_controller()
		{
			if (!_active_controller || _active_controller->target() == 0) return;
			const auto released = elements_released();
			if (released == _controller_checked) return;
			_controller_checked = released;
			if (holds(_active_controller->target())) return;
			_active_controller.reset();
			_controller_invalid = true;
			_tracking = false;
		}

		void set_active_controller(controller_ptr next)
		{
			_active_controller = std::move(next);
			_controller_checked = elements_released();
		}

	public:
		element_host* as_element_host() noexcept override { return this; }
		const element_host* as_element_host() const noexcept override { return this; }

	protected:
		core::sizei _extent;

		bool _show_cursor = true;
		bool _hover = false;
		bool _tracking = false;
		bool _controller_invalid = false;
		core::recti _controller_bounds;
		core::recti _tooltip_bounds;

		platform::cursor _cursor = platform::cursor::normal;

	public:
		core::sizei extent() const { return _extent; }
		// The controller the pointer is over, or holds; null over nothing that takes it, or once its target has gone.
		controller* active_controller()
		{
			check_controller();
			return _active_controller.get();
		}
		// How far the pointer may move before it is hit tested again: the controller's own bounds, less what the
		// test passed over.
		core::recti controller_bounds() const { return _controller_bounds; }
		// Forgets the controller, so the pointer's next move tests again. A host destroyed in place - on the stack, or as a
		// member - calls this before it tears down what its gesture can refer to, as ui::shell does; one deleted does it
		// as it is released.
		void reset_controller()
		{
			_active_controller.reset();
			_controller_invalid = true;
		}
		// Lets c go, where it is this host's gesture: what deletes the element c acts on calls this first.
		void drop_controller(const controller& c) noexcept
		{
			if (_active_controller.get() != &c) return;
			_active_controller.reset();
			_controller_invalid = true;
			_tracking = false;
		}
		// A tooltip shown stays while the pointer is within bounds, and goes once it leaves.
		void tooltip_bounds(const core::recti bounds) { _tooltip_bounds = bounds; }

		// The element with this id in the tree this host offers (visit_elements), or null; and whether there is one.
		element* find(const element_id id)
		{
			element* found = nullptr;
			visit_elements([&](element& root, core::pointi)
			{
				if (!found) found = find_element(root, id);
			});
			return found;
		}
		template <class T> T* find(const element_id id) { return dynamic_cast<T*>(find(id)); }
		bool holds(const element_id id) { return find(id) != nullptr; }

		virtual void track_menu(core::recti bounds, const std::vector<ui::command_ptr>& commands) = 0;
		virtual void controller_changed() = 0;
		// A host with no window yet, or none any more, answers ui::no_frame(). Everything below uses this without
		// checking, and so may every caller.
		virtual ui::frame& frame() const = 0;
		virtual ui::frame& owner() = 0;
		virtual controller_ptr controller_from_location(core::pointi loc, hit_test_context& ctx) = 0;

		// After a scroll of content holding controls or frames: they are found again where they now are.
		virtual void scroll_controls() { frame().layout(); }

		// The modal drag of files out of the window. Virtual so that a test host can stand in for it.
		virtual platform::drop_effect perform_drag(const std::vector<core::file_path>& files,
		                                           const std::vector<core::folder_path>& folders)
		{
			return platform::perform_drag(frame().handle(), files, folders);
		}

		// Each handler below is an event of its own where nothing opened one - a test driving the host - so what a gesture
		// deletes, itself included, goes once the handler has returned (platform::dispatch_scope).
		void update_controller(const core::pointi loc)
		{
			const platform::dispatch_scope dispatching;
			check_controller();

			if (!_tooltip_bounds.is_empty() && !_tooltip_bounds.contains(loc))
			{
				_tooltip_bounds.clear();
				invalidate(ui::host_invalid::tooltip);
			}

			if (!_tracking && (_controller_invalid || !_controller_bounds.contains(loc)))
			{
				_active_controller.reset();

				hit_test_context ctx{loc, core::recti(_extent)};
				set_active_controller(controller_from_location(loc, ctx));
				_controller_invalid = false;

				auto cursor = platform::cursor::normal;

				if (_active_controller)
				{
					_active_controller->send_event(pointer_move_event{{.loc = loc}});
					if (_active_controller) cursor = _active_controller->cursor();
				}

				_cursor = cursor;
				// The controller answers for its own region; the hit test answers for how far that answer
				// travels. An empty rect here is the idiom for re-testing on every move, which is what a
				// controller standing in for whatever happens to be under the pointer wants.
				_controller_bounds = _active_controller ? _active_controller->bounds().intersection(ctx.stability())
				                                        : core::recti{};
				controller_changed();
				frame().invalidate();
			}
		}

		bool on_event(const frame_event& event) override
		{
			return ui::dispatch(event, [this](const destroy_event&) { _active_controller.reset(); },
			                    [this](const pointer_down_event& e)
			{
				const platform::dispatch_scope dispatching;
				update_controller(e.loc);
				if (e.button == platform::pointer_button::left) update_tracking(e.loc, true);
				if (auto* const c = active_controller()) c->send_event(e);
				update_cursor();
			},
			                    [this](const pointer_up_event& e)
			{
				const platform::dispatch_scope dispatching;
				const auto left = e.button == platform::pointer_button::left;
				if (left) update_tracking(e.loc, false);

				if (auto* const c = active_controller()) c->send_event(e);

				// A release sometimes shows a dialog, so the pointer is tested again where it is now.
				if (left) update_controller(frame().cursor_location());
			},
			                    [this](const double_click_event& e)
			{
				const platform::dispatch_scope dispatching;
				update_controller(e.loc);
				if (auto* const c = active_controller()) c->send_event(e);
			},
			                    [this](const pointer_move_event& e)
			{
				const platform::dispatch_scope dispatching;
				update_tracking(e.loc, e.captured);
				update_controller(e.loc);
				if (auto* const c = active_controller()) c->send_event(e);
				update_cursor();
			},
			                    [this](const pointer_leave_event&)
			{
				const platform::dispatch_scope dispatching;
				update_controller({-1, -1});
				_hover = false;
			}, [this](const capture_lost_event&)
			{
				const platform::dispatch_scope dispatching;
				_tracking = false;
				reset_controller();
				update_cursor();
			});
		}

		void update_tracking(const core::pointi loc, const bool is_tracking)
		{
			_hover = core::recti(_extent).contains(loc);
			_tracking = is_tracking;
		}

		bool escape_controller()
		{
			const platform::dispatch_scope dispatching;
			auto* const c = active_controller();
			if (!c || !c->send_event(escape_event{})) return false;

			if (_tracking)
			{
				// The button is still down -- _tracking is what says so -- and the cancelled controller is
				// the one that must receive its own release. Replacing it here handed that release to a
				// fresh controller with no memory of the cancel, which then performed the very gesture
				// Escape had just refused: a rubber-band selection cancelled mid-drag was replaced on
				// release by the single item under the pointer. The re-test happens once the button is up.
				_controller_invalid = true;
			}
			update_cursor();
			return true;
		}

		bool key_down_controller(const platform::key key, const platform::key_state keys)
		{
			const platform::dispatch_scope dispatching;
			auto* const c = active_controller();
			return _tracking && c && c->send_event(key_event{key, keys});
		}

		void update_cursor()
		{
			if (auto* const c = active_controller())
			{
				_cursor = c->cursor();
			}

			frame().set_cursor(_show_cursor ? _cursor : platform::cursor::none);
		}

		void show_cursor(const bool show)
		{
			if (_show_cursor != show)
			{
				_show_cursor = show;
				update_cursor();
			}
		}

		bool show_cursor() const { return _show_cursor; }

	protected:
		// Deleted, it lets its gesture go while all of it is still there, since the gesture can refer to any of it.
		void released() noexcept override { reset_controller(); }
	};

}
