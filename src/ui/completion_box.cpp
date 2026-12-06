// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The editing session of a box with completions: asking as the user types, previewing, accepting, choosing
// and closing again, and drawing the results onto a picture of the window.

#include "libdesktop/ui.h"
#include "libdesktop/ui/completion_box.h"
#include "libdesktop/render/software.h"
#include "controls_internal.h"

namespace ui
{
	std::unique_ptr<completion_box> completion_box::make(options o, events e, platform::executor executor)
	{
		std::unique_ptr<completion_box> result(new completion_box(std::move(o), std::move(e), std::move(executor)));
		result->create_controls();
		return result;
	}

	completion_box::completion_box(options o, events e, platform::executor executor) :
		_options(std::move(o)), _events(std::move(e)), _executor(std::move(executor))
	{
		completion_list::options list_options;
		list_options.rows_shown = _options.rows_shown;
		list_options.auto_select_first = _options.auto_select_first;
		list_options.font = _options.font;
		list_options.no_results_message = _options.no_results_message;
		_list = std::make_unique<completion_list>(std::move(list_options));
	}

	completion_box::~completion_box()
	{
		// An answer on its way finds nothing to show, and the edit going last tells a box with no session.
		++*_latest;
		_active = false;
		_events = {};
	}

	void completion_box::create_controls()
	{
		// The edit and the popup are the box's own, so what they call back on is there while they are.
		edit_styles styles;
		styles.rounded_corners = true;
		styles.select_all_on_focus = _options.select_all_on_focus;
		styles.font = _options.font;
		styles.cue = _options.cue;
		styles.capture_key_down = [this](const platform::key key, const platform::key_state keys)
		{
			return this->key(key, keys);
		};
		styles.claims_key = [this](const platform::key key, const platform::key_state keys)
		{
			return claims_key(key, keys);
		};
		// The box is where an application's address or search is typed, so its shortcuts still work there
		styles.forwards_unhandled_keys = true;

		_edit = detail::make_edit(styles, {}, [this](const std::string& text) { typed(text); });

		_popup = std::make_unique<completion_popup>(*_list,
		                                            completion_popup::events{[this](const int row) { choose(row); }});
	}

	std::string completion_box::text() const
	{
		return _edit ? _edit->text() : std::string{};
	}

	void completion_box::set_text(const std::string_view text)
	{
		// Text from code is the box's own and is not reported back as typing
		if (_edit) _edit->text(text);
	}

	void completion_box::begin(completion_provider_ptr provider, const std::string_view text, const bool select_all)
	{
		_provider = provider ? std::move(provider) : _default;
		_active = true;
		_answered = false;
		_session.begin(text);
		_list->clear();
		set_text(text);

		if (_edit)
		{
			_edit->focus();
			if (select_all) _edit->select_all();
		}

		ask(text);
	}

	void completion_box::cancel()
	{
		if (!_active) return;
		const auto outcome = _session.end();
		if (outcome.set_edit_text) set_text(outcome.edit_text);
		finish(end_reason::cancelled);
	}

	void completion_box::focus_changed(const bool focused)
	{
		if (focused)
		{
			if (!_active && _default) begin(_default, text(), true);
			return;
		}

		if (!_active) return;
		const auto outcome = _session.end();
		if (outcome.set_edit_text) set_text(outcome.edit_text);
		finish(end_reason::focus_lost);
	}

	void completion_box::layout_changed()
	{
		if (_active && _edit && _popup->visible()) _popup->refresh(*_edit, _options.min_popup_width);
	}

	void completion_box::typed(const std::string_view text)
	{
		if (!_active)
		{
			if (!_default) return;
			_provider = _default;
			_active = true;
			_session.begin({});
		}

		_session.typed(text);
		ask(text);
	}

	void completion_box::ask(const std::string_view text)
	{
		if (!_provider) return;

		const auto generation = ++*_latest;
		_query = {};
		_query.text = text;
		_query.generation = generation;
		_query.latest = _latest;

		auto job = _provider->prepare(_query);
		if (!job) return;

		_list->busy(true);
		_popup->invalidate();

		// The worker holds the job and the answer's way back, never the box. Work refused - the process is closing - leaves
		// nothing to wait for.
		auto answer = _scope.guard([this, generation](completion_results results)
		{ answered(generation, std::move(results)); });
		const auto taken = _executor.background([answer = std::move(answer), job = std::move(job), generation,
		                                         latest = _latest, foreground = _executor.foreground]() mutable
		{
			auto results = job();
			if (latest->load(std::memory_order_relaxed) != generation) return;

			foreground([answer = std::move(answer), results = std::move(results)]() mutable
			{ answer(std::move(results)); });
		});
		if (!taken) _list->busy(false);
	}

	void completion_box::answered(const uint64_t generation, completion_results results)
	{
		if (!_active || generation != _latest->load(std::memory_order_relaxed)) return;

		_list->show(std::move(results));
		_answered = true;
		show_popup();
	}

