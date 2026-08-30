// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The toolbar areas an application draws round its window's content in place of the platform's: a title bar -
// its name, the history buttons, an address box centred in the window, what follows the address and the window's own
// buttons - and a status bar under the content, each giving up its parts in a set order as the window narrows; and
// the tooltips their commands show.

#pragma once

#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"

namespace ui
{
	// One part of a bar as arrange_bar sees it.
	struct bar_slot
	{
		core::sizei extent;
		// The narrowest the part stays useful at; zero when it cannot narrow at all.
		int min_width = 0;
		// The first thing given up when the bar is short of room.
		bool optional = false;
	};

	struct bar_arrangement
	{
		// One per slot, in the same order; empty for a slot given up.
		std::vector<core::recti> slots;
		// What is left once the slots and the gap beside them are placed: the title in the title bar, the status
		// in the status bar. At the leading end for a trailing arrangement, and the other way round.
		core::recti remainder;
	};

	enum class bar_alignment
	{
		leading,
		trailing,
	};

	// Aligns the slots to one end of bounds, each centred vertically, the right end unless asked otherwise. When
	// they do not fit, optional slots are given up first, then narrowing slots shrink towards their minimum, and only
	// then are whole slots dropped from the end furthest from the one they are aligned to: for a trailing bar, where
	// its commands sit, the trailing end is the last to go, and the last slot standing is clipped to the bar rather
	// than dropped. A slot with no width takes no room, not even a gap.
	bar_arrangement arrange_bar(core::recti bounds, const std::vector<bar_slot>& slots, int gap,
	                            bar_alignment alignment = bar_alignment::trailing);

	// The address box's height: a line of the dialog face and its padding.
	int address_height(render::measure_context& mc);
	// A title bar holding parts the tallest of which is tallest high, and an address box: a fifth taller than what it
	// holds and its padding.
	int title_bar_height(render::measure_context& mc, int tallest);
	// A status bar holding parts the tallest of which is tallest high: a line of text and its padding at least.
	int status_bar_height(render::measure_context& mc, int tallest);

	// What a title bar holds round its address box. The compact toolbars stand in for the others once the window is
	// too narrow for them beside the address: the history down to Back, what follows the address down to the main
	// menu, which holds the destinations whose buttons no longer fit.
	struct title_bar_parts
	{
		toolbar_ptr leading;
		toolbar_ptr leading_compact;
		toolbar_ptr trailing;
		toolbar_ptr trailing_compact;
		// The main menu's button, beside the address tools during navigation and in the right-hand group otherwise.
		toolbar_ptr menu;
		// The window's own buttons, at the end.
		toolbar_ptr caption;
		// The least the name keeps at the start: its icon and padding where zero.
		int title_room = 0;
	};

	// Where arrange_title_bar puts each part, in the bar's coordinates: an empty place for a part with no room.
	struct title_bar_arrangement
	{
		// The toolbar shown, the part's own or its compact one.
		toolbar_ptr leading;
		core::recti leading_bounds;
		core::recti address;
		toolbar_ptr trailing;
		core::recti trailing_bounds;
		core::recti menu;
		core::recti caption;
		// What the name has: from the bar's start to the first part after it.
		core::recti title;
	};

	// The address box centred in area, half as wide as the toolbars leave and between 300 and 1000 pixels at 100%,
	// the history buttons before it, the trailing toolbar and main menu after it, and the caption buttons at the
	// end. A window too narrow for that keeps the main menu and moves the address off centre into the room left, down
	// to Back before it.
	title_bar_arrangement arrange_title_bar(render::measure_context& mc, core::recti area, const title_bar_parts& parts);

	// The pointer resting in one place long enough for a tooltip to show: it starts again when the pointer moves
	// further than tolerance, unless it is following the pointer. Times are core::now_ms.
	struct pointer_dwell
	{
		core::pointi origin;
		int64_t since = 0;
		bool armed = false;

		void reset() { armed = false; }

		bool ready(const int64_t now, const core::pointi position, const int tolerance,
		           const std::chrono::milliseconds delay, const bool follow_pointer = false)
		{
			const auto moved = std::abs(static_cast<int64_t>(position.x) - origin.x) > tolerance ||
			                   std::abs(static_cast<int64_t>(position.y) - origin.y) > tolerance;
			if (!armed || now < since || (moved && !follow_pointer))
			{
				origin = position;
				since = now;
				armed = true;
			}
			return now - since >= delay.count();
		}
	};

	// The window's own buttons for a frame that draws its caption: minimize, maximize, restore - the one of those two
	// that applies, maximize being the button Windows offers snap layouts over - and close, which runs close or,
	// given none, closes the window. Their glyphs are chrome_icons()', or shapes where it has none.
	// update_caption_commands shows the one of maximize and restore that applies now, and answers whether that changed.
	std::vector<command_ptr> make_caption_commands(const window_frame_ptr& frame, std::function<void()> close = {});
	bool update_caption_commands(const std::vector<command_ptr>& commands, const window_frame_ptr& frame);

