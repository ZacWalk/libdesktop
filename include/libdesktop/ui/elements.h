// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The element tree (ui::element, ui::elements, panel_element, text/link/divider/padding
// elements) layered over controller.h, scroller.h, and flex.h.

#pragma once

#include "libdesktop/ui/controller.h"
#include "libdesktop/ui/flex.h"
#include "libdesktop/ui/scroller.h"

#include <algorithm>
#include <array>
#include <vector>

namespace ui
{
	// What a window does with an element it finds in its host's tree: nothing, for content its host draws
	// and hit tests; give it the pointer and the keyboard, for a drawn control; or give it the pointer, the keyboard,
	// ticks and paint for its own host, for a pane (ui/pane.h).
	enum class element_kind : uint8_t
	{
		content,
		control,
		pane,
	};

	// Distinguishes built-in non-control content types (text/link) from generic content without RTTI.
	enum class content_kind : uint8_t
	{
		generic,
		text,
		link,
		// A ui::selectable_text: text an agent reads, with the links it holds.
		selectable_text,
	};

	class element : public platform::deferred_deletion<element>
	{
	public:
		// invalidate_slack value meaning "not known yet, or wider than a byte can describe", which makes
		// invalidate_bounds ask for the whole frame.
		static constexpr uint8_t unknown_invalidate_slack = 255;

		core::recti bounds;
		element_padding padding{3, 3};
		element_padding margin{0, 0};
		flex_item_layout flex;
		element_style style = element_style::visible;
		element_kind kind = element_kind::content;

		// How far outside bounds this element paints, in device pixels. Maintained at draw time because
		// padding is logical and only becomes device pixels once the scale factor is known.
		mutable uint8_t invalidate_slack = unknown_invalidate_slack;

	private:
		// Packed into the alignment gap between invalidate_slack and background_color (zero size cost).
		content_kind _content_kind = content_kind::generic;

	public:
		[[nodiscard]] content_kind element_content() const noexcept { return _content_kind; }

		// The colour the background shows now: what the style asks for, reached through a fade where the element
		// changed under a host.
		core::color background_color;

		element() noexcept = default;

		explicit element(const element_style style_in) noexcept : style(style_in | element_style::visible) {}

		explicit element(const element_options& options) noexcept :
			flex(options.flex), style(options.style | element_style::visible)
		{
		}

		element(const element&) noexcept = delete;
		element& operator=(const element&) noexcept = delete;
		element(element&&) noexcept = delete;
		element& operator=(element&&) noexcept = delete;
		virtual ~element() noexcept;

		core::color calc_background_color(const render::draw_context& dc) const
		{
			auto c = background_color;
			c.a = background_color.a * dc.colors.alpha;
			return c;
		}

		// The rectangle a partial repaint must cover to redraw this element completely. Empty means the
		// whole frame, which is what an unknown slack falls back to.
		core::recti invalidate_bounds(const core::pointi element_offset = {}) const
		{
			if (invalidate_slack == unknown_invalidate_slack) return {};
			return bounds.offset(element_offset).inflate(invalidate_slack);
		}

		void render_background(render::draw_context& dc, const core::pointi element_offset) const
		{
			render_background(dc, element_offset, calc_background_color(dc));
		}

		// The background in a colour the element chooses for a state of its own - a selection drawn for the pane it
		// is in - with the same corners and repaint margin as its own.
		void render_background(render::draw_context& dc, const core::pointi element_offset, const core::color bg) const
		{
			const auto pad = padding * dc.scale_factor;

			// draw_rounded_rect grows its fill by round(0.8333 * (radius + 2) - radius), which is at most
			// 2 for any radius. Recorded even when nothing is drawn, so the first hover already knows it.
			const auto slack = std::max(pad.cx, pad.cy) + 2;
			invalidate_slack = slack < unknown_invalidate_slack ? static_cast<uint8_t>(slack)
			                                                    : unknown_invalidate_slack;

			if (bg.a > 0.0f)
			{
				dc.draw_rounded_rect(bounds.offset(element_offset).inflate(pad.cx, pad.cy), bg, dc.padding1);
			}
		}

		core::sizei porch() const { return {padding.cx + margin.cx, padding.cy + margin.cy}; }

