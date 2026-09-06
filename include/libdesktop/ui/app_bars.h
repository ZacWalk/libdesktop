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
	bar_arrangement arrange_bar(core::recti bounds, std::span<const bar_slot> slots, int gap,
	                            bar_alignment alignment = bar_alignment::trailing);
	inline bar_arrangement arrange_bar(const core::recti bounds, const std::initializer_list<bar_slot> slots,
	                                   const int gap, const bar_alignment alignment = bar_alignment::trailing)
	{
		return arrange_bar(bounds, std::span<const bar_slot>(slots.begin(), slots.size()), gap, alignment);
	}

	// The address box's height: a line of the dialog face and its padding.
	int address_height(render::measure_context& mc);
	// A title bar holding parts the tallest of which is tallest high, and an address box: a fifth taller than what it
	// holds and its padding.
	int title_bar_height(render::measure_context& mc, int tallest);
	// A status bar holding parts the tallest of which is tallest high: a line of text and its padding at least.
	int status_bar_height(render::measure_context& mc, int tallest);

	// What a title bar holds round its address box, borrowed from the application, which owns them: one it lets go of
	// is shown no more. The compact toolbars stand in for the others once the window is too narrow for them beside the
	// address: the history down to Back, what follows the address down to the main menu, which holds the destinations
	// whose buttons no longer fit.
	struct title_bar_parts
	{
		platform::borrowed<toolbar> leading;
		platform::borrowed<toolbar> leading_compact;
		platform::borrowed<toolbar> trailing;
		platform::borrowed<toolbar> trailing_compact;
		// The main menu's button, beside the address tools during navigation and in the right-hand group otherwise.
		platform::borrowed<toolbar> menu;
		// The window's own buttons, at the end (or omitted when native_insets.native_buttons is true on macOS).
		platform::borrowed<toolbar> caption;
		// The least the name keeps at the start: its icon and padding where zero.
		int title_room = 0;
		// Safe insets occupied by native OS window buttons (macOS full-size content view traffic lights).
		platform::titlebar_insets native_insets{};
	};

	// Where arrange_title_bar puts each part, in the bar's coordinates: an empty place for a part with no room.
	struct title_bar_arrangement
	{
		// The toolbar shown, the part's own or its compact one.
		platform::borrowed<toolbar> leading;
		core::recti leading_bounds;
		core::recti address;
		platform::borrowed<toolbar> trailing;
		core::recti trailing_bounds;
		core::recti menu;
		core::recti caption;
		// What the name has: from the bar's start to the first part after it.
		core::recti title;
	};

	// The address box centred in area, half as wide as the toolbars leave and between 300 and 1000 pixels at 100%,
	// the history buttons before it, the trailing toolbar and main menu after it, and the caption buttons at the
	// trailing end (or leading end when caption_on_left is true, as on macOS). A window too narrow for that keeps
	// the main menu and moves the address off centre into the room left, down to Back before it.
	title_bar_arrangement arrange_title_bar(render::measure_context& mc, core::recti area, const title_bar_parts& parts,
	                                        bool caption_on_left = platform::caption_buttons_on_left());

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
	std::vector<command_ptr> make_caption_commands(const window_frame& frame, std::function<void()> close = {});
	bool update_caption_commands(const std::vector<command_ptr>& commands, const window_frame& frame);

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
		// The address box's control, borrowed like the parts; none for none.
		void address(control* control);
		control* address() const { return _address.get(); }
		// Whether the history and address show; when hidden, bar goes next to the caption buttons.
		void navigation(bool shown, toolbar* bar = nullptr);
		bool navigation() const { return _navigation; }
		// Updates the safe area reserved for OS-drawn caption controls (e.g., macOS native traffic lights).
		void native_insets(const platform::titlebar_insets insets) { _parts.native_insets = insets; }
		platform::titlebar_insets native_insets() const { return _parts.native_insets; }
		const title_bar_arrangement& arrangement() const { return _arranged; }
		// Where the name is drawn, logo or icon and text.
		core::recti name_bounds() const { return _name_bounds; }
		// The controls shown now, in the order Tab visits them.
		std::vector<control*> shown() const;

		// Whether a press at loc, in the bar's coordinates, drags the window: on the bar and off its controls and
		// address box.
		bool is_caption_area(core::pointi loc) const;

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void visit_children(core::function_ref<void(element&)> visit) const override;
		void dispatch_event(const element_event& event) override;

	private:
		void render_logo(render::draw_context& dc, core::recti box) const;

		title_bar_parts _parts;
		title_bar_arrangement _arranged;
		platform::borrowed<control> _address;
		platform::borrowed<toolbar> _task_bar;
		std::vector<platform::borrowed<control>> _shown;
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

	using title_bar_ptr = std::unique_ptr<title_bar>;

	// Builds a title_bar wired to frame's native title-bar insets (e.g. macOS traffic lights), sets its icon/name,
	// application logo, and optional address control, and publishes global_menu to the OS global menu bar where one
	// exists. Eliminates repeated window-chrome setup across applications with custom title bars.
	title_bar_ptr make_title_bar(const window_frame& frame, title_bar_parts parts, icon_index icon, std::string name,
	                             control* address = nullptr, const command_ptr& global_menu = {});

	// A status bar: what the application starts it with, the status - a line of text after a pill that fills as work
	// goes, or slides while how much is unknown - and the parts it ends with, borrowed from the application, which
	// owns them, and kept clear of the corner the window is resized by. As the bar narrows the trailing parts give way
	// as arrange_bar gives slots up, an optional part first, then the leading ones, and the status takes what is left.
	// It draws on the palette's toolbar background, its toolbars too.
	class status_bar final : public element
	{
	public:
		struct part
		{
			platform::borrowed<ui::control> control;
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
		std::vector<control*> shown() const;

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void visit_children(core::function_ref<void(element&)> visit) const override;

	private:
		std::vector<part> _leading;
		std::vector<part> _trailing;
		std::vector<platform::borrowed<control>> _shown;
		std::string _text;
		std::optional<double> _progress;
		core::recti _text_bounds;
	};

	using status_bar_ptr = std::unique_ptr<status_bar>;

	// The tooltip a bar's command shows once the pointer has rested on it: its tooltip text or name, its keys, and why
	// it is dimmed. A host passes on what frame_host::command_hover tells it, and calls tick from its own tick.
	class command_tooltips
	{
	public:
		// How long the pointer rests before a tooltip shows.
		static constexpr std::chrono::milliseconds delay{500};

		void hover(const frame& frame, const command_ptr& command, core::recti window_bounds);
		void tick();
		void hide();
		bool is_visible() const { return _shown; }

	private:
		frame_id _frame = 0;
		bubble_window_ptr _bubble;
		command_ptr _command;
		core::recti _bounds;
		int64_t _since = 0;
		bool _shown = false;
	};
}
