// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Core drawn controls - push, check and radio buttons, command links, the slider, the toolbar,
// the text edit, the date field, the drop-down list and the progress bar - each an element of the tree
// drawn where it sits in it, together with mnemonic parsing, tree walking and control usage hooks.
// Window-free edit models live in ui/edit_model.h, menus in ui/menu.h, bubbles in ui/bubble.h,
// tab strips and tab views in ui/tab_view.h, and per-frame input routing in ui/input_manager.h.

#pragma once

#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/events.h"

#include <utility>

namespace ui
{
	class control_host;
	class input_manager;

	// How an application's labels mark, with '&', the character that chooses them.
	enum class mnemonic_rule : uint8_t
	{
		// Before a word '&' marks its first character - "&OK", "As &JPEG", "分析(&A)" - and anywhere else it is
		// text, so a name or an address shown in a menu needs nothing done to it: "R&B", "Fitness & Workout". For an
		// application whose menus show such text as it is.
		word_start,
		// Windows' rule, and the one labels are read by unless the application sets another: '&' marks the character
		// after it wherever it is - "E&xit", "Cu&t" - so a name or an address shown in a menu has its ampersands
		// doubled (escape_mnemonic), as libdesktop's own menus double theirs. One before a space, or at the end, is
		// text.
		anywhere,
	};

	// The rule every label of the application is read by: anywhere until the application sets another, before it makes
	// its window.
	void set_mnemonic_rule(mnemonic_rule rule);
	mnemonic_rule current_mnemonic_rule();

	// Text shown as it is under either rule - a file's name or an address in a menu - its ampersands doubled.
	std::string escape_mnemonic(std::string_view text);

	// A button's label as it is shown, and the character its '&' marks, which a dialog's keyboard
	// presses the button with, by the application's rule or the one given; "&&" shows one ampersand.
	// The key is an upper-case letter or a digit, as key codes name them; zero when nothing is marked or
	// what is marked has no key code.
	struct mnemonic_label
	{
		std::string text;
		platform::key key = platform::key::none;
		// Where the marked character starts in text, for the line drawn under it; npos when nothing is
		// marked.
		size_t offset = std::string::npos;
	};

	mnemonic_label parse_mnemonic(std::string_view label);
	mnemonic_label parse_mnemonic(std::string_view label, mnemonic_rule rule);

	// The face the controls draw an icon in. The caption buttons' glyphs fill more of the icon font's
	// square than the rest of the set, so they are drawn a size down to sit level with the icons beside
	// them.
	render::font_face icon_face(icon_index icon, const chrome_icon_set& chrome = chrome_icons());

	template <class Derived, class Base = control> class control_with_features;

	// A control the module draws: an element of the tree, measured and laid out by flex like any other and
	// drawn by its own render where it sits in the tree, then given the pointer and the keyboard by the
	// input_manager of the frame whose host's tree it is found in. Made apart from any frame, it holds what
	// it is given until a frame finds it. Each kind - button, edit, slider, toolbar, date field, drop-down list,
	// progress bar and tab strip - has one implementation, private to the module, so what an owner asks of a control
	// is answered directly; the virtual methods here are the behaviour the kinds differ in.
	// Identifies built-in control types without RTTI (used by accessibility, agent inspection, and input routing).
	enum class control_kind : uint8_t
	{
		custom,
		button,
		edit,
		slider,
		toolbar,
		date_time,
		dropdown,
		progress,
		tab_strip,
		menu_bar,
		view,
	};

