// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Agent window state, forms, dialog/menu inspection and serialization, target walking (agent_walk),
// command resolution, modal checks, and synthetic input dispatch shared by agent_window.cpp and agent_input.cpp.

#include "libdesktop/ui.h"
#include "libdesktop/ui/dialogs.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/menu.h"
#include "libdesktop/ui/menu_bar.h"
#include "libdesktop/ui/selectable_text.h"
#include "libdesktop/ui/tab_view.h"
#include "agent_internal.h"
#include "search_dialog.h"

#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#endif

using namespace std::literals;
using ui::agent_detail::join;
using ui::agent_detail::listed_dialog;
using ui::agent_detail::plain_label;
using ui::agent_detail::short_label;

namespace
{
	// The text an element shows where text is all it shows: a text, a link, or text to read and select.
	const std::string* shown_text(const ui::element& e)
	{
		switch (e.element_content())
		{
		case ui::content_kind::text:
		case ui::content_kind::link: return &static_cast<const ui::text_element_base&>(e).text();
		case ui::content_kind::selectable_text: return &static_cast<const ui::selectable_text&>(e).text();
		case ui::content_kind::generic: break;
		}

		return nullptr;
	}

	// A link in text as a target: called by where it goes, its & kept rather than read as marking a key, and needing
	// launch, since it opens in another program.
	void as_link(ui::agent_target& t, const ui::text_link& link)
	{
		std::string escaped;

		for (const auto c : link.url)
		{
			if (c == '&') escaped += '&';
			escaped += c;
		}

		t.kind = "link";
		t.label = short_label(escaped);
		t.need = ui::agent_tier::launch;
		t.why_needs = "opens a link in another program on the user's desktop";
	}

	std::string date_text(const core::date_t date)
	{
		return date.is_valid() ? date.to_xmp_date() : std::string{};
	}

	std::optional<core::date_t> parse_date(const std::string_view text)
	{
		core::date_t date;
		if (date.parse(core::trim(text)) && date.is_valid()) return date;
		return std::nullopt;
	}

