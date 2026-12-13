// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Text to read rather than edit - wrapped to its width and as tall as its lines, selected as a text field's
// is, with the web and mail addresses in it as links - and the one selection the selectable texts of a panel share.

#pragma once

#include "libdesktop/ui/edit_model.h"
#include "libdesktop/ui/elements.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ui
{
	// The one selection the selectable texts of a panel share, as a document has one: which text holds it - by the
	// name the panel gives it, which lasts as the panel is made again while what it shows loads - what is selected in
	// it, and whether it has the keyboard, which a press on a text gives it and a press elsewhere in the panel takes
	// back (release), leaving the selection shown dimmed. The panel's owner answers Copy and Select all from it while it
	// has the keyboard. Offsets are bytes of the text, its line breaks each a '\n'.
	class selectable_texts
	{
	public:
		std::string name;
		std::string text;
		size_t anchor = 0;
		size_t caret = 0;
		bool focused = false;

		[[nodiscard]] bool holds(const std::string_view n, const std::string_view t) const noexcept
		{
			return name == n && text == t;
		}

		[[nodiscard]] bool has_selection() const noexcept { return anchor != caret; }
		[[nodiscard]] size_t selection_start() const noexcept { return std::min(anchor, caret); }
		[[nodiscard]] size_t selection_end() const noexcept { return std::max(anchor, caret); }
		[[nodiscard]] std::string selected_text() const;

		// The text called n, which shows t, takes the selection - and the keyboard.
		void select(std::string_view n, std::string_view t, size_t from, size_t to);
		// All of the text holding the selection, as Select all chooses it.
		void select_all() noexcept;
		// Takes the keyboard back, as a press elsewhere in the panel does: whether it had it.
		bool release() noexcept;
		// Drops what is selected, as Escape does: whether anything was.
		bool clear() noexcept;
	};

	using selectable_texts_ptr = std::shared_ptr<selectable_texts>;

	// A link in a selectable text: its bytes, and where it goes.
	struct text_link
	{
		size_t start = 0;
		size_t end = 0;
		std::string url;
	};

	// Text to read rather than edit, wrapped to the width it is given and as tall as its lines. A drag over it selects,
	// a double click selects a word and Shift extends what is selected, as in a text field. The web and mail addresses
	// in it are links: a click that does not drag opens one, and a drag that starts on one selects. A press on it gives
	// it the keyboard, for the Copy and Select all of the panel it is in.
	class selectable_text : public element
	{
	public:
		using link_opener = std::function<void(std::string_view url)>;

		// name is what the panel's texts know it by; without texts it keeps a selection of its own.
		explicit selectable_text(std::string_view text, selectable_texts_ptr texts = {}, std::string name = {},
		                         const element_options& options = flex_item::stretch,
		                         render::font_face font = render::font_face::dialog);
		~selectable_text() noexcept override;

		[[nodiscard]] const std::string& text() const noexcept { return _model.text(); }
		[[nodiscard]] const std::string& name() const noexcept { return _name; }
		[[nodiscard]] const selectable_texts_ptr& texts() const noexcept { return _texts; }
		[[nodiscard]] const std::vector<text_link>& links() const noexcept { return _links; }

		// Whether the selection is in this text, and what of it is selected.
		[[nodiscard]] bool holds_selection() const noexcept;
		[[nodiscard]] bool has_selection() const noexcept { return holds_selection() && _texts->has_selection(); }
		[[nodiscard]] std::string selected_text() const;
		void select(size_t anchor, size_t caret);
		// The word holding offset, as a double click on it chooses it.
		void select_word(size_t offset);
		void select_all() { select(0, text().size()); }

		// A link opens with platform::open unless opener is given: a test's, which records it.
		void open_links_with(link_opener opener) { _open = std::move(opener); }
		void open_link(size_t index) const;

		// Where each link starts as drawn - the part of its first line it covers - in content coordinates, as bounds
		// are: the keyboard and an agent press a link there.
		[[nodiscard]] std::vector<core::recti> link_bounds() const;
		// The link drawn at loc, or -1.
		[[nodiscard]] int link_at(core::pointi loc, core::pointi element_offset) const;
		// The boundary nearest loc, as a press there finds it - or, for a word, the start of the character under it.
		[[nodiscard]] size_t offset_at(core::pointi loc, core::pointi element_offset, bool character = false) const;

		// The link the pointer is over, which is underlined: -1 for none.
		[[nodiscard]] int hot_link() const noexcept { return _hot_link; }
		void hot_link(const int index) noexcept { _hot_link = index; }

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void dispatch_event(const element_event& event) override;
		// A press anywhere on it selects, so a window moved by its ground leaves it alone.
		bool is_control_area(core::pointi loc, core::pointi element_offset) const override;
		controller_ptr controller_from_location(element_host& host, core::pointi loc, core::pointi element_offset,
		                                        hit_test_context& ctx) override;

	private:
		struct laid_out_lines;

		text_edit_model _model{true};
		std::string _name;
		selectable_texts_ptr _texts;
		std::vector<text_link> _links;
		link_opener _open;
		render::font_face _font = render::font_face::dialog;
		mutable std::unique_ptr<laid_out_lines> _lines;
		int _hot_link = -1;

		const laid_out_lines& laid_out(render::measure_context& mc, int width) const;
		// Each piece of a link on a line it is drawn on, in content coordinates.
		[[nodiscard]] std::vector<core::recti> link_rects(size_t index) const;
	};

	// The selectable text drawn at a point, and where its content coordinates sit, as controller_from_location's
	// element_offset says.
	struct selectable_text_hit
	{
		selectable_text* text = nullptr;
		core::pointi offset;

		explicit operator bool() const noexcept { return text != nullptr; }
	};

	// The selectable text drawn at loc in what root holds, root itself included, root's bounds moved by offset as
	// controller_from_location's are; none where there is none.
	[[nodiscard]] selectable_text_hit selectable_text_at(element& root, core::pointi loc, core::pointi offset);
}