		// Whether a press at loc is the element's or what it holds acts on, so a window that moves by the rest of
		// its ground leaves it alone.
		virtual bool is_control_area(const core::pointi loc, const core::pointi element_offset) const
		{
			if (!is_visible()) return false;
			if (bounds.contains(loc - element_offset) && (can_invoke() || has_tooltip())) return true;

			auto found = false;
			const auto offset = element_offset + children_offset();

			visit_children([&](element& c)
			{
				if (!found) found = c.is_control_area(loc, offset);
			});

			return found;
		}

		// Draws the element at its bounds moved by element_offset, where its content coordinates sit in the
		// frame, and what it holds over that: an element that draws something of its own as well calls
		// render_children for what visit_children names.
		virtual void render(render::draw_context& dc, const core::pointi element_offset) const
		{
			render_children(dc, element_offset);
		}

		virtual core::sizei measure(render::measure_context& /*mc*/, const int /*width_limit*/) const { return {}; }

		// Places the element, and whatever it holds, in content coordinates.
		virtual void layout(render::measure_context& /*mc*/, const core::recti bounds_in) { bounds = bounds_in; }

		virtual void tooltip(hover_bubble& /*hover*/, const core::pointi /*loc*/,
		                     const core::pointi /*element_offset*/) const
		{
		}

		virtual void hover(interaction_context& /*ic*/) {}

		virtual void dispatch_event(const element_event& /*event*/) {}

		// What the element holds, in the order it draws them, which is the order Tab visits the controls
		// among them. A frame finds its drawn controls and frame elements through this, so an element that
		// holds either names it here.
		virtual void visit_children(core::function_ref<void(element&)> /*visit*/) const {}

		// Where what it holds sits against the element's own content coordinates: an element that scrolls
		// what it holds moves it by its scroll.
		virtual core::pointi children_offset() const { return {}; }

		// True for a container (such as a scrolled region) that clips what it holds to its own bounds, so
		// controls scrolled out of sight are not hit-tested outside the viewport.
		virtual bool clips_children() const { return false; }

		// Brings target (in this element's content coordinates, before children_offset()) into view where
		// this element scrolls; answers true if the scroll offset changed.
		virtual bool reveal_rect(core::recti /*target*/) { return false; }

		// Offered a wheel turned over loc: an element that scrolls what it shows takes it, and answers true.
		// One that holds others offers it to them.
		virtual bool wheel(const core::pointi loc, const core::pointi element_offset, const int delta)
		{
			auto taken = false;
			const auto offset = element_offset + children_offset();

			visit_children([&](element& c)
			{
				if (!taken && c.is_visible()) taken = c.wheel(loc, offset, delta);
			});

			return taken;
		}

		// A key the control with the keyboard did not take, offered to each element holding that control, innermost
		// first: one that answers keys for everything it holds - a tab view's Ctrl+Tab - takes it and answers true.
		virtual bool key_from_within(const platform::key /*key*/, const platform::key_state /*keys*/) { return false; }

		// Draws the visible elements visit_children names.
		void render_children(render::draw_context& dc, core::pointi element_offset) const;

		// What a press, a hover or a tooltip at loc goes to: the element's own controller, or by default the
		// first that a visible element it holds offers.
		virtual controller_ptr controller_from_location(element_host& host, core::pointi loc,
		                                                core::pointi element_offset, hit_test_context& ctx);

		bool is_style_bit_set(const element_style mask) const { return style && mask; }

		// As set_style_bit, the background fading to its new colour in view, which outlives the element.
		void set_style_bit(element_style mask, bool state, element_host_base& view);
		void update_background_color();
		void cancel_background_animation();
		void set_style_bit(element_style mask, bool state);

		bool can_invoke() const { return is_style_bit_set(element_style::can_invoke); }

		bool has_tooltip() const { return is_style_bit_set(element_style::has_tooltip); }

		bool is_visible() const { return is_style_bit_set(element_style::visible); }

		void is_visible(const bool visible) { set_style_bit(element_style::visible, visible); }

		// Whether the element itself takes input. One that does not disables everything it holds.
		bool is_enabled() const { return !is_style_bit_set(element_style::disabled); }

		void enable(const bool enable)
		{
			if (is_enabled() == enable) return;
			set_style_bit(element_style::disabled, !enable);
			enabled_changed();
		}

		virtual void enabled_changed() {}