	class control : public element
	{
	public:
		// What the input manager needs to know of a kind, fixed when it is made.
		struct control_traits
		{
			control_kind kind = control_kind::custom;
			bool focus_on_click = true;
			// Typing goes to it while it has the focus, which it is given with its text selected.
			bool typing = false;
			// An unhandled typing key is offered to the frame's application after the control.
			bool forwards_unhandled_keys = false;
			bool wants_return = false;
			bool push_button = false;
			bool default_button = false;
			// Native focus_first went to the first enabled edit or button, so the rest are passed over.
			bool first_focus_candidate = false;
			// The radio group, or -1 for a control that is not a radio button.
			int radio_group = -1;
			// It draws and is given the pointer from (0, 0) at its bounds' corner, as a view does, rather
			// than in the coordinates its bounds are in.
			bool local_coordinates = false;
		};

		control_traits traits;
		// Whether it takes input and draws undimmed: enabled itself, and under no disabled element. The
		// frame that finds it keeps ancestors_enabled.
		bool enabled = true;
		bool ancestors_enabled = true;
		bool hovered = false;
		// Set while a press reaches the control, from before the press gives it the focus, so on_focus tells a
		// press from the keyboard: whether this press gave it the focus.
		bool click_took_focus = false;
		// The key its label marks, which a dialog's keyboard presses it with; key::none for none.
		platform::key mnemonic = platform::key::none;

		// Added to what the control asks for, in logical units as flex lengths are; and the share of the
		// width it is measured in that it takes at least - 5 keeps a button a fifth of its dialog's width
		// however short its name - or 0 for no minimum.
		core::sizei room;
		int min_share = 0;

		control() noexcept
		{
			kind = element_kind::control;
			padding(0);
		}

		~control() noexcept override;

		// What an owner asks of any control. Asked for the focus before its frame has found it, a control
		// takes it once found.
		void focus();
		bool has_focus() const;
		// Where it is on screen; where its frame last found or drew it.
		core::recti window_bounds() const;
		void options_changed();

		// As an element: as large as it asks with room added, at least its share, and drawn by itself where
		// its layout put it.
		core::sizei measure(render::measure_context& mc, const int width_limit) const final;
		void layout(render::measure_context& mc, const core::recti bounds_in) final;
		void render(render::draw_context& dc, const core::pointi element_offset) const final;
		void enabled_changed() override;

		// The behaviour the kinds differ in. Locations are the control's content coordinates, the ones its
		// bounds are in.
		virtual core::sizei measure_content(render::measure_context& mc, int width_limit) const = 0;
		virtual void paint(render::draw_context& dc, bool focused) const = 0;
		virtual bool can_focus() const { return enabled; }

		// All input and lifecycle notifications arrive through one typed variant event. Returns true when handled.
		virtual bool on_event(const control_event& /*e*/) { return false; }

		// Delivers an event to this control, falling back from double-click to pointer-down when unhandled.
		bool send_event(const control_event& e)
		{
			if (on_event(e)) return true;
			if (const auto* dbl = std::get_if<double_click_event>(&e)) return on_event(pointer_down_event{*dbl});
			return false;
		}

		// A key a window offers its application before the typing control that has the focus - Escape, Tab,
		// Return, Up and Down - which the control takes first now: an edit's open list of suggestions is
		// worked with them.
		virtual bool claims_key(platform::key /*key*/, platform::key_state /*keys*/) const { return false; }
		// A control hears the presses it takes, the left button's unless it says otherwise; one it takes never
		// reaches its frame's host - a middle click that closes a document's tab.
		virtual bool takes(const platform::pointer_event& e) const
		{
			return e.button == platform::pointer_button::left;
		}
		virtual std::vector<command_ptr> context_commands(core::pointi /*loc*/) { return {}; }
		virtual platform::cursor cursor_at(core::pointi /*loc*/) const { return platform::cursor::normal; }
		virtual core::recti caret_bounds() const { return {}; }