	// What a field is called: its own label, or else what is read just before it - the heading above it, or the check
	// box it belongs to - where that is short enough to be one. A heading that goes on to explain is called by its
	// first sentence.
	std::string field_label(const std::string& own, const std::string& before)
	{
		constexpr size_t longest_label = 80;
		if (!own.empty()) return own;

		auto label = std::string(core::trim(before));
		if (const auto stop = label.find(". "); stop != std::string::npos) label.resize(stop);
		while (!label.empty() && (label.back() == ':' || label.back() == ' ' || label.back() == '.')) label.pop_back();
		return label.size() <= longest_label ? label : std::string{};
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Forms
	///////////////////////////////////////////////////////////////////////////////////////////////////

	void collect(const ui::agent_host& host, ui::element& e, const std::string& label, const bool enabled,
	             ui::agent_form& form, std::string& read_before)
	{
		if (!e.is_visible()) return;

		const auto here_enabled = enabled && e.is_enabled();
		auto here_label = label;
		ui::agent_element described;

		if (host.app().agent_describe(e, described) || ui::describe_search_dialog_element(e, described))
		{
			if (!described.title.empty())
			{
				form.titles.push_back(described.title);
				read_before = described.title;
			}

			if (!described.text.empty())
			{
				form.texts.push_back(described.text);
				if (described.title.empty()) read_before = described.text;
			}

			if (!described.label.empty()) here_label = plain_label(described.label);
			for (auto& row : described.rows) form.rows.push_back(std::move(row));
		}
		else if (const auto* const text = shown_text(e))
		{
			if (!text->empty())
			{
				form.texts.push_back(*text);
				read_before = *text;
			}
		}
		else if (e.kind == ui::element_kind::control)
		{
			auto& c = static_cast<ui::control&>(e);
			switch (c.traits.kind)
			{
			case ui::control_kind::button:
			{
				auto& button = static_cast<ui::button&>(c);
				const auto usable = here_enabled && button.enabled;
				auto says = plain_label(button.text());

				if (button.traits.push_button)
				{
					form.buttons.push_back(
						{ui::agent_control::of(button), std::move(says), button.traits.default_button, usable});
				}
				else
				{
					read_before = says;
					form.checks.push_back({ui::agent_control::of(button), std::move(says), button.checked(),
					                       button.traits.radio_group >= 0, usable});
				}
				break;
			}
			case ui::control_kind::edit:
			{
				auto& edit = static_cast<ui::edit&>(c);
				form.fields.push_back({ui::agent_control::of(edit),
				                       ui::agent_form::field_part::kind::text,
				                       field_label(here_label, read_before),
				                       edit.text(),
				                       {},
				                       here_enabled && edit.enabled});
				read_before.clear();
				break;
			}
			case ui::control_kind::date_time:
			{
				auto& date = static_cast<ui::date_time_control&>(c);
				form.fields.push_back({ui::agent_control::of(date),
				                       ui::agent_form::field_part::kind::date,
				                       field_label(here_label, read_before),
				                       date_text(date.value()),
				                       {},
				                       here_enabled && date.enabled});
				read_before.clear();
				break;
			}
			case ui::control_kind::dropdown:
			{
				auto& choice = static_cast<ui::dropdown_list&>(c);
				form.fields.push_back({ui::agent_control::of(choice), ui::agent_form::field_part::kind::choice,
				                       field_label(here_label, read_before), choice.text(), choice.items(),
				                       here_enabled && choice.enabled});
				read_before.clear();
				break;
			}
			default: break;
			}
		}

		e.visit_children([&](ui::element& child)
		{ collect(host, child, here_label, here_enabled, form, read_before); });
	}

	ui::agent_form dialog_form(const ui::agent_host& host, const ui::agent_dialog& d)
	{
		std::vector<ui::element*> roots;
		auto* const frame = ui::find_frame(d.frame);
		if (auto* const h = frame ? frame->listener() : nullptr)
			h->visit_elements([&roots](ui::element& e, core::pointi) { roots.push_back(&e); });
		auto form = host.read_form(roots);

		if (!d.title.empty() && (form.titles.empty() || form.titles.front() != d.title))
			form.titles.insert(form.titles.begin(), d.title);
		if (!d.message.empty() && std::ranges::find(form.texts, d.message) == form.texts.end())
			form.texts.insert(form.texts.begin(), d.message);
		return form;
	}

	void write_dialog(core::json::writer& json, const listed_dialog& d)
	{
		const auto& form = d.form;
		json.object();
		json.text("title", form.titles.empty() ? std::string{} : form.titles.front());
		if (d.system_prompt != 0) json.boolean("system", true);
		json.key("text").array();
		for (size_t i = 1; i < form.titles.size(); ++i) json.text(form.titles[i]);
		for (const auto& t : form.texts) json.text(t);
		json.end_array();
		json.key("buttons").array();

		for (const auto& b : form.buttons)
		{
			json.object().text("text", b.text).boolean("default", b.is_default).boolean("enabled", b.enabled);
			json.end_object();
		}

		json.end_array();
		form.write_checks_and_fields(json);

		if (!form.rows.empty())
		{
			json.key("rows").array();
			for (const auto& r : form.rows)
				json.object().text("text", r.text).boolean("selected", r.selected).end_object();
			json.end_array();
		}

		json.end_object();
	}

	// The open menu's rows: an item, or each button of a row of them, named by its path from the first level down.
	void add_menu_targets(std::vector<ui::agent_target>& out)
	{
		const auto* const session = ui::agent_detail::open_menu();
		if (!session) return;

		const auto levels = session->levels();
		std::vector<std::vector<std::string>> prefixes(levels.size());

		for (size_t l = 0; l < levels.size(); ++l)
		{
			const auto& level = levels[l];

			if (l > 0 && level.opened_from >= 0 && static_cast<size_t>(level.opened_from) < levels[l - 1].rows.size())
			{
				prefixes[l] = prefixes[l - 1];
				prefixes[l].emplace_back(ui::menu_row_text(levels[l - 1].rows[level.opened_from]));
			}

			const auto add = [&](const ui::menu_item_row& row, const std::string_view kind)
			{
				ui::agent_target t;
				t.scope = "menu";
				t.kind = kind;
				t.frame = level.popup;
				t.bounds = row.bounds;
				t.command = row.command;
				t.enabled = row.enabled;
				if (row.checked || (row.command && row.command->checkable)) t.checked = row.checked;
				if (!row.enabled && row.command) t.why_disabled = row.command->disabled_reason;
				t.submenu = row.submenu;
				t.path = prefixes[l];
				t.path.push_back(row.text);
				t.label = short_label(join(t.path, " > "));
				if (!t.bounds.is_empty()) out.push_back(std::move(t));
			};

			for (const auto& row : level.rows)
			{
				std::visit(core::overloaded{
							   [&](const ui::menu_item_row& item) { add(item, "item"); },
							   [&](const ui::menu_buttons_row& buttons)
				{
					for (const auto& cell : buttons.cells) add(cell, "button");
				},
							   [](const ui::menu_separator_row&) {},
							   [](const ui::menu_content_row&) {},
						   },
				           row);
			}
		}
	}

	// The first thing what an element shows says.
	std::string first_text(const ui::agent_host& host, const ui::element& e)
	{
		if (const auto* const text = shown_text(e); text && !text->empty()) return *text;

		if (ui::agent_element described; host.app().agent_describe(e, described))
		{
			if (!described.title.empty()) return described.title;
			if (!described.text.empty()) return described.text;
		}

		std::string found;
		e.visit_children([&](ui::element& child)
		{
			if (found.empty()) found = first_text(host, child);
		});
		return found;
	}
}

namespace ui::agent_detail
{
	std::vector<ui::agent_dialog> showing(const ui::agent_host& host, const bool visible_only)
	{
		std::vector<ui::agent_dialog> result;

		for (auto& d : host.app().agent_dialogs())
		{
			auto* const frame = ui::find_frame(d.frame);
			if (!frame || (visible_only && !frame->is_visible())) continue;
			result.push_back(std::move(d));
		}

		for (const auto& d : ui::shown_dialogs()) result.push_back({d.frame, d.title, d.message, false, {}});
		return result;
	}

	std::optional<ui::agent_dialog> front_dialog(const ui::agent_host& host)
	{
		auto dialogs = showing(host);
		if (dialogs.empty()) return std::nullopt;
		return std::move(dialogs.back());
	}