		[[nodiscard]] element_id id() const noexcept { return _id; }

	protected:
		// Deleted, it lets go first the gestures acting on it or on anything it holds, while all of it is there.
		void released() noexcept override;
		void set_content_kind(const content_kind k) noexcept { _content_kind = k; }

	private:
		const element_id _id = next_id();
		static element_id next_id() noexcept;
	};

	struct flex_layout_result
	{
		std::vector<core::recti> layout_bounds;
		core::sizei extent;
	};

	flex_layout_result calc_flex_layout(std::span<const element_ptr> elements, render::measure_context& mc,
	                                    core::sizei available, const flex_container_layout& container);
	flex_layout_result calc_flex_layout(std::span<element* const> elements, render::measure_context& mc,
	                                    core::sizei available, const flex_container_layout& container);

	core::sizei layout_flex_elements(std::span<const element_ptr> elements, render::measure_context& mc,
	                                 core::recti bounds, const flex_container_layout& container);
	core::sizei layout_flex_elements(std::span<element* const> elements, render::measure_context& mc,
	                                 core::recti bounds, const flex_container_layout& container);

	class elements : public element
	{
	protected:
		std::vector<element_ptr> _children;

	public:
		flex_container_layout flex_container;

		elements() noexcept = default;

		explicit elements(const element_options& options) noexcept : element(options)
		{
			style &= ~element_style::fixed_measure_height;
		}

		explicit elements(std::vector<element_ptr> children) noexcept : _children(std::move(children)) {}

		bool is_empty() const { return _children.empty(); }

		void clear() { _children.clear(); }

		size_t size() const { return _children.size(); }

		void render(render::draw_context& dc, const core::pointi offset) const override
		{
			if (std::ranges::any_of(_children, [](const element_ptr& e) { return e->is_visible(); }))
			{
				render_background(dc, offset);

				for (const auto& e : _children)
				{
					if (e->is_visible())
					{
						e->render(dc, offset);
					}
				}
			}
		}

		void add(element_ptr v) { _children.emplace_back(std::move(v)); }

		void add(std::vector<element_ptr> vals)
		{
			if (!vals.empty())
			{
				_children.reserve(_children.size() + vals.size());
				for (auto& v : vals) _children.emplace_back(std::move(v));
			}
		}

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			return calc_flex_layout(_children, mc, {width_limit, -1}, flex_container).extent;
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			update_style_from_children();
			bounds = bounds_in;
			layout_flex_elements(_children, mc, bounds, flex_container);
		}

		void update_style_from_children()
		{
			auto has_tooltip = false;
			auto can_invoke = false;

			for (const auto& c : _children)
			{
				has_tooltip |= c->has_tooltip();
				can_invoke |= c->can_invoke();
			}

			set_style_bit(element_style::has_tooltip, has_tooltip);
			set_style_bit(element_style::can_invoke, can_invoke);
		}

		void tooltip(hover_bubble& hover, const core::pointi loc, const core::pointi element_offset) const override
		{
			each_child([&](element& c)
			{
				if (c.is_visible() && c.bounds.offset(element_offset).contains(loc))
					c.tooltip(hover, loc, element_offset);
			});
		}

		void hover(interaction_context& ic) override
		{
			each_child([&ic](element& c) { c.hover(ic); });
		}

		void dispatch_event(const element_event& event) override
		{
			each_child([&event](element& c) { c.dispatch_event(event); });
		}

		void visit_children(core::function_ref<void(element&)> visit) const override
		{
			each_child([&visit](element& c) { visit(c); });
		}