	// A title bar: the name at the start - the application's logo or an icon, and text - and the parts arrange_title_bar
	// places round the address box, which holds the control the application puts there: an edit, its breadcrumbs. With
	// its navigation hidden - a task holding the window - the task's toolbar sits just before the caption buttons,
	// with the main menu and compact trailing toolbar to its left. It draws on the
	// palette's toolbar background, its toolbars too, and a press on its own ground drags the window: a host answers
	// frame_host::is_caption_area with is_caption_area. A host that frees its graphics on a lost device passes
	// free_graphics_resources on to the bar, which holds the logo's texture.
	class title_bar final : public element
	{
	public:
		explicit title_bar(title_bar_parts parts);

		void name(icon_index icon, std::string text);
		const std::string& name() const { return _name; }
		// The application's artwork - platform::load_app_icon's - drawn before the name in place of its icon, and
		// larger: a line of the title face and its padding square, reduced to the size it is shown at so it stays sharp
		// at every scale. Null for none.
		void logo(core::const_surface_ptr artwork);
		const core::const_surface_ptr& logo() const { return _logo; }
		// The address box's control; none for none.
		void address(control_ptr control);
		const control_ptr& address() const { return _address; }
		// Whether the history and address show; when hidden, bar goes next to the caption buttons.
		void navigation(bool shown, toolbar_ptr bar = {});
		bool navigation() const { return _navigation; }
		const title_bar_arrangement& arrangement() const { return _arranged; }
		// Where the name is drawn, logo or icon and text.
		core::recti name_bounds() const { return _name_bounds; }
		// The controls shown now, in the order Tab visits them.
		const std::vector<control_ptr>& shown() const { return _shown; }

		// Whether a press at loc, in the bar's coordinates, drags the window: on the bar and off its controls and
		// address box.
		bool is_caption_area(core::pointi loc) const;

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void visit_children(const std::function<void(const element_ptr&)>& visit) const override;
		void dispatch_event(const element_event& event) override;

	private:
		void render_logo(render::draw_context& dc, core::recti box) const;

		title_bar_parts _parts;
		title_bar_arrangement _arranged;
		control_ptr _address;
		toolbar_ptr _task_bar;
		std::vector<control_ptr> _shown;
		icon_index _icon{};
		std::string _name;
		std::string _shown_name;
		core::recti _name_bounds;
		core::const_surface_ptr _logo;
		// The logo's side as laid out, and its texture with the side it was reduced to.
		int _logo_side = 0;
		mutable render::texture_ptr _logo_texture;
		mutable int _logo_texture_side = 0;
		bool _navigation = true;
	};

	using title_bar_ptr = std::shared_ptr<title_bar>;

	// A status bar: what the application starts it with, the status - a line of text after a pill that fills as work
	// goes, or slides while how much is unknown - and the parts it ends with, which are kept clear of the corner the
	// window is resized by. As the bar narrows the trailing parts give way as arrange_bar gives slots up, an optional
	// part first, then the leading ones, and the status takes what is left. It draws on the palette's toolbar
	// background, its toolbars too.
	class status_bar final : public element
	{
	public:
		struct part
		{
			control_ptr control;
			// Its width in pixels at 100% for a control that is not a toolbar - a slider; a toolbar measures itself.
			int width = 0;
			bool optional = false;
		};

		status_bar() noexcept;

		void leading(std::vector<part> parts);
		void trailing(std::vector<part> parts);
		void text(std::string text);
		const std::string& text() const { return _text; }
		// Work under way: a fraction done from 0 to 1, or less than 0 while how much is unknown; nothing for none.
		void progress(std::optional<double> fraction);
		const std::optional<double>& progress() const { return _progress; }
		// Whether the pill slides, so the host repaints text_bounds() as it ticks.
		bool animating() const { return _progress && *_progress < 0.0; }
		core::recti text_bounds() const { return _text_bounds; }
		const std::vector<control_ptr>& shown() const { return _shown; }

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void visit_children(const std::function<void(const element_ptr&)>& visit) const override;

	private:
		std::vector<part> _leading;
		std::vector<part> _trailing;
		std::vector<control_ptr> _shown;
		std::string _text;
		std::optional<double> _progress;
		core::recti _text_bounds;
	};

	using status_bar_ptr = std::shared_ptr<status_bar>;

	// The tooltip a bar's command shows once the pointer has rested on it: its tooltip text or name, its keys, and why
	// it is dimmed. A host passes on what frame_host::command_hover tells it, and calls tick from its own tick.
	class command_tooltips
	{
	public:
		// How long the pointer rests before a tooltip shows.
		static constexpr std::chrono::milliseconds delay{500};

		void hover(const frame_ptr& frame, const command_ptr& command, core::recti window_bounds);
		void tick();
		void hide();
		bool is_visible() const { return _shown; }

	private:
		std::weak_ptr<frame> _frame;
		bubble_window_ptr _bubble;
		command_ptr _command;
		core::recti _bounds;
		int64_t _since = 0;
		bool _shown = false;
	};
}