	// The dialogs, then what the system has put up in front of them all - a confirmation or an error - read as a
	// screen reader reads it, since nobody is there to answer it but the agent.
	std::vector<listed_dialog> dialogs_and_prompts(const ui::agent_host& host)
	{
		std::vector<listed_dialog> result;

		for (auto& d : showing(host))
		{
			listed_dialog listed;
			listed.form = dialog_form(host, d);
			listed.dialog = std::move(d);
			result.push_back(std::move(listed));
		}

		for (auto& prompt : platform::system_prompts())
		{
			listed_dialog listed;
			listed.system_prompt = prompt.id;
			listed.form.titles.push_back(std::move(prompt.title));
			listed.form.texts = std::move(prompt.texts);
			for (auto& b : prompt.buttons) listed.form.buttons.push_back({{}, std::move(b), false, true});
			result.push_back(std::move(listed));
		}

		return result;
	}

	// What each dialog showing work under way says - "Saving photo.avif..." - which is waited out, not answered.
	std::vector<std::string> work_shown(const ui::agent_host& host)
	{
		std::vector<std::string> result;

		for (const auto& d : showing(host))
		{
			if (!d.shows_work) continue;
			const auto form = dialog_form(host, d);
			auto texts = form.texts;
			if (texts.empty()) texts = form.titles;
			result.push_back(texts.empty() ? "working"s : join(texts, " "));
		}

		return result;
	}

	bool dialog_awaits_answer(const ui::agent_host& host)
	{
		if (platform::system_prompt_shown()) return true;
		const auto dialogs = showing(host);
		return std::ranges::any_of(dialogs, [](const ui::agent_dialog& d) { return !d.shows_work; });
	}

	void write_dialogs(core::json::writer& json, const std::vector<listed_dialog>& dialogs)
	{
		json.key("dialogs").array();
		for (const auto& d : dialogs) write_dialog(json, d);
		json.end_array();
	}

	std::string dialogs_text(const std::vector<listed_dialog>& dialogs)
	{
		std::string text;

		for (const auto& d : dialogs)
		{
			const auto& form = d.form;
			text += std::format("\n{}: {}", d.system_prompt != 0 ? "The system's dialog"sv : "Dialog"sv,
			                    form.titles.empty() ? "(untitled)"s : form.titles.front());
			for (size_t i = 1; i < form.titles.size(); ++i) text += "\n  " + form.titles[i];
			for (const auto& t : form.texts) text += "\n  " + t;
			text += form.checks_and_fields_text();

			if (!form.rows.empty())
			{
				text += "\n  rows:";
				for (const auto& r : form.rows) text += std::format(" [{}]{}", r.text, r.selected ? " (chosen)" : "");
			}

			if (!form.buttons.empty())
			{
				text += "\n  buttons:";
				for (const auto& b : form.buttons)
					text += std::format(" [{}]{}", b.text, b.enabled ? "" : " (disabled)");
			}
		}

		return text;
	}

	const ui::menu_session* open_menu()
	{
		const auto* const session = ui::open_menu_session();
		return session && !session->done() ? session : nullptr;
	}

	modal_state modal_now(const ui::agent_host& host)
	{
		modal_state s;
		if (const auto d = front_dialog(host); d && !d->shows_work) s.dialog = d->frame;

		if (const auto* const m = open_menu())
		{
			s.menu = m;
			s.levels = m->popups().size();
		}

		return s;
	}

	// Whether a dialog or a menu - or a deeper level of one - has opened since.
	bool opened_since(const ui::agent_host& host, const modal_state& before)
	{
		const auto now = modal_now(host);
		return now != before && (now.dialog || now.menu);
	}

	// The input a target or a step gives, to its frame by id: found again for each event, since the one before can close
	// it, and taking nothing once it has gone.
	bool send_pointer(const ui::frame_id id, const platform::pointer_action action,
	                  const platform::pointer_button button, const core::pointi loc, const platform::key_state keys)
	{
		auto* const frame = ui::find_frame(id);
		return frame && ui::send_pointer(*frame, action, button, loc, keys);
	}

	bool send_wheel(const ui::frame_id id, const core::pointi loc, const int delta, const platform::key_state keys)
	{
		auto* const frame = ui::find_frame(id);
		return frame && ui::send_wheel(*frame, loc, delta, keys);
	}

	bool send_context_menu(const ui::frame_id id, const core::pointi loc)
	{
		auto* const frame = ui::find_frame(id);
		return frame && ui::send_context_menu(*frame, loc);
	}

	bool send_key(const ui::frame_id id, const platform::key key, const platform::key_state keys)
	{
		auto* const frame = ui::find_frame(id);
		return frame && ui::send_key(*frame, key, keys);
	}

	bool send_text(const ui::frame_id id, const std::string_view utf8)
	{
		auto* const frame = ui::find_frame(id);
		return frame && ui::send_text(*frame, utf8);
	}

	bool send_key_down(const ui::frame_id id, const platform::key key, const platform::key_state keys)
	{
		auto* const frame = ui::find_frame(id);
		return frame && ui::send_key_down(*frame, key, keys);
	}

	bool send_key_up(const ui::frame_id id, const platform::key key, const platform::key_state keys)
	{
		auto* const frame = ui::find_frame(id);
		return frame && ui::send_key_up(*frame, key, keys);
	}