	protected:
		// Calls f with each child in order, even as what it calls adds to, takes from or clears the children - a click
		// that rebuilds the list it is in: the walk is over the children there as it began, passing over any let go of
		// meanwhile, whose deletion waits for the walk to end, and leaving any added to the next.
		template <class F> void each_child(F&& f) const
		{
			const platform::dispatch_scope walking;
			constexpr size_t held_inline = 16;
			std::array<element*, held_inline> inline_children{};
			std::vector<element*> more_children;
			const auto count = _children.size();
			auto* snapshot = inline_children.data();
			if (count > held_inline)
			{
				more_children.resize(count);
				snapshot = more_children.data();
			}
			for (size_t i = 0; i < count; ++i) snapshot[i] = _children[i].get();

			for (size_t i = 0; i < count; ++i)
			{
				auto* const c = snapshot[i];
				if (!c) continue;
				const auto unmoved = i < _children.size() && _children[i].get() == c;
				if (!unmoved && std::ranges::none_of(_children, [c](const element_ptr& e) { return e.get() == c; }))
					continue;
				f(*c);
			}
		}
	};

	// The common panel's background colour for the active palette, and drawing it with the same
	// rounded corners as panel_element.
	[[nodiscard]] inline core::color panel_background_color() noexcept
	{
		return core::color(0.0f, 0.0f, 0.0f, style::is_light() ? 0.055f : 0.222f);
	}

	inline void draw_panel_background(render::draw_context& dc, const core::recti r)
	{
		auto c = panel_background_color();
		c.a *= dc.colors.alpha;
		dc.draw_rounded_rect(r, c, dc.padding1);
	}

	class panel_element : public elements
	{
	public:
		static constexpr int content_padding = 8;
		static constexpr int spacing = 8;

		explicit panel_element(const element_options& options = flex_item::stretch) :
			elements(options | element_style::background)
		{
			padding(0);
			margin(0);
			flex_container.padding = {content_padding, content_padding};
			update_background_color();
		}

		void render(render::draw_context& dc, const core::pointi offset) const override
		{
			const auto panel = bounds.offset(offset);
			if (panel.is_empty() || !dc.clip_bounds().intersects(panel) ||
			    std::ranges::none_of(_children, [](const element_ptr& child) { return child && child->is_visible(); }))
				return;
			auto bg = panel_background_color();
			bg.a *= dc.colors.alpha;
			render_background(dc, offset, bg);
			const render::scoped_clip clip(dc, panel);
			render_children(dc, offset);
		}
	};

	// Zero-overhead RAII origin/style shift on a draw_context: every draw call made while alive has its
	// coordinates offset by origin, and clip_bounds() answers in local coordinates.
	class offset_draw_context final : core::no_copy
	{
		render::draw_context& _dc;
		core::pointi _saved_origin;
		bool _saved_in_offset;
		render::color_style _saved_colors;
		bool _saved_focus;

	public:
		render::color_style& colors;
		bool& frame_has_focus;

		offset_draw_context(render::draw_context& dc, const core::pointi origin) noexcept :
			_dc(dc), _saved_origin(dc.origin()), _saved_in_offset(dc.in_offset()), _saved_colors(dc.colors),
			_saved_focus(dc.frame_has_focus), colors(dc.colors), frame_has_focus(dc.frame_has_focus)
		{
			_dc.set_origin(_saved_origin + origin);
			_dc.set_in_offset(true);
		}

		~offset_draw_context() noexcept
		{
			_dc.set_origin(_saved_origin);
			_dc.set_in_offset(_saved_in_offset);
			_dc.colors = _saved_colors;
			_dc.frame_has_focus = _saved_focus;
		}

		void clear(const core::color c) { _dc.clear(c); }
		operator render::draw_context&() const noexcept { return _dc; }
	};

	// What a hover shows in a bubble and where: the content, the bounds it points at, the region
	// it stays valid for, and the command it describes, whose tooltip the host supplies.
	struct hover_bubble
	{
		static constexpr int default_preferred_size = 300;

		elements_ptr elements;
		core::recti window_bounds;
		core::recti active_bounds;
		// How long the pointer rests before the host shows the bubble.
		std::chrono::milliseconds active_delay{};
		int x_focus = -1;
		int preferred_size = default_preferred_size;
		bool horizontal = false;
		// The command the hover describes, whose name, keys and why it is dimmed the bubble shows.
		command_ptr command;

		hover_bubble() = default;

		bool is_empty() const { return elements == nullptr || elements->is_empty(); }

		void clear()
		{
			elements = std::make_unique<ui::elements>();
			window_bounds.clear();
			active_bounds.clear();
			x_focus = -1;
			preferred_size = default_preferred_size;
			horizontal = false;
			command.reset();
		}
	};

	class clickable_controller final : public controller
	{
		element& _element;
		const core::pointi _element_offset;
		bool _tracking = false;
		bool _hover = false;
		bool _can_click = false;

	public:
		clickable_controller(element_host& host, element& e, const core::pointi element_offset) :
			controller(host, e, e.bounds.offset(element_offset)), _element(e), _element_offset(element_offset),
			_can_click(e.can_invoke())
		{
			update_highlight();
		}

		// For an element the controller owns only part of, such as one tile of a grid. The bounds are
		// the part, not the element clipped by what covers it -- clipping here drops the click.
		clickable_controller(element_host& host, element& e, const core::pointi element_offset,
		                     const core::recti bounds) :
			controller(host, e, bounds), _element(e), _element_offset(element_offset), _can_click(e.can_invoke())
		{
			update_highlight();
		}

	protected:
		void released() noexcept override
		{
			_tracking = false;
			interaction_context ic{{-1, -1}, _element_offset, _tracking};
			_element.hover(ic);
			_hover = false;
			update_highlight();
		}

	public:
		bool on_event(const controller_event& event) override
		{
			return ui::dispatch(
				event,
				[this](const pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_last_loc = e.loc;
				_hover = _bounds.contains(e.loc);
				_tracking = true;
				interaction_context ic{e.loc, _element_offset, _tracking};
				update_highlight();
				_element.hover(ic);

				if (ic.redraw) _host.frame().invalidate(_element.invalidate_bounds(_element_offset));
			},
				[this](const pointer_move_event& e)
			{
				_last_loc = e.loc;
				_hover = _bounds.contains(e.loc);
				interaction_context ic{e.loc, _element_offset, _tracking};
				update_highlight();
				_element.hover(ic);

				if (ic.redraw) _host.frame().invalidate(_element.invalidate_bounds(_element_offset));
			},
				[this](const pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_last_loc = e.loc;
				_hover = _bounds.contains(e.loc);
				const auto can_invoke = _tracking && _hover && _can_click;
				_tracking = false;
				interaction_context ic{e.loc, _element_offset, _tracking};
				update_highlight();
				_element.hover(ic);

				if (ic.redraw) _host.frame().invalidate(_element.invalidate_bounds(_element_offset));

				if (can_invoke)
				{
					const element_event e1{element_event_type::click, &_host};
					const element_event e2{element_event_type::invoke, &_host};

					_element.dispatch_event(e1);
					_element.dispatch_event(e2);
				}
			},
				[this](const double_click_event& pointer)
			{
				if (pointer.button != platform::pointer_button::left) return;
				if (_can_click)
				{
					const element_event e{element_event_type::double_click, &_host};
					_element.dispatch_event(e);
				}
			},
				// Escape cancels a press the same way it cancels a drag. The button is still down, and the
				// release that follows must not invoke an action the user has just backed out of - by then
				// Escape may have changed the view the click was made in.
				[this](const escape_event&) -> bool
			{
				if (!_tracking) return false;

				_tracking = false;
				_hover = false;
				interaction_context ic{{-1, -1}, _element_offset, _tracking};
				update_highlight();
				_element.hover(ic);

				if (ic.redraw) _host.frame().invalidate(_element.invalidate_bounds(_element_offset));

				return true;
			});
		}

		platform::cursor cursor() const override
		{
			return _can_click ? platform::cursor::link : platform::cursor::normal;
		}

		void popup_from_location(hover_bubble& hover) override { _element.tooltip(hover, _last_loc, _element_offset); }

		void update_highlight() const
		{
			if (_element.is_style_bit_set(element_style::hover) != _hover)
			{
				_element.set_style_bit(element_style::hover, _hover, _host);
				_host.frame().invalidate(_element.invalidate_bounds(_element_offset));
			}
		}
	};

	template <class T>
	static controller_ptr default_controller_from_location(T& this_element, element_host& host, const core::pointi loc,
	                                                       const core::pointi element_offset, hit_test_context& /*ctx*/)
	{
		if (this_element.is_visible() && (this_element.can_invoke() || this_element.has_tooltip()) &&
		    this_element.bounds.contains(loc - element_offset))
		{
			return std::make_unique<clickable_controller>(host, this_element, element_offset);
		}

		return nullptr;
	}

	class text_element_base : public element
	{
	protected:
		std::string _text;
		render::font_face _font = render::font_face::dialog;
		render::text_style _text_style = render::text_style::multiline;
		core::color32 _foreground_clr = 0;

		mutable render::text_layout_ptr _tl;

	public:
		text_element_base(const std::string_view text, const element_options& options = {}) noexcept :
			element(options), _text(text)
		{
			set_content_kind(content_kind::text);
		}

		void foreground_color(const core::color32 clr) { _foreground_clr = clr; }

		const std::string& text() const { return _text; }

		void text(const std::string_view t)
		{
			_text = t;

			if (_tl)
			{
				_tl->update(_text, _text_style);
			}
		}

		void render(render::draw_context& dc, const core::pointi element_offset) const override
		{
			render_background(dc, element_offset);
			draw_text_content(dc, bounds.offset(element_offset));
		}

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			const auto& tl = text_layout(mc);
			return tl ? tl->measure_text(width_limit) : core::sizei{};
		}

		void dispatch_event(const element_event& event) override
		{
			if (event.type == element_event_type::dpi_changed)
			{
				_tl.reset();
			}
		}

	protected:
		void update_measure_behavior()
		{
			style &= ~element_style::fixed_measure_height;
			if (_text_style == render::text_style::single_line ||
			    _text_style == render::text_style::single_line_center ||
			    _text_style == render::text_style::single_line_far)
				style |= element_style::fixed_measure_height;
		}

		// Text layout creation can fail when the graphics device is lost, so every caller checks the result.
		const render::text_layout_ptr& text_layout(render::measure_context& mc) const
		{
			if (!_tl)
			{
				_tl = mc.create_text_layout(_font);
				if (_tl) _tl->update(_text, _text_style);
			}

			return _tl;
		}

		void draw_text_content(render::draw_context& dc, const core::recti logical_bounds) const
		{
			const auto& tl = text_layout(dc);

			if (tl)
			{
				const auto clr = _foreground_clr ? core::color(_foreground_clr, dc.colors.alpha)
				                                 : core::color(dc.colors.foreground, dc.colors.alpha);

				dc.draw_text(tl, logical_bounds, clr, {});
			}
		}
	};

	class text_element final : public text_element_base
	{
	public:
		text_element(const std::string_view text, const render::font_face font, const render::text_style text_style,
		             const element_options& options) noexcept : text_element_base(text, options)
		{
			_font = font;
			_text_style = text_style;
			update_measure_behavior();
			update_background_color();
		}

		text_element(const std::string_view text, const render::text_style text_style) noexcept :
			text_element_base(text)
		{
			_text_style = text_style;
			update_measure_behavior();
		}

		text_element(const std::string_view text, const render::font_face font) noexcept : text_element_base(text)
		{
			_font = font;
		}

		text_element(const std::string_view text, const element_options& options) noexcept :
			text_element_base(text, options)
		{
		}

		text_element(const std::string_view text) noexcept : text_element_base(text) {}
	};

	inline core::color32 link_foreground_color()
	{
		return core::average(ui::style::colors.dialog_text, ui::style::colors.dialog_selected_background);
	}

	class link_element final : public text_element_base
	{
		command_ptr _command;
		core::move_only_function<void()> _invoke;
		mutable core::move_only_function<void(hover_bubble&)> _tooltip;
		bool _full_background = false;

	public:
		// A link that runs a command, checked as it is, and whose hover describes it.
		link_element(const std::string_view text, command_ptr command, const render::font_face font,
		             const render::text_style text_style, const element_options& options = {},
		             const bool full_background = false) noexcept :
			text_element_base(text, options), _command(std::move(command)), _full_background(full_background)
		{
			_font = font;
			_text_style = text_style;
			update_style();
		}

		link_element(const std::string_view text, core::move_only_function<void()> func, const render::font_face font,
		             const render::text_style text_style, const element_options& options = {},
		             const bool full_background = false) noexcept :
			text_element_base(text, options), _invoke(std::move(func)), _full_background(full_background)
		{
			_font = font;
			_text_style = text_style;
			update_style();
		}

		link_element(const std::string_view text, core::move_only_function<void()> func,
		             core::move_only_function<void(hover_bubble&)> tooltip, const render::font_face font,
		             const render::text_style text_style, const element_options& options = {}) noexcept :
			text_element_base(text, options), _invoke(std::move(func)), _tooltip(std::move(tooltip))
		{
			_font = font;
			_text_style = text_style;
			update_style();
		}

		link_element(const std::string_view text, command_ptr command) noexcept :
			text_element_base(text), _command(std::move(command))
		{
			update_style();
		}

		link_element(const std::string_view text, core::move_only_function<void()> func) noexcept :
			text_element_base(text), _invoke(std::move(func))
		{
			update_style();
		}

		link_element(const std::string_view text) noexcept : text_element_base(text) { update_style(); }

		void update_style()
		{
			set_content_kind(content_kind::link);
			update_measure_behavior();
			set_style_bit(element_style::has_tooltip, _command || _tooltip);
			set_style_bit(element_style::can_invoke, _command || _invoke);

			_foreground_clr = link_foreground_color();
		}

		// A link may be asked to fill its own background - a box rather than a run of underlined words -
		// while still carrying a hover bubble.
		void full_background(const bool v) { _full_background = v; }

		void render(render::draw_context& dc, const core::pointi element_offset) const override
		{
			if (_full_background)
			{
				const auto logical_bounds = bounds.offset(element_offset);
				dc.draw_rounded_rect(logical_bounds, calc_background_color(dc), dc.padding1);
				draw_text_content(dc, logical_bounds);
			}
			else
			{
				text_element_base::render(dc, element_offset);
			}
		}

		void update_check(const element_event& event);
		void dispatch_event(const element_event& event) override;
		void tooltip(hover_bubble& hover, core::pointi loc, core::pointi element_offset) const override;

		controller_ptr controller_from_location(element_host& host, core::pointi loc, core::pointi element_offset,
		                                        hit_test_context& ctx) override;
	};

	inline element_ptr make_icon_element(const icon_index i, const element_options& options)
	{
		return std::make_unique<text_element>(icon_to_utf8(i), render::font_face::icons,
		                                      render::text_style::single_line_center, options);
	}

	inline element_ptr make_icon_element(const icon_index i, const size_t repeat, const element_options& options)
	{
		return std::make_unique<text_element>(icon_to_utf8(i, repeat), render::font_face::icons,
		                                      render::text_style::single_line_center, options);
	}

	inline element_ptr make_icon_link_element(const icon_index i, command_ptr command, const element_options& options)
	{
		return std::make_unique<link_element>(icon_to_utf8(i), std::move(command), render::font_face::icons,
		                                      render::text_style::single_line_center, options);
	}

	inline element_ptr make_icon_link_element(const icon_index i, const size_t repeat,
	                                          core::move_only_function<void()> func,
	                                          core::move_only_function<void(hover_bubble&)> tooltip)
	{
		return std::make_unique<link_element>(icon_to_utf8(i, repeat), std::move(func), std::move(tooltip),
		                                      render::font_face::icons, render::text_style::single_line_center,
		                                      element_style::none);
	}

	// Draws an icon mirrored left to right, as draw_icon does one marked mirrored.
	void draw_mirrored_icon(render::draw_context& dc, icon_index i, core::recti bounds, core::color c,
	                        render::font_face font);

	inline void draw_icon(render::draw_context& dc, const icon_index i, const core::recti bounds, const core::color c,
	                      const core::color bg, const render::font_face font = render::font_face::icons)
	{
		if (is_mirrored(i)) draw_mirrored_icon(dc, i, bounds, c, font);
		else dc.draw_text(icon_to_utf8(i), bounds, font, render::text_style::single_line_center, c, bg);
	}

	class divider_element final : public element
	{
	public:
		divider_element() noexcept : element(flex_item::stretch) {}

		void render(render::draw_context& dc, const core::pointi element_offset) const override
		{
			const auto line_height = core::round(1.1 * dc.scale_factor);
			auto logical_bounds = bounds.offset(element_offset);
			logical_bounds.top = (logical_bounds.top + logical_bounds.bottom - line_height) / 2;
			logical_bounds.bottom = logical_bounds.top + line_height;

			const auto clr = core::color(0x000000, dc.colors.alpha / 4.44f);
			dc.draw_rect(logical_bounds, clr);
		}

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			return {width_limit, mc.padding2};
		}
	};

	class padding_element final : public element
	{
	public:
		padding_element(const int height = 0) noexcept : element(flex_item::grow | flex_item::stretch), _height(height)
		{
		}

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			return {width_limit, _height ? _height : mc.padding2};
		}

		int _height;
	};
}
