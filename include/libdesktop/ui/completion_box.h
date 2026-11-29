// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A box with completions: an edit, the results under it in a popup of their own and the editing session
// that ties them together, asking a provider - one, or a router of several - as the user types, off the UI thread,
// and acting on what is chosen. Up and Down preview a result in the box without changing what was typed, Tab accepts
// it into the box, Enter chooses the selected result or else what the box says, Escape goes back to what was typed
// and then closes, and leaving the box puts back what was typed. Keys the box has no use for - an application's
// shortcuts - go on to the application.

#pragma once

#include "libdesktop/ui.h"
#include "libdesktop/ui/completion.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"

#include <optional>

namespace ui
{
	// The editing session of a box with completions: the text committed when editing began, the draft the user typed,
	// and whether a completion is being previewed in the box; and what each key should do with them. Kept apart from
	// any control, so the behaviour can be reasoned about, and tested, without a window.
	class completion_session
	{
		// The text as it stood when editing began. Escape returns here.
		std::string _original;

		// The latest text the user actually typed, which a preview must not overwrite.
		std::string _typed;

		bool _previewing = false;

	public:
		// What the caller should do with the box and its results.
		struct outcome
		{
			std::string edit_text;
			bool set_edit_text = false;
			bool select_first_completion = false;
			bool refresh_completions = false;
			bool close_popup = false;
			bool focus_view = false;
			bool handled = false;
		};

		// Focusing the box begins a session and snapshots the committed text.
		void begin(const std::string_view committed)
		{
			_original = committed;
			_typed = committed;
			_previewing = false;
		}

		// Focus leaving the box ends the session. A preview is a suggestion the user was looking at, not one they
		// chose, so the draft they typed comes back: otherwise the highlighted completion would be left in the box as
		// though it had been typed.
		outcome end()
		{
			outcome result;

			if (_previewing)
			{
				result.edit_text = _typed;
				result.set_edit_text = true;
			}

			_previewing = false;
			return result;
		}

		// Typing keeps a draft apart from the committed text.
		void typed(const std::string_view text)
		{
			_previewing = false;
			_typed = text;
		}

		// Up and Down show a completion in the box without changing the draft.
		void preview() { _previewing = true; }

		// Escape is two-stage: back to the draft first, then back to where editing began.
		outcome escape()
		{
			outcome result;
			result.handled = true;

			if (_previewing)
			{
				_previewing = false;
				result.edit_text = _typed;
				result.set_edit_text = true;
				result.select_first_completion = true;
				return result;
			}

			result.edit_text = _original;
			result.set_edit_text = true;
			result.close_popup = true;
			result.focus_view = true;
			return result;
		}

		// Tab accepts the highlighted completion into the draft without running it.
		outcome accept(const bool has_selection, const std::string_view selected_text)
		{
			outcome result;

			if (!has_selection) return result;

			_previewing = false;
			_typed = selected_text;

			result.handled = true;
			result.edit_text = _typed;
			result.set_edit_text = true;
			result.refresh_completions = true;
			return result;
		}

		// Enter commits the highlighted completion when there is one, otherwise the visible text.
		[[nodiscard]] std::string commit(const bool has_selection, const std::string_view selected_text,
		                                 const std::string_view visible_text) const
		{
			return std::string(has_selection ? selected_text : visible_text);
		}

		[[nodiscard]] bool is_previewing() const { return _previewing; }
		[[nodiscard]] const std::string& typed_text() const { return _typed; }
		[[nodiscard]] const std::string& original_text() const { return _original; }
	};

	// The results under a box with completions: their rows, the one selected, the one under the pointer and how far
	// they are scrolled, as an element any frame can draw. The characters a query matched are drawn in the palette's
	// match_text.
	class completion_list final : public element
	{
	public:
		struct options
		{
			// How many rows show before the list scrolls.
			uint32_t rows_shown = 12;
			// Whether new results select their first row, so Enter chooses it.
			bool auto_select_first = true;
			render::font_face font = render::font_face::dialog;
			// Said when there are no results and they say nothing themselves.
			std::string no_results_message = "No results";
			// Said while the first results are being found.
			std::string busy_message = "Searching...";
			// The colours, each the palette's where zero.
			core::color32 background = 0;
			core::color32 text = 0;
			core::color32 dim_text = 0;
			core::color32 selection = 0;
			core::color32 match = 0;
		};

		explicit completion_list(options o);
		completion_list() : completion_list(options{}) {}

		[[nodiscard]] const options& settings() const { return _options; }
		options& settings() { return _options; }