	bool send_click(const ui::frame_id frame, const core::pointi at, const platform::pointer_button button,
	                const platform::key_state keys)
	{
		return send_pointer(frame, platform::pointer_action::down, button, at, keys) &&
		       send_pointer(frame, platform::pointer_action::up, button, at, keys);
	}

}

// Forms, answered
///////////////////////////////////////////////////////////////////////////////////////////////////

std::string ui::agent_detail::type_label(const element& e)
{
	std::string name = typeid(e).name();

#if __has_include(<cxxabi.h>)
	auto status = 0;
	if (auto* const demangled = abi::__cxa_demangle(name.c_str(), nullptr, nullptr, &status); demangled)
	{
		if (status == 0) name = demangled;
		std::free(demangled); // NOLINT(cppcoreguidelines-no-malloc): __cxa_demangle allocates with malloc
	}
#endif

	for (const auto prefix : {"class "sv, "struct "sv})
	{
		if (name.starts_with(prefix)) name.erase(0, prefix.size());
	}

	if (const auto colons = name.rfind("::"); colons != std::string::npos) name.erase(0, colons + 2);
	while (!name.empty() && std::isdigit(static_cast<unsigned char>(name.front()))) name.erase(0, 1);
	return name;
}

void ui::agent_form::write_checks_and_fields(core::json::writer& json) const
{
	json.key("checks").array();

	for (const auto& c : checks)
	{
		json.object().text("text", c.text).boolean("checked", c.checked).boolean("radio", c.radio);
		json.boolean("enabled", c.enabled).end_object();
	}

	json.end_array();
	json.key("fields").array();

	for (const auto& f : fields)
	{
		json.object().text("label", f.label).text("text", f.text);
		if (f.type == field_part::kind::date) json.text("kind", "date");

		if (f.type == field_part::kind::choice)
		{
			json.text("kind", "choice").key("choices").array();
			for (const auto& item : f.choices) json.text(item);
			json.end_array();
		}

		json.boolean("enabled", f.enabled).end_object();
	}

	json.end_array();
}

std::string ui::agent_form::checks_and_fields_text() const
{
	std::string text;

	for (const auto& f : fields)
	{
		const auto choice = f.type == field_part::kind::choice;
		text += std::format("\n  {}field {}: '{}'{}",
		                    f.type == field_part::kind::date ? "date "s
		                    : choice                         ? "choice "s
		                                                     : ""s,
		                    f.label.empty() ? "(unlabelled)"s : f.label, f.text, f.enabled ? "" : " (disabled)");
		if (choice) text += std::format(" of {}", join(f.choices, ", "));
	}

	for (const auto& c : checks)
	{
		const auto* const mark = c.radio ? (c.checked ? "(o)" : "( )") : (c.checked ? "[x]" : "[ ]");
		text += std::format("\n  {} {}{}", mark, c.text, c.enabled ? "" : " (disabled)");
	}

	return text;
}

void ui::agent_form_answer::find_fields(const agent_form& form, const core::mcp::value& values, const field_need need,
                                        std::vector<std::string>& problems)
{
	if (!values.IsObject()) return;

	for (const auto& m : values.GetObject())
	{
		const std::string_view label(m.name.GetString(), m.name.GetStringLength());
		std::string value = m.value.IsString() ? std::string(m.value.GetString(), m.value.GetStringLength())
		                                       : std::string{};
		const auto found = std::ranges::find_if(form.fields,
		                                        [label](const auto& f) { return core::icmp(f.label, label) == 0; });

		if (found == form.fields.end())
		{
			if (need != field_need::may_appear) problems.push_back(std::format("there is no field '{}'", label));
		}
		else if (need == field_need::enabled && !found->enabled)
		{
			problems.push_back(std::format("the field '{}' is disabled", label));
		}
		else if (found->type == agent_form::field_part::kind::date && !parse_date(value))
		{
			problems.push_back(
				std::format("'{}' holds a date, given as yyyy-mm-dd or yyyy-mm-dd hh:mm:ss, not '{}'", label, value));
		}
		else if (found->type == agent_form::field_part::kind::choice &&
		         std::ranges::none_of(found->choices,
		                              [&value](const std::string& item) { return core::icmp(item, value) == 0; }))
		{
			problems.push_back(std::format("'{}' is one of {}, not '{}'", label, join(found->choices, ", "), value));
		}
		else
		{
			fills.emplace_back(*found, std::move(value));
		}
	}
}

void ui::agent_form_answer::find_checks(const agent_form& form, const core::mcp::value& values,
                                        std::vector<std::string>& problems)
{
	if (!values.IsObject()) return;

	for (const auto& m : values.GetObject())
	{
		const std::string_view text(m.name.GetString(), m.name.GetStringLength());
		const auto wanted = m.value.IsBool() && m.value.GetBool();
		const auto found = std::ranges::find_if(form.checks,
		                                        [text](const auto& c) { return core::icmp(c.text, text) == 0; });

		if (found == form.checks.end()) problems.push_back(std::format("there is no check box '{}'", text));
		else if (!found->enabled) problems.push_back(std::format("'{}' is disabled", text));
		else if (found->radio && !wanted)
			problems.push_back(std::format("'{}' is a radio button: choose another to turn it off", text));
		else ticks.emplace_back(*found, wanted);
	}
}

bool ui::agent_form_answer::changes_checks() const
{
	return std::ranges::any_of(ticks, [](const auto& tick) { return tick.first.checked != tick.second; });
}

// Each box as it stands when the answer reaches it - an earlier one may have changed it - and none that has gone.
void ui::agent_form_answer::tick() const
{
	for (const auto& [check, value] : ticks)
	{
		if (auto* const box = check.control.find<button>(); box && box->checked() != value) box->click();
	}
}

// Each field the answer still finds: typing in one, or choosing, can take those after it away.
void ui::agent_form_answer::fill() const
{
	for (const auto& [field, value] : fills)
	{
		if (field.type == agent_form::field_part::kind::date)
		{
			auto* const date = field.control.find<date_time_control>();
			if (const auto parsed = parse_date(value); date && parsed) date->value(*parsed);
			continue;
		}

		if (field.type == agent_form::field_part::kind::choice)
		{
			auto* const choice = field.control.find<dropdown_list>();
			if (!choice) continue;
			// As the keys choose it, which its owner hears of.
			const auto& items = choice->items();
			const auto index = std::ranges::find_if(items, [&value](const std::string& item) {
				return core::icmp(item, value) == 0;
			}) - items.begin();
			choice->focus();
			choice->send_event(key_event{platform::key::home, {}});
			for (auto i = 0; i < index; ++i) choice->send_event(key_event{platform::key::down, {}});
			continue;
		}

		auto* const edit = field.control.find<ui::edit>();
		if (!edit) continue;
		edit->focus();
		edit->select_all();
		edit->send_event(key_event{platform::key::del, {}});
		edit->send_event(text_event{value});
	}
}

ui::agent_control ui::agent_control::of(const control& c)
{
	const auto* const manager = c.input();
	return manager ? agent_control{manager->id(), c.id()} : agent_control{};
}

ui::control* ui::agent_control::find_control() const
{
	auto* const manager = id != 0 ? input_manager::find(input) : nullptr;
	return manager ? manager->find_control(id) : nullptr;
}

const core::mcp::value* ui::agent_named_values(const core::mcp::value& arguments, const std::string_view name)
{
	if (!arguments.IsObject()) return nullptr;
	const auto found = arguments.FindMember(core::mcp::value(rapidjson::StringRef(name.data(), name.size())));
	if (found == arguments.MemberEnd()) return nullptr;
	return found->value.IsObject() && found->value.MemberCount() > 0 ? &found->value : nullptr;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What the window offers
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::agent_walk::agent_walk(const agent_host& host, std::vector<agent_target>& out) : _host(host), _out(out)
{
}

void ui::agent_walk::target(const agent_region& region, agent_target t)
{
	if (t.bounds.is_empty()) return;
	t.scope = region.scope;
	if (!t.frame) t.frame = region.frame;
	t.visible = region.visible;
	t.reveal = region.reveal;
	_out.push_back(std::move(t));
}

void ui::agent_walk::add(const agent_region& region, agent_target t, element* const element, const int part)
{
	if (t.bounds.is_empty()) return;
	t.scope = region.scope;
	t.frame = region.frame;
	t.visible = region.visible;
	t.reveal = region.reveal;

	if (region.focus && element)
	{
		t.focus = [focus = region.focus, element, part, bounds = t.bounds]
		{
			focus(*element, part, bounds);
		};
	}

	_out.push_back(std::move(t));
}

void ui::agent_walk::control(const agent_region& region, ui::control& c, const std::string_view label)
{
	add_control(region, c, true, std::string(label));
}

void ui::agent_walk::host(const agent_region& region, frame_host& h)
{
	h.visit_elements([this, &region](element& e, const core::pointi offset)
	{ walk_element(region, e, offset, true, {}); });
}

void ui::agent_walk::elements(const agent_region& region, element& root, const core::pointi offset)
{
	walk_element(region, root, offset, true, {});
}

std::string ui::agent_walk::part_label(const element& e, const core::recti bounds, const core::pointi offset,
                                       command_ptr& command) const
{
	if (agent_element described; _host.app().agent_describe(e, described) && described.command)
	{
		command = described.command;
		return short_label(!command->toolbar_text.empty() ? command->toolbar_text : command->text);
	}

	if (const auto* const text = shown_text(e))
	{
		if (auto label = short_label(*text); !label.empty()) return label;
	}

	hover_bubble hover;
	hover.clear();
	e.tooltip(hover, bounds.center(), offset);

	if (hover.command)
	{
		command = hover.command;
		return short_label(command->text);
	}

	return hover.elements ? short_label(first_text(_host, *hover.elements)) : std::string{};
}

void ui::agent_walk::add_control(const agent_region& region, ui::control& c, const bool enabled,
                                 const std::string& label)
{
	if (!c.is_visible()) return;

	agent_target t;
	t.control = agent_control::of(c);
	t.bounds = c.frame_bounds();
	t.enabled = enabled && c.enabled;

	if (c.traits.kind == control_kind::toolbar)
	{
		const auto& toolbar = static_cast<const ui::toolbar&>(c);
		for (const auto& b : toolbar.buttons())
		{
			if (!b.visible || !b.command) continue;

			agent_target button = t;
			button.kind = "button";
			button.label = short_label(b.text);
			button.command = b.command;
			button.bounds = b.bounds;
			button.enabled = t.enabled && b.enabled;
			if (b.checked || b.command->checkable) button.checked = b.checked;
			if (!button.enabled) button.why_disabled = b.command->disabled_reason;
			add(region, std::move(button), nullptr, 0);
		}

		return;
	}

	if (const auto titles = menu_bar_titles(c); !titles.empty())
	{
		for (const auto& title : titles)
		{
			agent_target menu = t;
			menu.kind = "menu";
			menu.label = short_label(title.text);
			menu.command = title.menu;
			menu.bounds = title.bounds;
			menu.enabled = t.enabled && title.menu->enable;
			add(region, std::move(menu), nullptr, 0);
		}

		return;
	}

	if (c.traits.kind == control_kind::tab_strip)
	{
		const auto& strip = static_cast<const tab_strip&>(c);
		const auto& titles = strip.titles();

		for (size_t i = 0; i < titles.size(); ++i)
		{
			agent_target tab = t;
			tab.kind = "tab";
			tab.label = short_label(titles[i]);
			tab.bounds = strip.tab_bounds(static_cast<int>(i));
			tab.checked = static_cast<int>(i) == strip.selected();
			add(region, std::move(tab), nullptr, 0);
		}

		return;
	}

	switch (c.traits.kind)
	{
	case control_kind::button:
	{
		const auto& button = static_cast<const ui::button&>(c);
		t.kind = c.traits.push_button ? "button" : c.traits.radio_group >= 0 ? "radio" : "check";
		t.label = short_label(button.text());

		if (!c.traits.push_button)
		{
			t.checked = button.checked();
			_read_before = button.text();
		}
		break;
	}
	case control_kind::edit:
	{
		const auto& edit = static_cast<const ui::edit&>(c);
		t.kind = "edit";
		// Named by the label before it, or else by what the empty box says it is for.
		auto named = field_label(label, _read_before);
		if (named.empty()) named = edit.cue();
		t.label = short_label(named);
		t.value = edit.text();
		_read_before.clear();
		break;
	}
	case control_kind::date_time:
	{
		const auto& date = static_cast<const date_time_control&>(c);
		t.kind = "date";
		t.label = short_label(field_label(label, _read_before));
		t.value = date_text(date.value());
		_read_before.clear();
		break;
	}
	case control_kind::slider:
	{
		const auto& slider = static_cast<const slider_control&>(c);
		t.kind = "slider";
		t.label = short_label(field_label(label, _read_before));
		t.value = std::to_string(slider.value());
		_read_before.clear();
		break;
	}
	case control_kind::dropdown:
	{
		const auto& choice = static_cast<const dropdown_list&>(c);
		t.kind = "choice";
		t.label = short_label(field_label(label, _read_before));
		t.value = choice.text();
		_read_before.clear();
		break;
	}
	case control_kind::progress:
	{
		const auto& progress = static_cast<const progress_bar&>(c);
		t.kind = "progress";
		t.label = short_label(field_label(label, _read_before));
		const auto fraction = progress.value();
		t.value = fraction ? std::format("{:.0f}%", *fraction * 100.0) : "unknown"s;
		_read_before.clear();
		break;
	}
	default:
		t.kind = "control";
		t.label = !label.empty() ? short_label(label) : agent_detail::type_label(c);
		break;
	}

	add(region, std::move(t), nullptr, 0);
}

void ui::agent_walk::walk_element(const agent_region& region, element& e, const core::pointi offset, const bool enabled,
                                  const std::string& label)
{
	if (!e.is_visible()) return;

	const auto here_enabled = enabled && e.is_enabled();
	auto here_label = label;
	agent_element described;
	const auto known = _host.app().agent_describe(e, described);

	if (known)
	{
		if (!described.title.empty()) _read_before = described.title;
		if (!described.label.empty()) here_label = described.label;
	}

	if (e.kind == element_kind::control)
	{
		add_control(region, static_cast<ui::control&>(e), here_enabled, here_label);
		return;
	}

	if (e.kind != element_kind::content) return;

	if (known && described.parts)
	{
		const auto& parts = *described.parts;

		if (parts.empty())
		{
			agent_target t;
			t.kind = "area";
			t.label = agent_detail::type_label(e);
			t.enabled = here_enabled;
			t.bounds = e.bounds.offset(offset);
			add(region, std::move(t), &e, 0);
			return;
		}

		for (size_t i = 0; i < parts.size(); ++i)
		{
			agent_target t;
			t.kind = "part";
			t.bounds = parts[i].offset(offset);

			// A part that is a link in the text the element holds is that link.
			if (const auto hit = selectable_text_at(e, t.bounds.center(), offset))
			{
				if (const auto link = hit.text->link_at(t.bounds.center(), hit.offset); link >= 0)
					as_link(t, hit.text->links()[static_cast<size_t>(link)]);
			}

			if (t.label.empty()) t.label = part_label(e, t.bounds, offset, t.command);
			if (t.label.empty()) t.label = std::format("{} {}", agent_detail::type_label(e), i + 1);
			t.enabled = here_enabled;
			add(region, std::move(t), &e, static_cast<int>(i));
		}

		return;
	}

	// Text to read and select is read, and each link in it is a target.
	if (e.element_content() == content_kind::selectable_text)
	{
		const auto& text = static_cast<const selectable_text&>(e);
		const auto links = text.link_bounds();

		for (size_t i = 0; i < links.size(); ++i)
		{
			agent_target t;
			as_link(t, text.links()[i]);
			t.bounds = links[i].offset(offset);
			t.enabled = here_enabled;
			add(region, std::move(t), &e, static_cast<int>(i));
		}

		if (!text.text().empty()) _read_before = text.text();
		return;
	}

	auto holds = false;
	const auto children_offset = offset + e.children_offset();

	e.visit_children([&](element& child)
	{
		holds = true;
		walk_element(region, child, children_offset, here_enabled, here_label);
	});

	if (holds) return;

	const auto* const text = (e.element_content() == content_kind::text || e.element_content() == content_kind::link)
	                             ? static_cast<const text_element_base*>(&e)
	                             : nullptr;

	if (e.can_invoke())
	{
		agent_target t;
		t.bounds = e.bounds.offset(offset);
		t.label = part_label(e, t.bounds, offset, t.command);
		t.kind = text || (known && described.command) ? "link" : "part";
		if (t.label.empty()) t.label = agent_detail::type_label(e);
		if (t.command) update_command(*t.command);
		t.enabled = here_enabled && (!t.command || t.command->enable);
		if (t.command && !t.command->enable) t.why_disabled = t.command->disabled_reason;
		add(region, std::move(t), &e, 0);
	}

	if (text && !text->text().empty()) _read_before = text->text();
	else if (known && !described.text.empty() && described.title.empty()) _read_before = described.text;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The host's view of the window
///////////////////////////////////////////////////////////////////////////////////////////////////

bool ui::agent_host::modal_ui_open() const
{
	auto& window = _app.agent_window();
	if (&window != &no_frame() && !window.is_enabled()) return true;
	return is_menu_active() || !agent_detail::showing(*this, false).empty();
}

bool ui::agent_host::answerable_ui_open() const
{
	return is_menu_active() || agent_detail::dialog_awaits_answer(*this);
}

std::vector<std::string> ui::agent_host::busy() const
{
	auto result = _app.agent_busy();
	for (auto& work : agent_detail::work_shown(*this)) result.push_back(std::move(work));
	// Something the system asks while a call into it waits, which ui_state shows and dialog_respond answers.
	if (platform::system_prompt_shown()) result.emplace_back("waiting on a dialog the system shows");
	return result;
}

std::string ui::agent_host::dialogs_json() const
{
	core::json::writer json;
	json.array();
	for (const auto& d : agent_detail::dialogs_and_prompts(*this)) write_dialog(json, d);
	json.end_array();
	return json.str();
}

std::string ui::agent_host::dialogs_text() const
{
	return agent_detail::dialogs_text(agent_detail::dialogs_and_prompts(*this));
}

std::string ui::agent_host::menu_json() const
{
	const auto* const session = agent_detail::open_menu();
	if (!session) return "null";

	core::json::writer json;
	json.object().key("levels").array();

	for (const auto& level : session->levels())
	{
		json.object().integer("opened_from", level.opened_from).key("rows").array();

		const auto write_row = [this, &json](const menu_item_row& row)
		{
			json.object().text("text", row.text);
			if (!row.keys.empty()) json.text("keys", row.keys);
			json.boolean("enabled", row.enabled);
			if (row.checked) json.boolean("checked", true);
			if (row.submenu) json.boolean("submenu", true);
			if (const auto c = find_command(row.command)) json.text("command", c->name);
			json.end_object();
		};

		for (const auto& row : level.rows)
		{
			std::visit(core::overloaded{
						   [&](const menu_item_row& item) { write_row(item); },
						   [&](const menu_separator_row&) { json.object().boolean("separator", true).end_object(); },
						   [&](const menu_content_row&) { json.object().boolean("content", true).end_object(); },
						   [&](const menu_buttons_row& buttons)
			{
				json.object().key("buttons").array();
				for (const auto& cell : buttons.cells) write_row(cell);
				json.end_array().end_object();
			},
					   },
			           row);
		}

		json.end_array().end_object();
	}

	json.end_array().end_object();
	return json.str();
}

std::string ui::agent_host::menu_text() const
{
	const auto* const session = agent_detail::open_menu();
	if (!session) return {};

	const auto levels = session->levels();
	std::string text = "\nMenu (menu_respond chooses from it):";

	for (size_t l = 0; l < levels.size(); ++l)
	{
		const auto& level = levels[l];
		if (l > 0 && level.opened_from >= 0 && static_cast<size_t>(level.opened_from) < levels[l - 1].rows.size())
			text += std::format("\n  {} >", menu_row_text(levels[l - 1].rows[level.opened_from]));

		const auto indent = std::string(2 * (l + 1), ' ');
		const auto describe = [](const menu_item_row& r)
		{
			return std::format("{}{}{}{}{}", r.checked ? "[x] " : "", r.text,
			                   r.keys.empty() ? ""s : std::format(" ({})", r.keys), r.submenu ? " >" : "",
			                   r.enabled ? "" : " (disabled)");
		};

		for (const auto& row : level.rows)
		{
			std::visit(core::overloaded{
						   [&](const menu_item_row& item) { text += "\n" + indent + describe(item); },
						   [&](const menu_separator_row&) { text += "\n" + indent + "---"; },
						   [](const menu_content_row&) {},
						   [&](const menu_buttons_row& buttons)
			{
				std::vector<std::string> cells;
				cells.reserve(buttons.cells.size());
				for (const auto& cell : buttons.cells) cells.push_back("[" + describe(cell) + "]");
				text += "\n" + indent + join(cells, " ");
			},
					   },
			           row);
		}
	}

	return text;
}

std::string ui::agent_host::view_json(const size_t listed) const
{
	core::json::writer json;
	json.object();
	_app.agent_view(json, listed);
	json.end_object();
	return json.str();
}

std::string ui::agent_host::view_text(const size_t listed) const
{
	core::json::writer unused;
	unused.object();
	auto text = _app.agent_view(unused, listed);
	unused.end_object();
	return text;
}

ui::agent_form ui::agent_host::read_form(std::span<element* const> roots) const
{
	agent_form form;
	std::string read_before;
	for (auto* const root : roots)
		if (root) collect(*this, *root, {}, true, form, read_before);
	return form;
}

std::vector<ui::agent_command> ui::agent_host::commands() const
{
	// Each is brought up to date as an agent reads it, as a menu brings a row up to date as it shows it; what the
	// menus do not show is neither listed nor run.
	auto result = _app.agent_commands();
	for (const auto& c : result)
		if (c.command) update_command(*c.command);
	std::erase_if(result, [](const agent_command& c) { return !c.command || !c.command->visible || c.in_hidden_menu; });
	return result;
}

std::optional<ui::agent_command> ui::agent_host::find_command(const std::string_view name) const
{
	for (auto& c : commands())
		if (core::icmp(c.name, name) == 0) return std::move(c);
	return std::nullopt;
}

std::optional<ui::agent_command> ui::agent_host::find_command(const command_ptr& command) const
{
	if (!command) return std::nullopt;
	for (auto& c : commands())
		if (c.command == command) return std::move(c);
	return std::nullopt;
}

std::string ui::agent_host::command_refusal(const agent_command& c) const
{
	if (c.need == agent_tier::refused) return std::format("{} is not run: it {}", c.name, c.why);
	if (_options.allow.allows(c.need)) return {};
	return std::format("{} {}, which needs -mcp-allow:{}", c.name, c.why, agent_tier_name(c.need));
}

std::string ui::agent_host::command_refusal(const command_ptr& command) const
{
	const auto c = find_command(command);
	return c ? command_refusal(*c) : std::string{};
}

std::string ui::agent_host::target_refusal(const agent_target& t) const
{
	if (auto why = command_refusal(t.command); !why.empty()) return why;
	if (_options.allow.allows(t.need)) return {};
	return std::format("{} {}, which needs -mcp-allow:{}", t.id, t.why_needs, agent_tier_name(t.need));
}

bool ui::agent_host::refused_while_modal(const core::mcp::call_ptr& call) const
{
	if (!modal_ui_open()) return false;

	// Input waits behind work a dialog shows under way as it does behind a question, but there is nothing to answer.
	const auto work = agent_detail::work_shown(*this);
	call->finish(core::mcp::tool_result::error(
		!work.empty() && !answerable_ui_open()
			? std::format("{} is busy - {} - and input waits behind it: wait_until_idle, then try again",
	                      _server->info().name, join(work, ", "))
			: "A dialog or menu is open, and input waits behind it: ui_state shows it, dialog_respond answers a "
			  "dialog and menu_respond a menu"s));
	return true;
}

std::vector<ui::agent_target> ui::agent_host::targets() const
{
	std::vector<agent_target> out;
	if (!has_window()) return out;

	agent_walk walk(*this, out);
	_app.agent_targets(walk);

	if (const auto d = agent_detail::front_dialog(*this))
	{
		auto* const frame = find_frame(d->frame);
		if (auto* const h = frame ? frame->listener() : nullptr) walk.host({.scope = "dialog", .frame = d->frame}, *h);
	}

	add_menu_targets(out);

	std::map<std::string, int, std::less<>> counts;

	for (auto& t : out)
	{
		auto base = std::format("{}/{}/{}", t.scope, t.kind, t.label.empty() ? "unlabelled"s : t.label);
		const auto n = ++counts[base];
		t.id = n == 1 ? std::move(base) : std::format("{}#{}", base, n);
	}

	auto& record = _state->usage;
	record.ids.clear();

	for (const auto& t : out)
	{
		record.listed[t.id] = {t.scope, t.kind};
		if (t.control.id == 0) continue;
		const auto* const toolbar_command = t.control.find<ui::toolbar>() ? t.command.get() : nullptr;
		record.ids[{t.control.id, toolbar_command}] = t.id;
	}

	return out;
}

bool ui::agent_host::open_command_menu(const command_ptr& command)
{
	if (!command || !command->menu) return false;

	// As a press on the command's button opens it, where the window shows one.
	for (const auto& target : targets())
	{
		if (target.command != command || (target.kind != "button" && target.kind != "menu") || !target.enabled)
			continue;

		const auto left = platform::pointer_button::left;
		const auto at = target.bounds.center();
		agent_detail::send_pointer(target.frame, platform::pointer_action::move, left, at);
		if (agent_detail::send_click(target.frame, at, left, {})) return true;
	}

	_app.agent_open_menu(command);
	return true;
}