		// The module's plumbing: the input manager that last found it, looked up by its id, so a control whose
		// window has gone finds none.
		input_manager* input() const noexcept;
		control_host* host() const;
		render::measure_context* metrics() const;
		double scale() const;
		void invalidate() const;
		void invalidate(core::recti r) const;
		// Asks its window to lay the tree out again.
		void invalidate_layout() const;
		bool is_focused() const;
		void take_focus(bool select_all);
		// Where its own coordinates - the ones it draws and is given the pointer in - sit in its frame's
		// client pixels, and on screen.
		core::pointi origin() const
		{
			return traits.local_coordinates ? core::pointi{_origin.x + bounds.left, _origin.y + bounds.top} : _origin;
		}
		core::pointi screen_offset() const;
		// Where it is in its frame's client pixels.
		core::recti frame_bounds() const { return bounds.offset(_origin); }
		// Where it takes pointer input in its frame's client pixels: clipped by any enclosing scroll viewport.
		core::recti hit_bounds() const
		{
			const auto fb = frame_bounds();
			return _clip ? fb.intersection(*_clip) : fb;
		}

		// Told by the input manager that found it where it is, and whether everything above it is enabled.
		void found(input_manager& input, core::pointi origin, bool ancestors_are_enabled,
		           std::optional<core::recti> clip = std::nullopt);
		// Taken by the input manager that has just found it: whether it asked for the focus first.
		bool take_focus_request();

	private:
		friend class input_manager;
		template <class, class> friend class control_with_features;

		struct system_key_handlers
		{
			bool (*key)(control&, platform::key, platform::key_state, bool);
			bool (*active)(const control&);
			void (*cancel)(control&);

			explicit operator bool() const noexcept { return key != nullptr; }
		};

		struct caption_handlers
		{
			int (*at)(const control&, core::pointi);
			bool (*contains)(const control&, int);
			void (*invoke)(control&, int);

			explicit operator bool() const noexcept { return at != nullptr; }
		};

		struct features
		{
			system_key_handlers system_keys;
			caption_handlers caption;
			void (*tick)(control&);
		};

		static constexpr features no_features{};
		const features* _features = &no_features;
		// The input manager that last found it, by its id.
		uint32_t _input_id = 0;
		mutable core::pointi _origin;
		mutable std::optional<core::recti> _clip;
		bool _focus_requested = false;
	};

	// Opt in to ticks or a complete group of system-key or caption operations. The bindings are shared by
	// controls of the same type; the input manager still finds the controls in the element tree.
	template <class Derived, class Base> class control_with_features : public Base
	{
		friend Derived;

		template <class... Args> explicit control_with_features(Args&&... args) : Base(std::forward<Args>(args)...)
		{
			this->_features = bindings();
		}

		static const control::features* bindings() noexcept
		{
			static constexpr auto result = bind_features();
			return &result;
		}

		static consteval control::features bind_features()
		{
			control::features result{};
			if constexpr (requires { &Derived::on_system_key; } || requires { &Derived::in_system_mode; } ||
			              requires { &Derived::cancel_system_mode; })
			{
				result.system_keys = {
					[](control& c, platform::key key, platform::key_state keys, bool down)
				{ return static_cast<Derived&>(c).on_system_key(key, keys, down); },
					[](const control& c) { return static_cast<const Derived&>(c).in_system_mode(); },
					[](control& c) { static_cast<Derived&>(c).cancel_system_mode(); },
				};
			}
			if constexpr (requires { &Derived::caption_button_at; } || requires { &Derived::has_caption_button; } ||
			              requires { &Derived::invoke_caption; })
			{
				result.caption = {
					[](const control& c, core::pointi loc)
				{ return static_cast<const Derived&>(c).caption_button_at(loc); },
					[](const control& c, int id) { return static_cast<const Derived&>(c).has_caption_button(id); },
					[](control& c, int id) { static_cast<Derived&>(c).invoke_caption(id); },
				};
			}
			if constexpr (requires { &Derived::on_control_tick; })
				result.tick = [](control& c)
				{
					static_cast<Derived&>(c).on_control_tick();
				};
			return result;
		}
	};