		// New results replace the rows: their own selection, the first row, or none, as the options say.
		void show(completion_results results);
		void clear();
		[[nodiscard]] const completion_results& results() const { return _results; }
		[[nodiscard]] const completion_items& items() const { return _results.items; }
		[[nodiscard]] size_t size() const { return _results.items.size(); }

		// Work under way: the rows shown stay, marked busy, until the next results.
		void busy(bool value) { _busy = value; }
		[[nodiscard]] bool busy() const { return _busy; }

		[[nodiscard]] int selected() const { return _selected; }
		[[nodiscard]] const completion_item* selected_item() const;
		void select(int row);
		// The arrows: the next row up or down, round from one end to the other where wrap.
		void step(int delta, bool wrap = true);
		// Page Up and Page Down: a page of rows, stopping at either end.
		void page(int delta);

		[[nodiscard]] int hovered() const { return _hovered; }
		// True when that changed which row is under the pointer.
		bool hover(int row);

		// The first row shown, and the rows shown at once.
		[[nodiscard]] int top() const { return _top; }
		[[nodiscard]] int rows_visible() const;
		void scroll_to(int row);

		// How tall a row is, and the list with the rows it holds, at the scale mc measures.
		[[nodiscard]] int row_height(render::measure_context& mc) const;
		[[nodiscard]] int height(render::measure_context& mc) const;
		// The row at loc, in the list's coordinates; -1 for none.
		[[nodiscard]] int row_at(core::pointi loc) const;
		// Where a row is drawn, in the list's coordinates; empty while it is scrolled out of view.
		[[nodiscard]] core::recti row_bounds(int row) const;

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		bool wheel(core::pointi loc, core::pointi element_offset, int delta) override;

	private:
		void reveal(int row);
		void draw_row(render::draw_context& dc, const completion_item& item, core::recti row, bool selected,
		              bool hovered, bool new_section, bool first) const;
		[[nodiscard]] core::color32 color(core::color32 chosen, core::color32 palette) const;

		options _options;
		completion_results _results;
		int _selected = -1;
		int _hovered = -1;
		int _top = 0;
		int _row_height = 0;
		int _border = 1;
		double _wheel = 0.0;
		bool _busy = false;
		bool _icons = false;
		mutable std::vector<render::text_highlight_t> _highlights;
	};

	using completion_list_ptr = std::shared_ptr<completion_list>;

	// A window of its own showing a completion list under a control. It takes no keyboard focus, so typing carries on
	// in the control while the list follows it, and a press on a row is handed back to its owner.
	class completion_popup final : public frame_host, public std::enable_shared_from_this<completion_popup>
	{
	public:
		struct events
		{
			std::function<void(int row)> chosen;
		};

		completion_popup(completion_list_ptr list, events e);
		~completion_popup() override;

		completion_popup(const completion_popup&) = delete;
		completion_popup& operator=(const completion_popup&) = delete;

		// Shows the list under anchor - where it is on screen - at least min_width pixels at 100% wide and centred on
		// it, or over it where the screen has no room below. The window is made the first time, by the anchor's frame;
		// a frame that makes no popups shows none.
		void show(const control& anchor, int min_width);
		void hide();
		// Sizes the window to the list's rows again, where it is showing.
		void refresh(const control& anchor, int min_width);
		// Where the list goes under anchor in the pixels of the anchor's frame, as mc measures its rows: under it,
		// centred on it and at least min_width pixels at 100% wide.
		[[nodiscard]] core::recti frame_place(const control& anchor, render::measure_context& mc, int min_width) const;
		[[nodiscard]] bool visible() const { return _visible; }
		[[nodiscard]] const frame_ptr& frame() const { return _frame; }
		[[nodiscard]] core::recti bounds() const { return _bounds; }
		[[nodiscard]] const completion_list_ptr& list() const { return _list; }
		void invalidate() const;

		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void on_pointer_move(const platform::pointer_event& /*e*/) override;
		void on_pointer_leave(const platform::pointer_event& /*e*/) override;
		void on_pointer_down(const platform::pointer_event& /*e*/) override;
		bool on_wheel(const platform::wheel_event& /*e*/) override;

	private:
		[[nodiscard]] core::recti place(const control& anchor, int min_width) const;

		completion_list_ptr _list;
		events _events;
		frame_ptr _frame;
		core::recti _bounds;
		bool _visible = false;
	};

	using completion_popup_ptr = std::shared_ptr<completion_popup>;