	bool completion_box::draw_results(const core::surface_ptr& picture) const
	{
		auto* const mc = _edit ? _edit->metrics() : nullptr;
		if (!_active || !_answered || !shows_results() || !mc || !picture || picture->empty()) return false;

		const auto context = render::create_surface_context(picture);
		if (!context) return false;

		// As the popup's own window draws, at the edit's scale
		context->update_font_size(core::round(mc->scale_factor * render::default_font_size));
		context->scale_metrics(mc->scale_factor);

		// A copy, so the popup's own list stays laid out where it shows
		completion_list copy(_list->settings());
		copy.show(_list->results());
		copy.select(_list->selected());
		copy.busy(_list->busy());
		copy.layout(*context, _popup->frame_place(*_edit, *context, _options.min_popup_width));
		copy.scroll_to(_list->top());
		copy.render(*context, {});
		return !context->render().failed;
	}

	bool completion_box::shows_results() const
	{
		return _list->size() > 0 || !_list->results().message.empty() || !_options.no_results_message.empty();
	}

	void completion_box::show_popup()
	{
		if (!_edit) return;
		if (!shows_results()) _popup->hide();
		else if (_popup->visible()) _popup->refresh(*_edit, _options.min_popup_width);
		else _popup->show(*_edit, _options.min_popup_width);
	}

	void completion_box::preview_selected()
	{
		_popup->invalidate();
		if (!_options.preview_on_arrow) return;

		const auto* item = _list->selected_item();
		if (!item || item->edit_text.empty()) return;

		_session.preview();
		set_text(item->edit_text);
	}

	void completion_box::accept()
	{
		const auto* item = _list->selected_item();
		const auto outcome = _session.accept(item && !item->edit_text.empty(),
		                                     item ? std::string_view(item->edit_text) : std::string_view{});
		if (!outcome.handled) return;

		if (outcome.set_edit_text) set_text(outcome.edit_text);
		if (outcome.refresh_completions) ask(outcome.edit_text);
	}

	void completion_box::commit()
	{
		const auto* item = _list->selected_item();

		if (item && item->accept_on_enter)
		{
			accept();
			return;
		}

		const auto text = _session.commit(item != nullptr,
		                                  item ? std::string_view(item->edit_text) : std::string_view{}, this->text());

		// Finishing clears the list the item lives in, and the provider may be replaced by what the action does
		std::optional<completion_item> chosen;
		if (item) chosen = *item;
		const auto provider = _provider;
		completion_query q;
		q.text = item && item->edit_text.empty() ? this->text() : text;

		finish(end_reason::committed);

		if (chosen && chosen->action) chosen->action();
		else if (provider) provider->commit(q, chosen ? &*chosen : nullptr);
	}

	void completion_box::escape()
	{
		const auto outcome = _session.escape();
		if (outcome.set_edit_text) set_text(outcome.edit_text);

		if (outcome.select_first_completion)
		{
			_list->select(_list->size() > 0 ? 0 : -1);
			_popup->invalidate();
		}

		if (outcome.close_popup) finish(end_reason::cancelled);
	}

	void completion_box::choose(const int row)
	{
		if (!_active || row < 0 || row >= static_cast<int>(_list->size())) return;
		_list->select(row);
		commit();
	}

	void completion_box::finish(const end_reason reason)
	{
		if (!_active) return;
		_active = false;
		_answered = false;

		// What is still being found for this session is not wanted now
		++*_latest;
		_popup->hide();
		_list->clear();

		if (_events.ended) _events.ended(reason);
	}

	bool completion_box::claims_key(const platform::key key, const platform::key_state keys) const
	{
		if (keys.has_command_modifier()) return false;
		const auto works = key == platform::key::escape || key == platform::key::enter || key == platform::key::up ||
		                   key == platform::key::down;
		// Without a session, the box still answers Enter and Escape, and the arrows ask for its list
		return _active ? works || key == platform::key::tab : works && _default;
	}

	bool completion_box::key(const platform::key key, const platform::key_state keys)
	{
		if (keys.has_command_modifier()) return false;

		// The keyboard came back with no session under way - the window was away - so one begins
		if (!_active)
		{
			if (!_default || !claims_key(key, keys)) return false;
			begin(_default, text(), false);
			if (key == platform::key::up || key == platform::key::down) return true;
		}

		switch (key)
		{
		case platform::key::down:
		case platform::key::up:
			_list->step(key == platform::key::down ? 1 : -1, true);
			preview_selected();
			return true;
		case platform::key::page_down:
		case platform::key::page_up:
			_list->page(key == platform::key::page_down ? 1 : -1);
			preview_selected();
			return true;
		case platform::key::tab:
			// Tab stays in the box, whether or not there is something to accept
			if (!keys.shift) accept();
			return true;
		case platform::key::enter: commit(); return true;
		case platform::key::escape: escape(); return true;
		default: return false;
		}
	}
}