	// A push, check or radio button, or a command link.
	class button : public control
	{
	public:
		// As given, with its mnemonic marker.
		std::string text() const;
		void text(std::string_view words);
		bool checked() const;
		// Checked from code, which is not reported.
		void checked(bool on);
		void click();

	private:
		friend class drawn_button;
		friend class input_manager;
		button() noexcept { traits.kind = control_kind::button; }
		void notify_changed();
	};

	// Text is UTF-8 with '\n' line breaks, and offsets count its bytes. text(text) from code puts the
	// caret at the end and, being the owner's own value, is not reported to changed; a multi-line edit without
	// the focus shows the text from its first line, and its caret once it has the focus. A negative offset is
	// the end of the text. The field is the palette's edit_background, the one installed as it is drawn, until
	// set_background pins a colour of the application's own.
	class edit : public control
	{
	public:
		std::string text() const;
		void text(std::string_view words);
		// What the empty box says it is for, shown while it holds nothing: edit_styles::cue.
		std::string cue() const;
		void select(int start, int end);
		void select_all();
		void set_icon(icon_index icon);
		void set_background(core::color32 bg);
		void auto_completes(const std::vector<std::string>& texts);

	protected:
		edit() noexcept { traits.kind = control_kind::edit; }
	};

	// A value from a range, chosen along a track by its thumb, the arrows, Home and End.
	class slider_control : public control
	{
	public:
		int value() const;
		int min_value() const;
		int max_value() const;
		// Moves the thumb from code, which is not reported.
		void value(int position);

	protected:
		slider_control() noexcept { traits.kind = control_kind::slider; }
	};

	class toolbar : public control
	{
	public:
		// A button as the toolbar shows it now - its command, name, state, and where it is in its frame's client
		// pixels, empty while hidden - for whoever works the toolbar from outside it: an agent, a test.
		struct shown_button
		{
			command_ptr command;
			std::string text;
			core::recti bounds;
			bool visible = false;
			bool enabled = false;
			bool checked = false;
		};

		// Its extent with every shown button, measured by mc: a toolbar is measured for the slot it is given
		// before a frame finds it, so it cannot take its text metrics from the frame.
		core::sizei measure_toolbar(render::measure_context& mc, int cx);
		void update_button_state(bool resize, bool text_changed);
		// Where a command's button is on screen; empty when it has none.
		core::recti button_bounds(const command_ptr& command) const;
		// Its buttons, in order, separators left out.
		std::vector<shown_button> buttons() const;
		// Drops a command's button's menu down from the button, as a press on it does - for a key that opens it, as
		// Alt+F opens a browser's - and returns once it has closed: false where no button the toolbar shows can open it.
		bool open_menu(const command_ptr& command);

	protected:
		toolbar() noexcept { traits.kind = control_kind::toolbar; }
	};

	class date_time_control : public control
	{
	public:
		// The date as it is shown.
		std::string text() const;
		core::date_t value() const;
		// Shows another date, as choosing it would: the owner hears of it, and anything typed but not yet
		// finished is dropped.
		void value(core::date_t date);

	protected:
		date_time_control() noexcept { traits.kind = control_kind::date_time; }
	};

	// One of a list chosen, shown on a button that drops the list down in a menu. The arrows, Home, End, Page Up and
	// Page Down choose another in place, as the wheel does while it has the keyboard; Space, F4, Alt with an arrow and a
	// press drop the list down. What the user chooses is reported; what code chooses is not.
	class dropdown_list : public control
	{
	public:
		// The one chosen, or -1 for none.
		[[nodiscard]] int selected() const;
		void select(int index);
		[[nodiscard]] const std::vector<std::string>& items() const;
		// Another list, and the one of it chosen.
		void items(std::vector<std::string> labels, int selected);
		// The one chosen as it is shown; empty with none chosen.
		[[nodiscard]] std::string text() const;

	protected:
		dropdown_list() noexcept { traits.kind = control_kind::dropdown; }
	};