	// An edit with completions: it owns the edit, the list, the popup and the session, asks the session's provider as
	// the user types and acts on the keys the session answers.
	class completion_box final : public std::enable_shared_from_this<completion_box>
	{
	public:
		struct options
		{
			// What the edit says while it is empty.
			std::string cue;
			// Up and Down show the selected result in the box; otherwise the box keeps what was typed.
			bool preview_on_arrow = true;
			// New results select their first row, so Enter chooses it; otherwise Enter takes what the box says until
			// a result is chosen with the arrows.
			bool auto_select_first = true;
			uint32_t rows_shown = 12;
			// The popup is at least this wide, in pixels at 100%, centred on the box; never narrower than the box.
			int min_popup_width = 560;
			// A click that gives the box the keyboard selects what it says, as the keyboard arriving does.
			bool select_all_on_focus = false;
			render::font_face font = render::font_face::dialog;
			// Said when nothing matches; with none, no list shows then.
			std::string no_results_message = "No results";
		};

		enum class end_reason
		{
			committed,
			cancelled,
			focus_lost,
		};

		struct events
		{
			// The session is over and the box may go: something was chosen, Escape closed it, or the keyboard left
			// it. The chosen item's action, or the provider's commit, runs after this.
			std::function<void(end_reason)> ended;
		};

		static std::shared_ptr<completion_box> make(options o, events e,
		                                            platform::executor executor = platform::executor::process());

		completion_box(const completion_box&) = delete;
		completion_box& operator=(const completion_box&) = delete;
		~completion_box();

		[[nodiscard]] const edit_ptr& edit() const { return _edit; }
		[[nodiscard]] const completion_list_ptr& list() const { return _list; }
		[[nodiscard]] const completion_popup_ptr& popup() const { return _popup; }
		[[nodiscard]] const completion_session& session() const { return _session; }
		[[nodiscard]] const completion_provider_ptr& provider() const { return _provider; }
		[[nodiscard]] const completion_query& last_query() const { return _query; }
		[[nodiscard]] bool active() const { return _active; }
		[[nodiscard]] std::string text() const;

		// The provider a session that starts with the keyboard arriving - rather than with begin - asks.
		void default_provider(completion_provider_ptr provider) { _default = std::move(provider); }

		// Begins a session that provider answers - the default where null - with the box showing text, all of it
		// selected or the caret at its end. A session under way starts again.
		void begin(completion_provider_ptr provider, std::string_view text, bool select_all = true);
		// Ends the session as Escape does twice.
		void cancel();

		// Told by the window: the edit gained or lost the keyboard. Gaining it begins a session with the default
		// provider; losing it ends the session.
		void focus_changed(bool focused);
		// Told by the window once it has laid the edit out, so the popup follows it.
		void layout_changed();

		// Draws the results onto a picture of the edit's frame - such as platform::capture_window_surface takes -
		// under the edit, where the popup shows them: the popup is a window of its own, so not in a picture of the
		// frame, and a frame that makes no popups shows none. False when no results show.
		bool draw_results(const core::surface_ptr& picture) const;

		// The edit's keys, its typing and a click on a row of the popup: public so a test can work the box without a
		// window. key answers whether the box took the key; one it leaves goes to the edit, and then the application.
		bool key(char32_t key, platform::key_state keys);
		// Whether the box takes key before the application does: Escape, Return and the arrows up and down, and Tab
		// while a session is under way. Without one, a box with a default provider begins one for them, so Enter and
		// Escape always answer, and the arrows ask for the list.
		[[nodiscard]] bool claims_key(char32_t key, platform::key_state keys) const;
		void typed(std::string_view text);
		void choose(int row);

	private:
		completion_box(options o, events e, platform::executor executor);
		void create_controls();
		void ask(std::string_view text);
		void answered(uint64_t generation, completion_results results);
		void preview_selected();
		void set_text(std::string_view text);
		void accept();
		void commit();
		void escape();
		void finish(end_reason reason);
		void show_popup();
		// Whether the results show at all: a list with no rows shows only to say so.
		[[nodiscard]] bool shows_results() const;

		options _options;
		events _events;
		platform::executor _executor;
		edit_ptr _edit;
		completion_list_ptr _list;
		completion_popup_ptr _popup;
		completion_session _session;
		completion_provider_ptr _provider;
		completion_provider_ptr _default;
		completion_query _query;
		std::shared_ptr<std::atomic<uint64_t>> _latest = std::make_shared<std::atomic<uint64_t>>(0);
		bool _active = false;
		// Results have come since the session began, so the popup shows.
		bool _answered = false;
	};

	using completion_box_ptr = std::shared_ptr<completion_box>;
}
