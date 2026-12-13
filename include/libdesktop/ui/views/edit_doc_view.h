// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Editable document view policy and text-buffer editing commands.

#pragma once

#include "libdesktop/ui/views/doc_view.h"

namespace ui
{
	class edit_doc_view : public doc_view
	{
	public:
		edit_doc_view(view_host& host, const view_theme& theme, view_context& context = view_context::none(),
		              text_clipboard& clipboard = text_clipboard::system()) : doc_view(host, theme, context, clipboard)
		{
			traits.typing = true;
			traits.forwards_unhandled_keys = true;
			traits.focus_on_click = true;
			traits.wants_return = true;
		}

		// The theme outlives the view, so a temporary one is refused.
		template <class... Rest> edit_doc_view(view_host&, const view_theme&&, Rest&&...) = delete;

		~edit_doc_view() override = default;

		[[nodiscard]] bool allows_text_drag() const override { return _doc && !_doc->is_read_only(); }
		[[nodiscard]] bool is_editable() const override { return true; }

		bool on_event(const control_event& event) override
		{
			return ui::dispatch_or(event, [this](const control_event& e) { return doc_view::on_event(e); },
			                       [this](const text_event& e) -> bool
			{
				clear_composition();
				if (!_doc || !_doc->query_editable() || e.text.empty()) return false;

				undo_group group(*_doc);
				const auto pos = _doc->delete_text(group, _doc->selection());
				_doc->select(_doc->insert_text(group, pos, e.text));
				reset_caret_blink();
				return true;
			},
			                       [this](const text_editing_event& e) -> bool
			{
				if (!_doc || !_doc->query_editable()) return false;
				if (_composition.text == e.text && _composition.start == e.start && _composition.length == e.length)
					return true;
				_composition.text.assign(e.text);
				_composition.start = std::max(0, e.start);
				_composition.length = std::max(0, e.length);
				reset_caret_blink();
				invalidate();
				return true;
			}, [this](const key_event& e) -> bool
			{
				if (!_doc) return doc_view::on_event(e);

				if (e.key == platform::key::backspace && !e.keys.has_command_modifier())
				{
					clear_composition();
					_doc->edit_delete_back();
					reset_caret_blink();
					return true;
				}
				if (e.key == platform::key::backspace && e.keys.word_modifier())
				{
					clear_composition();
					if (!_doc->has_selection()) _doc->move_word_left(true);
					if (_doc->has_selection()) _doc->edit_delete();
					reset_caret_blink();
					return true;
				}
				if (e.key == platform::key::tab && !e.keys.shift && !e.keys.has_command_modifier())
				{
					clear_composition();
					_doc->edit_tab();
					reset_caret_blink();
					return true;
				}
				if (e.key == platform::key::tab && e.keys.shift && !e.keys.has_command_modifier())
				{
					clear_composition();
					_doc->edit_untab();
					reset_caret_blink();
					return true;
				}
				// Return is a key and never text - Windows' WM_CHAR '\r' and SDL's text input leave it out
				if (e.key == platform::key::enter && !e.keys.has_command_modifier())
				{
					clear_composition();
					if (_doc->query_editable())
					{
						undo_group group(*_doc);
						const auto pos = _doc->delete_text(group, _doc->selection());
						_doc->select(_doc->insert_text(group, pos, "\n"));
					}
					reset_caret_blink();
					return true;
				}
				if (e.key == platform::key::del && !e.keys.shift && !e.keys.has_command_modifier())
				{
					clear_composition();
					_doc->edit_delete();
					reset_caret_blink();
					return true;
				}
				if (e.key == platform::key::del && !e.keys.shift && e.keys.word_modifier())
				{
					clear_composition();
					if (!_doc->has_selection()) _doc->move_word_right(true);
					if (_doc->has_selection()) _doc->edit_delete();
					reset_caret_blink();
					return true;
				}
				if (e.keys.primary() && !e.keys.alt && (e.key == platform::key::z || e.key == platform::key::y))
				{
					clear_composition();
					if (!_doc->query_editable()) return true;
					if (e.key == platform::key::z && !e.keys.shift) _doc->edit_undo();
					else if ((e.key == platform::key::y && !e.keys.shift) ||
					         (e.key == platform::key::z && e.keys.shift))
						_doc->edit_redo();
					reset_caret_blink();
					return true;
				}

				return doc_view::on_event(e);
			});
		}

	protected:
		[[nodiscard]] bool can_cut_text() const override { return _doc && _doc->has_selection(); }

		[[nodiscard]] bool can_paste_text() const override
		{
			return _doc && _doc->query_editable() && !clipboard_text().empty();
		}

		[[nodiscard]] bool can_delete_text() const override
		{
			return _doc && (_doc->has_selection() || _doc->query_editable());
		}

		// Copy first: deleting before a refusing clipboard loses text from both
		// places, and an undo is not an acceptable recovery path for a cut command.
		bool cut_text_to_clipboard() override
		{
			if (!_doc || !_doc->has_selection() || !_doc->query_editable()) return false;
			if (!set_clipboard(_doc->copy())) return false;
			_doc->edit_delete();
			return true;
		}

		bool paste_text_from_clipboard() override
		{
			if (!can_paste_text()) return false;
			_doc->edit_paste(clipboard_text());
			return true;
		}

		bool delete_selected_text() override
		{
			if (!_doc || !_doc->query_editable()) return false;
			_doc->edit_delete();
			return true;
		}
	};
}