	// How far work has got: a pill that fills from 0 to 1 or, while how much is unknown, along which a third of it
	// slides. It takes no input.
	class progress_bar : public control
	{
	public:
		// nullopt while how much is unknown.
		[[nodiscard]] std::optional<double> value() const;
		void value(std::optional<double> fraction);

	protected:
		progress_bar() noexcept { traits.kind = control_kind::progress; }
	};

	using dropdown_list_ptr = std::unique_ptr<dropdown_list>;
	using progress_bar_ptr = std::unique_ptr<progress_bar>;

	class tab_strip;
	class view_base;

	// Zero-RTTI tag-checked downcast for built-in control types using control::traits.kind.
	template <class T> [[nodiscard]] T* control_cast(control* const c) noexcept
	{
		if (!c) return nullptr;
		if constexpr (std::same_as<T, control>) return c;
		else if constexpr (std::same_as<T, button>)
			return c->traits.kind == control_kind::button ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, edit>)
			return c->traits.kind == control_kind::edit ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, slider_control>)
			return c->traits.kind == control_kind::slider ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, toolbar>)
			return c->traits.kind == control_kind::toolbar ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, date_time_control>)
			return c->traits.kind == control_kind::date_time ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, dropdown_list>)
			return c->traits.kind == control_kind::dropdown ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, progress_bar>)
			return c->traits.kind == control_kind::progress ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, tab_strip>)
			return c->traits.kind == control_kind::tab_strip ? static_cast<T*>(c) : nullptr;
		else if constexpr (std::same_as<T, view_base>)
			return c->traits.kind == control_kind::view ? static_cast<T*>(c) : nullptr;
		else
		{
			static_assert(!std::same_as<T, T>, "control_cast supports built-in ui::control types");
			return nullptr;
		}
	}

	template <class T> [[nodiscard]] const T* control_cast(const control* const c) noexcept
	{
		return control_cast<T>(const_cast<control*>(c));
	}

	// The chrome round what an application shows, made apart from any frame: a toolbar of commands' buttons.
	// The controls content is made of come from ui/compose.h: push_button, checkbox, text_input, slider and the rest.
	toolbar_ptr make_toolbar(const toolbar_styles& styles, const std::vector<command_ptr>& buttons);

	// Calls f(element, offset, visible, ancestors_enabled) for root and everything under it, in the tree's
	// order: offset is where content coordinates sit in the frame, visible whether it and every element
	// above it are, and ancestors_enabled whether every element above it is enabled. Hidden subtrees are
	// skipped unless with_hidden.
	void walk_tree(element& root, core::pointi offset, bool with_hidden,
	               core::function_ref<void(element&, core::pointi, bool, bool)> f);

	// Told each time a drawn control acts for whoever works it - a button pressed, checked or chosen, a toolbar's
	// command run or menu opened, an edit's text typed, pasted or chosen, a slider let go of or stepped, a date chosen
	// - with the toolbar button's command where there is one: for an application that counts what has been used. One
	// listener, told on the UI thread; an empty one stops the telling.
	using control_used_listener = std::function<void(const control& used, const command_ptr& command)>;
	void on_control_used(control_used_listener listener);

	// Where a word's underline is drawn in an edit, in its frame's client pixels; empty when the
	// range is not laid out. For the tests that pin the underline to the characters it marks.
	core::recti probe_edit_range_bounds(const edit* edit, size_t start, size_t end);
	// The commands an edit's context menu holds for a press at loc, in client pixels.
	std::vector<command_ptr> probe_edit_context_commands(edit* edit, core::pointi loc);
	// What an edit completing a typed path lists on a worker: the names of the folders in a folder - its
	// shares, when it names a computer - sorted. A test stands in for a slow drive with its own; an empty one
	// puts the platform's back.
	using folder_lister = std::function<std::vector<std::string>(const std::string& folder)>;
	void test_folder_lister(folder_lister lister);
}
