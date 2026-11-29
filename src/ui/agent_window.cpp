// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The agent tools over the window (ui/agent.h): what it shows (ui_state), the dialogs showing and their
// answers (dialog_respond), the open menu (menu_respond), everything that can be worked and the input that works it
// (ui_controls, ui_act), what has been exercised (coverage), the commands (command_list, command_run) and pictures of
// it (screenshot) - each from what the window shows, through the platform's own input path, so it reaches what a
// user's input would.

#include "libdesktop/ui.h"
#include "libdesktop/ui/dialogs.h"
#include "libdesktop/ui/menu_bar.h"
#include "agent_internal.h"

#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#endif

using namespace std::literals;
using ui::agent_detail::join;
using ui::agent_detail::plain_label;
using ui::agent_detail::short_label;
using ui::agent_detail::wait_property;

namespace
{
	// A selection, a command's effect and a layout reach what the window reports on its next frame: what a tool reads
	// back once nothing is waiting for one.
	constexpr double caught_up_quiet_s = 0.05;
	constexpr double caught_up_timeout_s = 5.0;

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

	void collect(const ui::agent_host& host, const ui::element_ptr& e, const std::string& label, const bool enabled,
	             ui::agent_form& form, std::string& read_before)
	{
		if (!e || !e->is_visible()) return;

		const auto here_enabled = enabled && e->is_enabled();
		auto here_label = label;
		ui::agent_element described;

		if (host.app().agent_describe(e, described))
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
		else if (const auto* const text = dynamic_cast<const ui::text_element_base*>(e.get()))
		{
			if (!text->text().empty())
			{
				form.texts.push_back(text->text());
				read_before = text->text();
			}
		}
		else if (const auto button = std::dynamic_pointer_cast<ui::button>(e))
		{
			const auto usable = here_enabled && button->enabled;
			auto says = plain_label(button->text());

			if (button->traits.push_button)
			{
				form.buttons.push_back({button, std::move(says), button->traits.default_button, usable});
			}
			else
			{
				read_before = says;
				form.checks.push_back(
					{button, std::move(says), button->checked(), button->traits.radio_group >= 0, usable});
			}
		}
		else if (const auto edit = std::dynamic_pointer_cast<ui::edit>(e))
		{
			form.fields.push_back({edit, nullptr, nullptr, field_label(here_label, read_before), edit->text(),
			                       here_enabled && edit->enabled});
			read_before.clear();
		}
		else if (const auto date = std::dynamic_pointer_cast<ui::date_time_control>(e))
		{
			form.fields.push_back({nullptr, date, nullptr, field_label(here_label, read_before),
			                       date_text(date->value()), here_enabled && date->enabled});
			read_before.clear();
		}
		else if (const auto choice = std::dynamic_pointer_cast<ui::dropdown_list>(e))
		{
			form.fields.push_back({nullptr, nullptr, choice, field_label(here_label, read_before), choice->text(),
			                       here_enabled && choice->enabled});
			read_before.clear();
		}

		e->visit_children([&](const ui::element_ptr& child)
		{ collect(host, child, here_label, here_enabled, form, read_before); });
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Dialogs
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// A dialog listed for the agent: the application's, libdesktop's drawn one, or a prompt the system shows, which is
	// answered through the platform by its buttons alone.
	struct listed_dialog
	{
		ui::agent_dialog dialog;
		ui::agent_form form;
		uintptr_t system_prompt = 0;
	};

	// The dialogs showing, oldest first: the application's own, then libdesktop's drawn ones, which open over them.
	std::vector<ui::agent_dialog> showing(const ui::agent_host& host, const bool visible_only = true)
	{
		std::vector<ui::agent_dialog> result;

		for (auto& d : host.app().agent_dialogs())
		{
			if (!d.frame || (visible_only && !d.frame->is_visible())) continue;
			result.push_back(std::move(d));
		}

		for (const auto& d : ui::shown_dialogs()) result.push_back({d.frame, d.host, d.title, d.message, false, {}});
		return result;
	}

	std::optional<ui::agent_dialog> front_dialog(const ui::agent_host& host)
	{
		auto dialogs = showing(host);
		if (dialogs.empty()) return std::nullopt;
		return std::move(dialogs.back());
	}

	ui::agent_form dialog_form(const ui::agent_host& host, const ui::agent_dialog& d)
	{
		std::vector<ui::element_ptr> roots;
		if (const auto h = d.host.lock())
			h->visit_elements([&roots](const ui::element_ptr& e, core::pointi) { roots.push_back(e); });
		auto form = host.read_form(roots);

		if (!d.title.empty() && (form.titles.empty() || form.titles.front() != d.title))
			form.titles.insert(form.titles.begin(), d.title);
		if (!d.message.empty() && std::ranges::find(form.texts, d.message) == form.texts.end())
			form.texts.insert(form.texts.begin(), d.message);
		return form;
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
			for (auto& b : prompt.buttons) listed.form.buttons.push_back({nullptr, std::move(b), false, true});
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

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Menus
	///////////////////////////////////////////////////////////////////////////////////////////////////

	const ui::menu_session* open_menu()
	{
		const auto* const session = ui::open_menu_session();
		return session && !session->done() ? session : nullptr;
	}

	// The open menu's rows: an item, or each button of a row of them, named by its path from the first level down.
	void add_menu_targets(std::vector<ui::agent_target>& out)
	{
		const auto* const session = open_menu();
		if (!session) return;

		const auto levels = session->levels();
		std::vector<std::vector<std::string>> prefixes(levels.size());

		for (size_t l = 0; l < levels.size(); ++l)
		{
			const auto& level = levels[l];

			if (l > 0 && level.opened_from >= 0 && static_cast<size_t>(level.opened_from) < levels[l - 1].rows.size())
			{
				prefixes[l] = prefixes[l - 1];
				prefixes[l].push_back(levels[l - 1].rows[level.opened_from].text);
			}

			const auto add = [&](const ui::menu_row_state& row, const std::string_view kind)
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
				if (row.type == ui::menu_row_state::kind::item) add(row, "item");
				else if (row.type == ui::menu_row_state::kind::buttons)
				{
					for (const auto& cell : row.cells) add(cell, "button");
				}
			}
		}
	}

	// The first thing what an element shows says.
	std::string first_text(const ui::agent_host& host, const ui::element_ptr& e)
	{
		if (!e) return {};
		if (const auto* const text = dynamic_cast<const ui::text_element_base*>(e.get()); text && !text->text().empty())
			return text->text();

		if (ui::agent_element described; host.app().agent_describe(e, described))
		{
			if (!described.title.empty()) return described.title;
			if (!described.text.empty()) return described.text;
		}

		std::string found;
		e->visit_children([&](const ui::element_ptr& child)
		{
			if (found.empty()) found = first_text(host, child);
		});
		return found;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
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
		if (f.date) json.text("kind", "date");

		if (f.choice)
		{
			json.text("kind", "choice").key("choices").array();
			for (const auto& item : f.choice->items()) json.text(item);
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
		text += std::format("\n  {}field {}: '{}'{}",
		                    f.date     ? "date "s
		                    : f.choice ? "choice "s
		                               : ""s,
		                    f.label.empty() ? "(unlabelled)"s : f.label, f.text, f.enabled ? "" : " (disabled)");
		if (f.choice) text += std::format(" of {}", join(f.choice->items(), ", "));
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
		else if (found->date && !parse_date(value))
		{
			problems.push_back(
				std::format("'{}' holds a date, given as yyyy-mm-dd or yyyy-mm-dd hh:mm:ss, not '{}'", label, value));
		}
		else if (found->choice && std::ranges::none_of(found->choice->items(), [&value](const std::string& item)
		{ return core::icmp(item, value) == 0; }))
		{
			problems.push_back(
				std::format("'{}' is one of {}, not '{}'", label, join(found->choice->items(), ", "), value));
		}
		else
		{
			fills.emplace_back(&*found, std::move(value));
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
		else ticks.emplace_back(&*found, wanted);
	}
}

bool ui::agent_form_answer::changes_checks() const
{
	return std::ranges::any_of(ticks, [](const auto& tick) { return tick.first->checked != tick.second; });
}

void ui::agent_form_answer::tick() const
{
	for (const auto& [check, value] : ticks)
	{
		if (check->checked != value) check->control->click();
	}
}

void ui::agent_form_answer::fill() const
{
	for (const auto& [field, value] : fills)
	{
		if (field->date)
		{
			if (const auto date = parse_date(value)) field->date->value(*date);
			continue;
		}

		if (field->choice)
		{
			// As the keys choose it, which its owner hears of.
			const auto& items = field->choice->items();
			const auto index = std::ranges::find_if(items, [&value](const std::string& item) {
				return core::icmp(item, value) == 0;
			}) - items.begin();
			field->choice->focus();
			field->choice->on_key(platform::keys::HOME, {});
			for (auto i = 0; i < index; ++i) field->choice->on_key(platform::keys::DOWN, {});
			continue;
		}

		field->edit->focus();
		field->edit->select_all();
		field->edit->on_key(platform::keys::DEL, {});
		field->edit->on_text(value);
	}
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

void ui::agent_walk::add(const agent_region& region, agent_target t, const element_ptr& element, const int part)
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
			focus(element, part, bounds);
		};
	}

	_out.push_back(std::move(t));
}

void ui::agent_walk::control(const agent_region& region, const control_ptr& c, const std::string_view label)
{
	add_control(region, c, true, std::string(label));
}

void ui::agent_walk::host(const agent_region& region, frame_host& h)
{
	h.visit_elements([this, &region](const element_ptr& e, const core::pointi offset)
	{ walk_element(region, e, offset, true, {}); });
}

void ui::agent_walk::elements(const agent_region& region, const element_ptr& root, const core::pointi offset)
{
	walk_element(region, root, offset, true, {});
}

std::string ui::agent_walk::part_label(const element_ptr& e, const core::recti bounds, const core::pointi offset,
                                       command_ptr& command) const
{
	if (agent_element described; _host.app().agent_describe(e, described) && described.command)
	{
		command = described.command;
		return short_label(!command->toolbar_text.empty() ? command->toolbar_text : command->text);
	}

	if (const auto* const text = dynamic_cast<const text_element_base*>(e.get()))
	{
		if (auto label = short_label(text->text()); !label.empty()) return label;
	}

	hover_bubble hover;
	hover.clear();
	e->tooltip(hover, bounds.center(), offset);

	if (hover.command)
	{
		command = hover.command;
		return short_label(command->text);
	}

	return short_label(first_text(_host, hover.elements));
}

void ui::agent_walk::add_control(const agent_region& region, const control_ptr& c, const bool enabled,
                                 const std::string& label)
{
	if (!c || !c->is_visible()) return;

	agent_target t;
	t.control = c;
	t.bounds = c->frame_bounds();
	t.enabled = enabled && c->enabled;

	if (const auto toolbar = std::dynamic_pointer_cast<ui::toolbar>(c))
	{
		for (const auto& b : toolbar->buttons())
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

	if (const auto titles = menu_bar_titles(*c); !titles.empty())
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

	if (const auto strip = std::dynamic_pointer_cast<tab_strip>(c))
	{
		const auto& titles = strip->titles();

		for (size_t i = 0; i < titles.size(); ++i)
		{
			agent_target tab = t;
			tab.kind = "tab";
			tab.label = short_label(titles[i]);
			tab.bounds = strip->tab_bounds(static_cast<int>(i));
			tab.checked = static_cast<int>(i) == strip->selected();
			add(region, std::move(tab), nullptr, 0);
		}

		return;
	}

	if (const auto button = std::dynamic_pointer_cast<ui::button>(c))
	{
		t.kind = c->traits.push_button ? "button" : c->traits.radio_group >= 0 ? "radio" : "check";
		t.label = short_label(button->text());

		if (!c->traits.push_button)
		{
			t.checked = button->checked();
			_read_before = button->text();
		}
	}
	else if (const auto edit = std::dynamic_pointer_cast<ui::edit>(c))
	{
		t.kind = "edit";
		// Named by the label before it, or else by what the empty box says it is for.
		auto named = field_label(label, _read_before);
		if (named.empty()) named = edit->cue();
		t.label = short_label(named);
		t.value = edit->text();
		_read_before.clear();
	}
	else if (const auto date = std::dynamic_pointer_cast<date_time_control>(c))
	{
		t.kind = "date";
		t.label = short_label(field_label(label, _read_before));
		t.value = date_text(date->value());
		_read_before.clear();
	}
	else if (const auto slider = std::dynamic_pointer_cast<slider_control>(c))
	{
		t.kind = "slider";
		t.label = short_label(field_label(label, _read_before));
		t.value = std::to_string(slider->value());
		_read_before.clear();
	}
	else if (const auto choice = std::dynamic_pointer_cast<dropdown_list>(c))
	{
		t.kind = "choice";
		t.label = short_label(field_label(label, _read_before));
		t.value = choice->text();
		_read_before.clear();
	}
	else if (const auto progress = std::dynamic_pointer_cast<progress_bar>(c))
	{
		t.kind = "progress";
		t.label = short_label(field_label(label, _read_before));
		const auto fraction = progress->value();
		t.value = fraction ? std::format("{:.0f}%", *fraction * 100.0) : "unknown"s;
		_read_before.clear();
	}
	else
	{
		t.kind = "control";
		t.label = !label.empty() ? short_label(label) : agent_detail::type_label(*c);
	}

	add(region, std::move(t), nullptr, 0);
}

void ui::agent_walk::walk_element(const agent_region& region, const element_ptr& e, const core::pointi offset,
                                  const bool enabled, const std::string& label)
{
	if (!e || !e->is_visible()) return;

	const auto here_enabled = enabled && e->is_enabled();
	auto here_label = label;
	agent_element described;
	const auto known = _host.app().agent_describe(e, described);

	if (known)
	{
		if (!described.title.empty()) _read_before = described.title;
		if (!described.label.empty()) here_label = described.label;
	}

	if (e->kind == element_kind::control)
	{
		add_control(region, std::static_pointer_cast<ui::control>(e), here_enabled, here_label);
		return;
	}

	if (e->kind != element_kind::content) return;

	if (known && described.parts)
	{
		const auto& parts = *described.parts;

		if (parts.empty())
		{
			agent_target t;
			t.kind = "area";
			t.label = agent_detail::type_label(*e);
			t.enabled = here_enabled;
			t.bounds = e->bounds.offset(offset);
			add(region, std::move(t), e, 0);
			return;
		}

		for (size_t i = 0; i < parts.size(); ++i)
		{
			agent_target t;
			t.kind = "part";
			t.bounds = parts[i].offset(offset);
			t.label = part_label(e, t.bounds, offset, t.command);
			if (t.label.empty()) t.label = std::format("{} {}", agent_detail::type_label(*e), i + 1);
			t.enabled = here_enabled;
			add(region, std::move(t), e, static_cast<int>(i));
		}

		return;
	}

	auto holds = false;
	const auto children_offset = offset + e->children_offset();

	e->visit_children([&](const element_ptr& child)
	{
		holds = true;
		walk_element(region, child, children_offset, here_enabled, here_label);
	});

	if (holds) return;

	const auto* const text = dynamic_cast<const text_element_base*>(e.get());

	if (e->can_invoke())
	{
		agent_target t;
		t.bounds = e->bounds.offset(offset);
		t.label = part_label(e, t.bounds, offset, t.command);
		t.kind = text || (known && described.command) ? "link" : "part";
		if (t.label.empty()) t.label = agent_detail::type_label(*e);
		if (t.command) update_command(*t.command);
		t.enabled = here_enabled && (!t.command || t.command->enable);
		if (t.command && !t.command->enable) t.why_disabled = t.command->disabled_reason;
		add(region, std::move(t), e, 0);
	}

	if (text && !text->text().empty()) _read_before = text->text();
	else if (known && !described.text.empty() && described.title.empty()) _read_before = described.text;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The host's view of the window
///////////////////////////////////////////////////////////////////////////////////////////////////

bool ui::agent_host::modal_ui_open() const
{
	const auto window = _app.agent_window();
	if (window && window != no_frame() && !window->is_enabled()) return true;
	return is_menu_active() || !showing(*this, false).empty();
}

bool ui::agent_host::answerable_ui_open() const
{
	return is_menu_active() || dialog_awaits_answer(*this);
}

std::vector<std::string> ui::agent_host::busy() const
{
	auto result = _app.agent_busy();
	for (auto& work : work_shown(*this)) result.push_back(std::move(work));
	// Something the system asks while a call into it waits, which ui_state shows and dialog_respond answers.
	if (platform::system_prompt_shown()) result.emplace_back("waiting on a dialog the system shows");
	return result;
}

std::string ui::agent_host::dialogs_json() const
{
	core::json::writer json;
	json.array();
	for (const auto& d : dialogs_and_prompts(*this)) write_dialog(json, d);
	json.end_array();
	return json.str();
}

std::string ui::agent_host::dialogs_text() const
{
	return ::dialogs_text(dialogs_and_prompts(*this));
}

std::string ui::agent_host::menu_json() const
{
	const auto* const session = open_menu();
	if (!session) return "null";

	core::json::writer json;
	json.object().key("levels").array();

	for (const auto& level : session->levels())
	{
		json.object().integer("opened_from", level.opened_from).key("rows").array();

		const auto write_row = [this, &json](const menu_row_state& row)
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
			switch (row.type)
			{
			case menu_row_state::kind::item: write_row(row); break;
			case menu_row_state::kind::separator: json.object().boolean("separator", true).end_object(); break;
			case menu_row_state::kind::content: json.object().boolean("content", true).end_object(); break;
			case menu_row_state::kind::buttons:
				json.object().key("buttons").array();
				for (const auto& cell : row.cells) write_row(cell);
				json.end_array().end_object();
				break;
			}
		}

		json.end_array().end_object();
	}

	json.end_array().end_object();
	return json.str();
}

std::string ui::agent_host::menu_text() const
{
	const auto* const session = open_menu();
	if (!session) return {};

	const auto levels = session->levels();
	std::string text = "\nMenu (menu_respond chooses from it):";

	for (size_t l = 0; l < levels.size(); ++l)
	{
		const auto& level = levels[l];
		if (l > 0 && level.opened_from >= 0 && static_cast<size_t>(level.opened_from) < levels[l - 1].rows.size())
			text += std::format("\n  {} >", levels[l - 1].rows[level.opened_from].text);

		const auto indent = std::string(2 * (l + 1), ' ');
		const auto describe = [](const menu_row_state& r)
		{
			return std::format("{}{}{}{}{}", r.checked ? "[x] " : "", r.text,
			                   r.keys.empty() ? ""s : std::format(" ({})", r.keys), r.submenu ? " >" : "",
			                   r.enabled ? "" : " (disabled)");
		};

		for (const auto& row : level.rows)
		{
			switch (row.type)
			{
			case menu_row_state::kind::item: text += "\n" + indent + describe(row); break;
			case menu_row_state::kind::separator: text += "\n" + indent + "---"; break;
			case menu_row_state::kind::content: break;
			case menu_row_state::kind::buttons:
			{
				std::vector<std::string> cells;
				cells.reserve(row.cells.size());
				for (const auto& cell : row.cells) cells.push_back("[" + describe(cell) + "]");
				text += "\n" + indent + join(cells, " ");
			}
			break;
			}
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

ui::agent_form ui::agent_host::read_form(const std::vector<element_ptr>& roots) const
{
	agent_form form;
	std::string read_before;
	for (const auto& root : roots) collect(*this, root, {}, true, form, read_before);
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

bool ui::agent_host::refused_while_modal(const core::mcp::call_ptr& call) const
{
	if (!modal_ui_open()) return false;

	// Input waits behind work a dialog shows under way as it does behind a question, but there is nothing to answer.
	const auto work = work_shown(*this);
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

	if (const auto d = front_dialog(*this))
	{
		if (const auto h = d->host.lock()) walk.host({.scope = "dialog", .frame = d->frame}, *h);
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
		const auto* const toolbar_command = std::dynamic_pointer_cast<ui::toolbar>(t.control) ? t.command.get()
		                                                                                      : nullptr;
		if (t.control) record.ids[{t.control.get(), toolbar_command}] = t.id;
	}

	return out;
}

namespace
{
	bool send_click(const ui::frame_ptr& frame, const core::pointi at, const platform::pointer_button button,
	                const platform::key_state keys)
	{
		return ui::send_pointer(frame, platform::pointer_action::down, button, at, keys) &&
		       ui::send_pointer(frame, platform::pointer_action::up, button, at, keys);
	}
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
		send_pointer(target.frame, platform::pointer_action::move, left, at);
		if (send_click(target.frame, at, left, {})) return true;
	}

	_app.agent_open_menu(command);
	return true;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The tools
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	const ui::agent_target* find_target(const std::vector<ui::agent_target>& targets, const std::string_view id)
	{
		const auto found = std::ranges::find_if(targets, [id](const ui::agent_target& t) { return t.id == id; });
		return found == targets.end() ? nullptr : &*found;
	}

	// The application's commands by what each runs, looked up once a call rather than once a target.
	using command_index = std::unordered_map<const ui::command*, ui::agent_command>;

	command_index index_commands(const ui::agent_host& host)
	{
		command_index index;
		for (auto& c : host.commands())
			if (c.command) index.emplace(c.command.get(), std::move(c));
		return index;
	}

	const ui::agent_command* indexed(const command_index& index, const ui::command_ptr& command)
	{
		const auto found = command ? index.find(command.get()) : index.end();
		return found == index.end() ? nullptr : &found->second;
	}

	// The ids most like one not found, for the error that says so.
	std::vector<std::string> similar_ids(const std::vector<ui::agent_target>& targets, const std::string_view id)
	{
		constexpr size_t most = 8;
		const auto slash = id.rfind('/');
		const auto last = id.substr(slash == std::string_view::npos ? 0 : slash + 1);
		std::vector<std::string> result;

		for (const auto& t : targets)
		{
			if (result.size() >= most) break;
			if (core::ifind(t.id, last) != std::string_view::npos) result.push_back(t.id);
		}

		return result;
	}

	void write_target(core::json::writer& json, const command_index& index, const ui::agent_target& t,
	                  const std::map<std::string, int, std::less<>>& used, const core::pointi offset)
	{
		json.object().text("id", t.id).text("scope", t.scope).text("kind", t.kind).text("label", t.label);
		json.boolean("enabled", t.enabled);
		if (!t.why_disabled.empty()) json.text("why_disabled", t.why_disabled);
		if (t.checked) json.boolean("checked", *t.checked);
		if (t.value) json.text("value", *t.value);

		if (const auto* const c = indexed(index, t.command))
		{
			json.text("command", c->name);
			if (const auto need = ui::agent_tier_name(c->need); !need.empty()) json.text("needs", need);
		}

		if (t.submenu) json.boolean("submenu", true);

		if (!t.path.empty())
		{
			json.key("path").array();
			for (const auto& row : t.path) json.text(row);
			json.end_array();
		}

		if (!t.visible.is_empty() && !t.visible.contains(t.bounds.center())) json.boolean("scrolled_away", true);
		const auto bounds = t.bounds.offset(offset);
		json.key("bounds").array().integer(bounds.left).integer(bounds.top).integer(bounds.width());
		json.integer(bounds.height()).end_array();
		if (const auto found = used.find(t.id); found != used.end()) json.integer("used", found->second);
		json.end_object();
	}

	std::string target_text(const command_index& index, const ui::agent_target& t)
	{
		auto text = t.id;
		if (t.checked) text += *t.checked ? " [x]" : " [ ]";
		if (t.value) text += std::format(" = '{}'", short_label(*t.value));
		if (t.submenu) text += " >";
		if (const auto* const c = indexed(index, t.command);
		    c && t.kind != "button" && t.kind != "item" && t.kind != "menu")
			text += std::format(" ({})", c->name);
		if (!t.enabled)
			text += t.why_disabled.empty() ? " (disabled)"s : std::format(" (disabled: {})", t.why_disabled);
		return text;
	}

	// What is in front of the window: the dialog that waits on an answer, and the open menu with how deep it is open.
	struct modal_state
	{
		const void* dialog = nullptr;
		const void* menu = nullptr;
		size_t levels = 0;

		bool operator==(const modal_state&) const = default;
	};

	modal_state modal_now(const ui::agent_host& host)
	{
		modal_state s;
		if (const auto d = front_dialog(host); d && !d->shows_work) s.dialog = d->frame.get();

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

	struct act_request
	{
		std::string tool;
		std::string id;
		std::string action = "press";
		std::string text;
		char32_t key = 0;
		platform::key_state keys;
		core::pointi drag;
		int notches = 0;
		// menu_respond's: the rows to press, from the first level down, or none with cancel.
		std::vector<std::string> path;
		bool cancel = false;
	};

	core::mcp::tool_result act_answer(const ui::agent_host& host, const act_request& r, const bool opened,
	                                  const std::string& failed)
	{
		const auto what = r.tool == "menu_respond"
		                      ? (r.cancel ? "Cancelled the menu"s : std::format("Chose {}", join(r.path, " > ")))
		                      : std::format("{} {}", r.action, r.id);
		core::json::writer json;
		json.object().text("tool", r.tool).text("id", r.id).text("action", r.cancel ? "cancel"sv : r.action);
		json.boolean("opened", opened);
		if (!failed.empty()) json.text("failed", failed);
		json.key("window").raw(host.view_json(10));
		json.key("dialogs").raw(host.dialogs_json());
		json.key("menu").raw(host.menu_json());
		json.end_object();

		const auto view = host.view_text(0);
		auto text = !failed.empty() ? std::format("{}: {}. {}", what, failed, view)
		            : opened        ? std::format("{}: a dialog or menu opened, which waits on an answer.", what)
		                            : std::format("{}. {}", what, view);
		text += host.dialogs_text();
		text += host.menu_text();
		return core::mcp::structured_result(std::move(text), json.str(), !failed.empty());
	}

	// Presses the open menu's rows along a path: each submenu on the way opened as a press opens it, then the last row
	// chosen. A row named alone is looked for in the deepest level open first. Why not, where it cannot be.
	std::string press_menu_path(ui::agent_host& host, const std::vector<std::string>& path,
	                            std::map<std::string, int, std::less<>>& used)
	{
		const auto left = platform::pointer_button::left;

		for (size_t i = 0; i < path.size(); ++i)
		{
			const auto targets = host.targets();
			const ui::agent_target* found = nullptr;

			for (auto t = targets.rbegin(); t != targets.rend() && !found; ++t)
			{
				if (t->scope != "menu" || t->path.empty() || core::icmp(t->path.back(), path[i]) != 0) continue;

				// A path from the first level is matched row by row; a row named alone, at any depth.
				const auto matches = path.size() == 1 ||
				                     (t->path.size() == i + 1 &&
				                      std::ranges::equal(t->path, std::span(path).first(i + 1),
				                                         [](const std::string& a, const std::string& b)
				{ return core::icmp(a, b) == 0; }));
				if (matches) found = &*t;
			}

			if (!found)
			{
				return std::format("the menu shows no '{}'",
				                   join(std::vector(path.begin(), path.begin() + static_cast<ptrdiff_t>(i) + 1),
				                        " > "));
			}

			if (!found->enabled)
			{
				return std::format("'{}' is disabled{}", found->label,
				                   found->why_disabled.empty() ? "" : ": " + found->why_disabled);
			}

			const auto last = i + 1 == path.size();

			if (last)
			{
				if (found->submenu) return std::format("'{}' opens a submenu: name a row of it", found->label);

				// What is chosen runs as its command would from command_run, and needs what that needs; a row with no
				// command of the window's own - one made for what the menu is on - can change anything.
				const auto c = host.find_command(found->command);
				const auto why = c                            ? host.command_refusal(*c)
				                 : host.options().allow.write ? std::string{}
				                                              : std::format("'{}' acts on what the menu is on, which "
				                                                            "needs -mcp-allow:write",
				                                                            found->label);
				if (!why.empty()) return why;
				++used[found->id];
			}
			else if (!found->submenu)
			{
				return std::format("'{}' opens no submenu", found->label);
			}

			const auto at = found->bounds.center();
			ui::send_pointer(found->frame, platform::pointer_action::move, left, at);
			if (!send_click(found->frame, at, left, {})) return "the menu took no input";
		}

		return {};
	}

	// A chord as a keyboard sends it: each modifier it names pressed as a key of its own before the key and let go
	// after it, for what reads the keys themselves - an emulator's keyboard.
	void send_chord(const ui::frame_ptr& frame, const char32_t key, const platform::key_state keys)
	{
		using namespace platform::keys;
		platform::key_state down;
		const auto set = [&down](const char32_t modifier, const bool held)
		{
			if (modifier == CONTROL) down.control = held;
			else if (modifier == SHIFT) down.shift = held;
			else down.alt = held;
		};
		std::vector<char32_t> pressed;
		for (const auto& [named, modifier] :
		     {std::pair{keys.control, CONTROL}, std::pair{keys.shift, SHIFT}, std::pair{keys.alt, ALT}})
		{
			if (!named || key == modifier) continue;
			set(modifier, true);
			ui::send_key_down(frame, modifier, down);
			pressed.push_back(modifier);
		}
		ui::send_key(frame, key, keys);
		for (auto i = pressed.rbegin(); i != pressed.rend(); ++i)
		{
			set(*i, false);
			ui::send_key_up(frame, *i, down);
		}
	}

	// Gives the target the input the action is, as the platform gives its window real input: the pointer moved to it
	// first, as a hand moves it. Why not, where it took none.
	std::string perform(ui::agent_host& host, const act_request& r, std::map<std::string, int, std::less<>>& used)
	{
		using namespace ui;

		if (r.cancel)
		{
			if (auto* const session = open_menu_session()) session->cancel();
			return {};
		}

		if (!r.path.empty()) return press_menu_path(host, r.path, used);

		auto targets = host.targets();
		const auto* found = find_target(targets, r.id);
		if (!found) return "it is no longer shown";

		// One its frame has scrolled out of sight is scrolled into view first, as a user scrolls to it. The frame is laid
		// out then, as it is before any input a user could give next, so the controls in it have moved with the scroll.
		if (found->reveal && !found->visible.is_empty() && !found->visible.contains(found->bounds.center()))
		{
			found->reveal(found->bounds);
			if (found->frame) found->frame->layout();
			targets = host.targets();
			found = find_target(targets, r.id);
			if (!found) return "it went once scrolled into view";
		}

		const auto target = *found;
		const auto& frame = target.frame;
		const auto at = target.bounds.center();
		const auto left = platform::pointer_button::left;
		const auto keys = r.keys;
		const auto move = [&](const core::pointi p)
		{
			return send_pointer(frame, platform::pointer_action::move, left, p, keys);
		};

		if (!move(at)) return "its window takes no input now: a dialog holds it";
		++used[target.id];

		if (r.action == "hover") return {};

		if (r.action == "press")
		{
			send_click(frame, at, left, keys);
		}
		else if (r.action == "double_click")
		{
			send_click(frame, at, left, keys);
			send_pointer(frame, platform::pointer_action::double_click, left, at, keys);
			send_pointer(frame, platform::pointer_action::up, left, at, keys);
		}
		else if (r.action == "right_click")
		{
			send_click(frame, at, platform::pointer_button::right, keys);
			send_context_menu(frame, at);
		}
		else if (r.action == "drag")
		{
			constexpr auto steps = 8;
			send_pointer(frame, platform::pointer_action::down, left, at, keys);
			for (auto i = 1; i <= steps; ++i) move({at.x + r.drag.x * i / steps, at.y + r.drag.y * i / steps});
			send_pointer(frame, platform::pointer_action::up, left, at + r.drag, keys);
		}
		else if (r.action == "wheel")
		{
			constexpr auto wheel_detent = 120;
			send_wheel(frame, at, r.notches * wheel_detent, keys);
		}
		else if (r.action == "type")
		{
			// As a user replaces what a box holds: a press into it, Ctrl+A, then the text, Enter starting each new line.
			send_click(frame, at, left, {});
			platform::key_state control;
			control.control = true;
			send_key(frame, U'A', control);
			size_t start = 0;

			for (auto end = r.text.find('\n'); start <= r.text.size(); end = r.text.find('\n', start))
			{
				const auto line = std::string_view(r.text).substr(start, end == std::string::npos ? end : end - start);
				if (!line.empty()) send_text(frame, line);
				if (end == std::string::npos) break;
				send_key(frame, platform::keys::RETURN, {});
				start = end + 1;
			}
		}
		else if (r.action == "key")
		{
			// The keyboard goes to it as Tab takes it there, then the key is pressed.
			if (target.control) target.control->focus();
			else if (target.focus) target.focus();
			else if (target.kind == "content" && frame) frame->focus();

			send_chord(frame, r.key, r.keys);
		}

		// What it did is looked at again where the pointer is now, as the platform's own pointer would be.
		if (r.action != "key" && r.action != "right_click") move(r.action == "drag" ? at + r.drag : at);
		return {};
	}

	// Gives the input as the call's job, in a task of its own, so a dialog or menu it opens runs its loop there. The
	// call is answered as soon as one opens, or once the window has caught up with what the input did.
	void act(ui::agent_host& host, const core::mcp::call_ptr& call, act_request request,
	         std::map<std::string, int, std::less<>>& used)
	{
		const auto job = host.start_job(request.tool);
		const auto before = modal_now(host);

		host.when([&host, job, before] { return job->is_done() || opened_since(host, before); }, 0.0,
		          ui::agent_host::longest_wait_seconds, [&host, job, request](const bool met)
		{
			if (met && !job->is_done()) job->complete(act_answer(host, request, true, {}));
		});

		platform::run_ui([&host, &used, job, request = std::move(request)]
		{
			const auto failed = perform(host, request, used);

			if (!failed.empty())
			{
				if (!job->is_done()) job->complete(act_answer(host, request, false, failed));
				return;
			}

			host.when([&host] { return host.app().agent_caught_up(); }, caught_up_quiet_s, caught_up_timeout_s,
			          [&host, job, request](bool)
			{
				// Work the input left a dialog showing - a file being saved - is part of it, done once that has gone.
				host.when([&host] { return work_shown(host).empty(); }, 0.0, ui::agent_host::longest_wait_seconds,
				          [&host, job, request](bool)
				{
					if (!job->is_done()) job->complete(act_answer(host, request, false, {}));
				});
			});
		});

		host.wait(call, job, ui::agent_host::wait_seconds(*call), false);
	}

	// Capture makes new files; one saved over a file already there changes the user's files, which needs write.
	std::string replace_refusal(const ui::agent_host& host, const core::file_path& path)
	{
		if (host.options().allow.write || !platform::exists(path)) return {};
		return std::format("{} is there already, and replacing it needs -mcp-allow:write", path.str());
	}

	core::const_surface_ptr fit_within(const core::surface_ptr& captured, const int longest)
	{
		const auto extent = captured->dimensions();
		const auto side = std::max(extent.cx, extent.cy);
		if (longest <= 0 || side <= longest) return captured;

		const auto scale = longest / static_cast<double>(side);
		const core::sizei fitted{std::max(1, core::round(extent.cx * scale)),
		                         std::max(1, core::round(extent.cy * scale))};
		core::surface_ptr reduced;
		if (core::area_downscale(captured, reduced, fitted) && reduced) return reduced;
		return captured;
	}

	// The client area of a capture that holds the window's frame as well, as Windows' does of a window the platform
	// frames: what a screenshot shows, the same on every system.
	core::surface_ptr client_part(const ui::frame_ptr& frame, const core::surface_ptr& captured)
	{
		const auto extent = frame->client_extent();
		const auto bounds = frame->window_bounds();
		const auto size = captured->dimensions();
		if (extent.is_empty() || size == extent || size != bounds.extent()) return captured;

		const auto origin = frame->client_to_screen({});
		const core::recti client(core::pointi{origin.x - bounds.left, origin.y - bounds.top}, extent);
		if (client.left < 0 || client.top < 0 || client.right > size.cx || client.bottom > size.cy) return captured;

		auto result = std::make_shared<core::surface>();
		result->copy(*captured, client);
		return result;
	}

	// A window a screenshot draws over the one it captures, as kind names it, and where it is in the picture.
	struct placed_window
	{
		std::string_view kind;
		core::recti bounds;
	};

	// Draws src over dst with its top left at origin, blending by src's straight alpha where it has some.
	void draw_over(core::surface& dst, const core::surface& src, const core::pointi origin, const bool blend)
	{
		const auto size = src.dimensions();
		const auto limit = dst.dimensions();

		for (auto y = std::max(0, -origin.y); y < size.cy && origin.y + y < limit.cy; ++y)
		{
			const auto* const from = std::bit_cast<const uint32_t*>(src.pixels_line(y));
			auto* const to = std::bit_cast<uint32_t*>(dst.pixels_line(origin.y + y));

			for (auto x = std::max(0, -origin.x); x < size.cx && origin.x + x < limit.cx; ++x)
			{
				const auto pixel = from[x];
				const auto alpha = blend ? pixel >> 24 : 255u;
				if (alpha == 0) continue;
				auto& under = to[origin.x + x];
				if (alpha == 255)
				{
					under = pixel | 0xff000000u;
					continue;
				}
				uint32_t mixed = 0xff000000u;
				for (const auto shift : {0u, 8u, 16u})
				{
					const auto over = (pixel >> shift) & 0xffu;
					const auto back = (under >> shift) & 0xffu;
					mixed |= ((over * alpha + back * (255u - alpha) + 127u) / 255u) << shift;
				}
				under = mixed;
			}
		}
	}

	// The picture with the windows the frame shows beside its own - a menu, a bubble - drawn where the user sees them.
	// One that reaches past the window grows the picture to hold it, up to the window's own size on each side, and
	// what lies outside the window is checkered. window_origin is where the window's client area is in the picture.
	core::surface_ptr with_shown_windows(const ui::frame_ptr& frame, const core::surface_ptr& picture,
	                                     core::pointi& window_origin, std::vector<placed_window>& placed)
	{
		struct part
		{
			core::recti screen;
			core::surface_ptr pixels;
			std::string_view kind;
		};

		const auto extent = picture->dimensions();
		const core::recti client(frame->client_to_screen({}), extent);
		const auto reach = client.inflate(extent.cx, extent.cy);
		auto area = client;
		std::vector<part> parts;
		std::vector<ui::frame_ptr> menus;
		if (const auto* const menu = ui::open_menu_session()) menus = menu->popups();

		for (const auto& shown : frame->shown_windows())
		{
			if (shown.type == ui::shown_window::kind::presentation) continue;
			auto pixels = shown.frame->capture();
			if (!pixels) continue;
			const core::recti screen(shown.frame->client_to_screen({}), pixels->dimensions());
			const auto kind = shown.type == ui::shown_window::kind::bubble           ? std::string_view{"bubble"}
			                  : std::ranges::find(menus, shown.frame) != menus.end() ? std::string_view{"menu"}
			                                                                         : std::string_view{"popup"};
			const auto shown_part = screen.intersection(reach);
			if (!shown_part.is_empty())
			{
				area = core::recti(std::min(area.left, shown_part.left), std::min(area.top, shown_part.top),
				                   std::max(area.right, shown_part.right), std::max(area.bottom, shown_part.bottom));
			}
			parts.push_back({screen, std::move(pixels), kind});
		}

		if (parts.empty()) return picture;

		auto canvas = std::make_shared<core::surface>();
		if (!canvas->alloc(area.width(), area.height(), core::pixel_format::bgra8, core::orientation::top_left))
			return picture;

		for (auto y = 0; y < area.height(); ++y)
		{
			auto* const row = std::bit_cast<uint32_t*>(canvas->pixels_line(y));
			for (auto x = 0; x < area.width(); ++x) row[x] = ((x / 8 + y / 8) % 2) != 0 ? 0xff7a7a7au : 0xff6a6a6au;
		}

		window_origin = {client.left - area.left, client.top - area.top};
		draw_over(*canvas, *picture, window_origin, false);

		for (const auto& p : parts)
		{
			const core::pointi origin{p.screen.left - area.left, p.screen.top - area.top};
			draw_over(*canvas, *p.pixels, origin, p.kind == "bubble");
			placed.push_back({p.kind, core::recti(origin, p.screen.extent())});
		}

		return canvas;
	}

	core::mcp::tool_result take_screenshot(ui::agent_host& host, const std::string& target, const std::string& path,
	                                       const bool include_image, const int max_size, const bool settled,
	                                       const bool popups)
	{
		auto frame = host.app().agent_window();
		core::surface_ptr picture;
		core::pointi window_origin;
		std::vector<placed_window> placed;

		if (target == "presentation")
		{
			const auto shown = frame->shown_windows();
			const auto presentation = std::ranges::find_if(shown, [](const ui::shown_window& w)
			{ return w.type == ui::shown_window::kind::presentation; });
			if (presentation == shown.end()) return core::mcp::tool_result::error("Nothing is shown on another screen");
			picture = presentation->frame->capture();
			if (!picture)
				return core::mcp::tool_result::error("The other screen could not be captured: log_read says why");
		}
		else
		{
			if (target == "dialog")
			{
				const auto d = front_dialog(host);
				if (!d) return core::mcp::tool_result::error("No dialog is open");
				frame = d->frame;
			}

			const auto captured = platform::capture_window_surface(frame->handle());
			if (!captured) return core::mcp::tool_result::error("The window could not be captured: log_read says why");
			picture = client_part(frame, captured);
			if (popups) picture = with_shown_windows(frame, picture, window_origin, placed);
		}

		const auto surface = fit_within(picture, max_size);
		const auto dimensions = surface->dimensions();
		const auto scaled = dimensions.cx / static_cast<double>(std::max(1, picture->dimensions().cx));
		core::mcp::tool_result result;
		std::string text;
		// Encoded once, whether saved, returned or both.
		std::vector<uint8_t> png;
		const auto as_png = [&png, &surface]() -> const std::vector<uint8_t>&
		{
			if (png.empty()) png = platform::encode_png(surface->view());
			return png;
		};

		if (!path.empty())
		{
			const core::file_path file_path(path);
			const auto extension = std::string(file_path.extension());
			const auto bytes = core::icmp(extension, ".png") == 0 ? as_png()
			                                                      : host.app().agent_encode(surface, extension);
			const auto file = bytes.empty() ? platform::file_ptr{}
			                                : platform::open_file(file_path, platform::file_open_mode::create);
			const auto saved = file && file->write(bytes.data(), bytes.size()) == bytes.size();
			if (!saved) return core::mcp::tool_result::error(std::format("The picture could not be saved to {}", path));
			text = std::format("Saved {}, {}x{}", path, dimensions.cx, dimensions.cy);
		}

		if (include_image)
		{
			if (as_png().empty()) return core::mcp::tool_result::error("The picture could not be encoded");

			core::mcp::content image;
			image.kind = core::mcp::content::kind_t::image;
			image.data.assign(reinterpret_cast<const char*>(png.data()), png.size());
			image.mime_type = "image/png";
			result.content.push_back(std::move(image));
			if (text.empty()) text = std::format("{}x{}", dimensions.cx, dimensions.cy);
		}

		if (!settled) text += std::format("; taken while still busy: {}", join(host.busy(), ", "));
		if (!placed.empty())
		{
			std::vector<std::string> kinds;
			for (const auto& p : placed) kinds.emplace_back(p.kind);
			text += std::format("; with {} drawn over the window", join(kinds, ", "));
		}
		result.content.insert(result.content.begin(), core::mcp::content{.text = std::move(text)});

		const auto in_picture = [scaled](const core::recti r)
		{
			return core::recti(core::round(r.left * scaled), core::round(r.top * scaled), core::round(r.right * scaled),
			                   core::round(r.bottom * scaled));
		};
		const auto write_rect = [](core::json::writer& json, const core::recti r)
		{
			json.integer("x", r.left).integer("y", r.top).integer("width", r.width()).integer("height", r.height());
		};

		core::json::writer json;
		json.object().integer("width", dimensions.cx).integer("height", dimensions.cy).boolean("settled", settled);
		if (!path.empty()) json.text("path", path);
		if (!placed.empty())
		{
			json.key("window").object();
			write_rect(json, in_picture(core::recti(window_origin, frame->client_extent())));
			json.end_object().key("popups").array();
			for (const auto& p : placed)
			{
				json.object().text("kind", p.kind);
				write_rect(json, in_picture(p.bounds));
				json.end_object();
			}
			json.end_array();
		}
		json.end_object();
		result.structured = json.str();
		return result;
	}
}

void ui::agent_host::add_window_tools()
{
	auto& h = *this;
	auto& used = _state->usage.used;

	{
		core::mcp::tool t;
		t.name = "ui_state";
		t.title = "What the window shows";
		t.description =
			"What the window shows now, as the application describes it - its view and what is selected, "
			"naming the first list of what it lists - its size, whether it is busy, any dialog in front - its "
			"text, buttons, check boxes and fields, for dialog_respond - and the menu open - its rows, for "
			"menu_respond.";
		t.input_schema =
			R"({"type":"object","properties":{"list":{"type":"integer","minimum":0,"maximum":500,"description":"How many items to name, where the window lists any; 20 by default"}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [&h](const core::mcp::call_ptr& call)
		{
			const auto listed = static_cast<size_t>(call->number("list").value_or(20));
			const auto dialogs = dialogs_and_prompts(h);
			const auto busy = h.busy();
			const auto window = h.app().agent_window();
			const auto client = window->client_extent();

			core::json::writer json;
			json.object();
			auto text = h.app().agent_view(json, listed);
			json.key("window").object().integer("width", client.cx).integer("height", client.cy);
			json.boolean("maximized", window->is_maximized()).end_object();
			json.key("busy").array();
			for (const auto& b : busy) json.text(b);
			json.end_array();
			json.boolean("menu_open", is_menu_active());
			json.key("menu").raw(h.menu_json());
			write_dialogs(json, dialogs);
			json.end_object();

			if (text.empty()) text = std::format("The window is {}x{}", client.cx, client.cy);
			if (!busy.empty()) text += "\nBusy: " + join(busy, ", ");
			if (is_menu_active())
			{
				const auto menu = h.menu_text();
				text += menu.empty() ? "\nA menu is open."s : menu;
			}
			text += ::dialogs_text(dialogs);
			call->finish(core::mcp::structured_result(std::move(text), json.str()));
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "command_list";
		t.title = "List the commands";
		t.description =
			"Every command the window offers - what its menus, toolbars and keys run - by the name "
			"command_run takes: what each is called, whether it can run now and if not why, whether it is "
			"checked, its keys, and what it needs of the session beyond reading. contains narrows the list to "
			"names or text with those letters.";
		t.input_schema =
			R"({"type":"object","properties":{"contains":{"type":"string"},"enabled_only":{"type":"boolean"}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [&h](const core::mcp::call_ptr& call)
		{
			const auto contains = call->text("contains");
			const auto enabled_only = call->flag("enabled_only", false);
			h.app().agent_update();

			core::json::writer json;
			json.object().key("commands").array();
			std::string text;
			auto count = 0;

			for (const auto& c : h.commands())
			{
				const auto& command = c.command;
				if (!command) continue;
				const auto label = plain_label(command->text);

				if (!contains.empty() && core::ifind(c.name, contains) == std::string_view::npos &&
				    core::ifind(label, contains) == std::string_view::npos)
				{
					continue;
				}

				if (enabled_only && !command->enable) continue;

				const auto need = agent_tier_name(c.need);
				json.object().text("name", c.name).text("text", label);
				if (!command->tooltip_text.empty()) json.text("tooltip", command->tooltip_text);
				json.boolean("enabled", command->enable);
				if (!command->enable && !command->disabled_reason.empty())
					json.text("why_disabled", command->disabled_reason);
				if (command->checkable || command->checked) json.boolean("checked", command->checked);
				if (const auto keys = accelerator_text(*command); !keys.empty()) json.text("keys", keys);
				if (!need.empty()) json.text("needs", need);
				json.end_object();

				text += std::format("\n{} - {}{}{}", c.name, label, command->enable ? "" : " (disabled)",
				                    need.empty() ? ""s : std::format(" [{}]", need));
				++count;
			}

			json.end_array().integer("count", count).end_object();
			call->finish(core::mcp::structured_result(std::format("{} commands:{}", count, text), json.str()));
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "command_run";
		t.title = "Run a command";
		t.description =
			"Runs a command as its menu item, button or key would, by the name command_list gives. One that "
			"cannot run now says why, and one that needs a tier the session lacks is refused. One that opens "
			"a menu opens it as a press on its button does, and answers with the menu, which menu_respond "
			"chooses from; one that opens a dialog answers with the dialog, which dialog_respond answers.";
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"command":{{"type":"string"}},{}}},"required":["command"],"additionalProperties":false}})",
			wait_property);
		t.handler = [&h](const core::mcp::call_ptr& call)
		{
			const auto name = call->text("command");
			h.app().agent_update();
			const auto found = h.find_command(name);

			if (!found || !found->command)
			{
				call->finish(core::mcp::tool_result::error(
					std::format("There is no command {}: command_list names them", name)));
				return;
			}

			if (const auto why = h.command_refusal(*found); !why.empty())
			{
				call->finish(core::mcp::tool_result::error(why));
				return;
			}

			if (h.refused_while_modal(call)) return;

			const auto command = found->command;

			if (!command->enable)
			{
				const auto why = !command->disabled_reason.empty() ? command->disabled_reason
				                                                   : "it is not offered here"s;
				auto message = std::format("{} cannot run now: {}", found->name, why);

				// A command waiting on what the window loads is refused meanwhile, and its reason can mislead.
				if (const auto busy = h.busy(); !busy.empty())
				{
					message += std::format(". {} is still busy - {} - which may be why: wait_until_idle, then try "
					                       "again",
					                       h.server()->info().name, join(busy, ", "));
				}

				call->finish(core::mcp::tool_result::error(std::move(message)));
				return;
			}

			const auto job = h.start_job("command_run");

			// A task of its own: a command that opens a dialog or a menu runs its loop in it, and this call is answered
			// with the dialog or menu meanwhile. What the command did is read once the window has caught up with it.
			const auto posted = platform::run_ui([&h, job, c = *found]
			{
				if (!c.command->invoke && c.command->menu)
				{
					if (!h.open_command_menu(c.command))
					{
						job->complete(core::mcp::tool_result::error(std::format("{}: the menu did not open", c.name)));
						return;
					}
				}
				else if (const auto result = h.app().agent_run(c); !result)
				{
					job->complete(core::mcp::tool_result::error(std::format("{}: {}", c.name, result.diagnostic)));
					return;
				}

				h.when([&h] { return h.app().agent_caught_up(); }, caught_up_quiet_s, caught_up_timeout_s,
				       [&h, job, name = c.name](bool)
				{
					// Work the command left a dialog showing - an edit being saved - is part of it, done once it has gone.
					h.when([&h] { return work_shown(h).empty(); }, 0.0, agent_host::longest_wait_seconds,
					       [&h, job, name](bool)
					{
						core::json::writer json;
						json.object().text("command", name);
						h.app().agent_view(json, 10);
						json.end_object();
						const auto view = h.view_text(0);
						job->complete(core::mcp::structured_result(view.empty() ? std::format("Ran {}.", name)
						                                                        : std::format("Ran {}. {}", name, view),
						                                           json.str()));
					});
				});
			});

			if (!posted) job->complete(core::mcp::tool_result::error("The command could not be queued"));
			h.wait(call, job, agent_host::wait_seconds(*call), true);
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "dialog_respond";
		t.title = "Answer a dialog";
		t.description =
			"Answers the dialog in front, as ui_state shows it: fills fields by their label - a date as yyyy-mm-dd "
			"hh:mm:ss, a choice by one of its items - and sets check boxes and radio buttons by their text, then presses "
			"a button by its text - or cancels the dialog, as Escape does. choose picks a row of the list a search fills "
			"by its text, as a click picks it, and then presses the button named, or else the default one. One the "
			"system puts up itself, marked system, is answered by its buttons or cancelled. A session that may not "
			"write can only cancel: the rest can change files. Answers once the dialog has closed or another has "
			"opened, with what is in front then.";
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"button":{{"type":"string","description":"The text of the button to press"}},"choose":{{"type":"string","description":"The text of a row of the dialog's list"}},"cancel":{{"type":"boolean"}},"checks":{{"type":"object","additionalProperties":{{"type":"boolean"}},"description":"Check boxes and radio buttons, by their text"}},"fields":{{"type":"object","additionalProperties":{{"type":"string"}},"description":"Fields, by their label"}},{}}},"additionalProperties":false}})",
			wait_property);
		t.handler = [&h](const core::mcp::call_ptr& call)
		{
			auto dialogs = dialogs_and_prompts(h);
			const auto refuse = [&call](std::string why)
			{
				call->finish(core::mcp::tool_result::error(std::move(why)));
			};

			if (dialogs.empty())
			{
				return refuse(is_menu_active() ? "A menu is open, not a dialog: menu_respond chooses from it"
				                               : "No dialog is open");
			}

			auto& target = dialogs.back();
			const auto cancel = call->flag("cancel", false);
			const auto button = call->text("button");
			const auto choose = call->text("choose");
			const auto* const checks = agent_named_values(call->arguments(), "checks");
			const auto* const fields = agent_named_values(call->arguments(), "fields");

			if (cancel && (!button.empty() || !choose.empty()))
				return refuse("Press a button or choose a row, or cancel: not both");
			if (!cancel && button.empty() && choose.empty() && !checks && !fields)
				return refuse("Say what to do: fields or checks to set, a row to choose, a button to press, or cancel");

			if ((!button.empty() || !choose.empty() || checks || fields) && !h.options().allow.write)
			{
				return refuse("This session can only cancel a dialog: pressing a button, choosing a row, setting a "
				              "check box or filling a field can change files, which needs -mcp-allow:write");
			}

			const auto answered_with = [&h](const bool closed)
			{
				const auto now = dialogs_and_prompts(h);
				core::json::writer json;
				json.object().boolean("closed", closed);
				write_dialogs(json, now);
				const auto view = h.app().agent_view(json, 0);
				json.end_object();

				auto text = now.empty() ? "The dialog has closed. " + view : "In front now:" + ::dialogs_text(now);
				if (!closed) text = "The dialog is still open. " + text;
				return core::mcp::structured_result(std::move(text), json.str());
			};

			// The system's own: pressed by its button's text, or cancelled, through the platform; it has nothing else a
			// session can set. The answer waits for it to go, or for what it asks to have been answered.
			if (const auto prompt = target.system_prompt; prompt != 0)
			{
				if (checks || fields || !choose.empty())
				{
					return refuse("Nothing was changed: a dialog the system shows is answered by its buttons alone." +
					              ::dialogs_text({target}));
				}

				if (!button.empty() && std::ranges::none_of(target.form.buttons, [&button](const auto& b)
				{ return core::icmp(b.text, button) == 0; }))
				{
					return refuse(std::format("Nothing was changed: there is no button '{}'.{}", button,
					                          ::dialogs_text({target})));
				}

				platform::run_ui([prompt, button] { platform::answer_system_prompt(prompt, button); });
				h.answer_when(call, "dialog_respond", [prompt] { return !platform::system_prompt_shown(prompt); }, 0.2,
				              agent_host::wait_seconds(*call), false, answered_with);
				return;
			}

			// Everything is found before anything is touched, so a wrong name changes nothing.
			std::vector<std::string> problems;
			agent_form_answer answer;
			const agent_form::button_part* press = nullptr;
			const auto& form = target.form;

			if (fields) answer.find_fields(form, *fields, agent_form_answer::field_need::enabled, problems);
			if (checks) answer.find_checks(form, *checks, problems);

			if (!button.empty())
			{
				const auto found = std::ranges::find_if(form.buttons, [&button](const auto& b)
				{ return core::icmp(b.text, button) == 0; });

				if (found == form.buttons.end()) problems.push_back(std::format("there is no button '{}'", button));
				else if (!found->enabled) problems.push_back(std::format("'{}' is disabled", button));
				else press = &*found;
			}

			// A row is chosen as a click chooses it; the dialog is then answered by its default button, where no other
			// is named.
			const agent_element::row* chosen = nullptr;

			if (!choose.empty())
			{
				const auto found = std::ranges::find_if(form.rows, [&choose](const auto& r)
				{ return core::icmp(r.text, choose) == 0; });

				if (found == form.rows.end()) problems.push_back(std::format("there is no row '{}'", choose));
				else chosen = &*found;

				if (chosen && button.empty())
				{
					const auto answer_button = std::ranges::find_if(form.buttons, [](const auto& b)
					{ return b.is_default && b.enabled; });
					if (answer_button != form.buttons.end()) press = &*answer_button;
				}
			}

			if (!problems.empty())
				return refuse(
					std::format("Nothing was changed: {}.{}", join(problems, "; "), ::dialogs_text({target})));

			answer.fill();
			answer.tick();

			if (!press && !cancel && !chosen)
			{
				const auto now = dialogs_and_prompts(h);
				core::json::writer json;
				json.object();
				write_dialogs(json, now);
				json.end_object();
				call->finish(core::mcp::structured_result("Set." + ::dialogs_text(now), json.str()));
				return;
			}

			const std::weak_ptr<dialog_frame> answered = target.dialog.frame;

			// A task of its own: what a button does may open another dialog, whose loop runs there.
			if (chosen)
			{
				platform::run_ui([&h, choose_row = chosen->choose, answered, control = press ? press->control : nullptr]
				{
					if (choose_row) choose_row();
					// A click on a row can answer the dialog itself.
					const auto front = front_dialog(h);
					if (control && front && front->frame == answered.lock()) control->click();
				});
			}
			else if (press)
			{
				platform::run_ui([control = press->control] { control->click(); });
			}
			else
			{
				platform::run_ui([cancel_dialog = target.dialog.cancel, answered]
				{
					if (cancel_dialog) cancel_dialog();
					else if (const auto f = answered.lock()) f->close(true);
				});
			}

			// Answered once the dialog has gone, or another is in front of it - the system's own among them.
			h.answer_when(call, "dialog_respond", [&h, answered]
			{
				const auto f = answered.lock();
				const auto front = front_dialog(h);
				return !f || !front || front->frame != f || platform::system_prompt_shown();
			}, 0.2, agent_host::wait_seconds(*call), false, answered_with);
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "ui_controls";
		t.title = "List what can be worked";
		t.description =
			"Everything in the window a user can work now, each with an id ui_act takes, in the order Tab visits it: "
			"its buttons, boxes, sliders, tabs, menu bar and links, the parts of what it draws, the dialog in front and "
			"the open menu's rows. Each says its scope, its kind - button, check, radio, edit, slider, date, choice, tab, "
			"menu, progress, link, part, area (only pointed into), content, control or item (a menu's) - what it says, "
			"whether it can be used now and why not, its value or whether it is checked, the command it runs and what "
			"that needs, where its window draws it, and for a menu's row its path, which menu_respond takes. scope, "
			"kind and contains narrow the list.";
		t.input_schema =
			R"({"type":"object","properties":{"scope":{"type":"string","description":"Where it is: dialog, menu, or one of the window's own scopes"},"kind":{"type":"string"},"contains":{"type":"string","description":"Only those whose id or command has these letters"},"enabled_only":{"type":"boolean"},"offset":{"type":"integer","minimum":0},"limit":{"type":"integer","minimum":0,"maximum":5000,"description":"How many to name; 500 by default"}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [&h, &used](const core::mcp::call_ptr& call)
		{
			const auto scope = call->text("scope");
			const auto kind = call->text("kind");
			const auto contains = call->text("contains");
			const auto enabled_only = call->flag("enabled_only", false);
			const auto offset = static_cast<size_t>(call->number("offset").value_or(0));
			const auto limit = static_cast<size_t>(call->number("limit").value_or(500));

			h.app().agent_update();
			const auto targets = h.targets();
			const auto index = index_commands(h);
			std::vector<const agent_target*> matching;

			for (const auto& target : targets)
			{
				if (!scope.empty() && core::icmp(target.scope, scope) != 0) continue;
				if (!kind.empty() && core::icmp(target.kind, kind) != 0) continue;
				if (enabled_only && !target.enabled) continue;

				if (!contains.empty())
				{
					const auto* const c = indexed(index, target.command);
					const auto in_command = c && core::ifind(c->name, contains) != std::string_view::npos;
					if (core::ifind(target.id, contains) == std::string_view::npos && !in_command) continue;
				}

				matching.push_back(&target);
			}

			const auto first = std::min(offset, matching.size());
			const auto last = std::min(matching.size(), first + limit);
			core::json::writer json;
			json.object().key("controls").array();
			std::string text;

			// Where the window draws each: a pane's own pixels offset by where the pane is in the window, so all are
			// in the window's client pixels, as its screenshot shows them. A menu's rows and a dialog's controls are
			// in their own popup's.
			const auto window = h.app().agent_window();
			const auto origin = window ? window->client_to_screen({}) : core::pointi{};
			const auto in_window = [&window, origin](const agent_target& t)
			{
				if (!window || !t.frame || t.frame == window || t.scope == "menu" || t.scope == "dialog")
					return core::pointi{};
				const auto at = t.frame->client_to_screen({});
				return core::pointi{at.x - origin.x, at.y - origin.y};
			};

			for (auto i = first; i < last; ++i)
			{
				write_target(json, index, *matching[i], used, in_window(*matching[i]));
				text += "\n" + target_text(index, *matching[i]);
			}

			json.end_array().integer("count", static_cast<int64_t>(matching.size()));
			json.integer("offset", static_cast<int64_t>(first)).boolean("more", last < matching.size());
			json.boolean("menu_open", open_menu() != nullptr);
			json.boolean("dialog_open", dialog_awaits_answer(h)).end_object();

			const auto head = std::format("{} of {} shown{}", last - first, matching.size(),
			                              last < matching.size() ? std::format("; offset {} reads on", last) : ""s);
			call->finish(core::mcp::structured_result(head + text, json.str()));
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "ui_act";
		t.title = "Work a control";
		t.description =
			"Works what ui_controls lists, by its id, with the input a user gives it - sent to its window as the "
			"platform's own input is, so it takes the path a user's does, through whatever is in front: press (the "
			"default), double_click, right_click (which opens its context menu), hover, drag by dx and dy pixels, wheel "
			"by notches (positive away from the user, up), type text into a box - pressed into, its text selected and "
			"replaced, Enter for each new line - or key, a key pressed with the keyboard taken there first: ctrl+a, "
			"escape, f2, comma or ,. One scrolled out of sight is scrolled into view first. What it runs needs what its "
			"command needs. Answers once the window has caught up, or as soon as a dialog or menu opens: dialog_respond "
			"and menu_respond answer those, and ui_act works them too.";
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"id":{{"type":"string"}},"action":{{"type":"string","enum":["press","double_click","right_click","hover","drag","wheel","type","key"]}},"text":{{"type":"string"}},"key":{{"type":"string","description":"ctrl+, shift+ and alt+ before a letter, a digit, a key by its name - enter, escape, space, tab, backspace, delete, insert, left, right, up, down, home, end, page-up, page-down, apps, f1 to f12, comma, period, slash, semicolon, quote, left-bracket, right-bracket, backslash, grave, minus, equals, ctrl, shift, alt, numpad0 to numpad9 - or the character it types: , . / ; [ ] = - and the rest"}},"dx":{{"type":"integer"}},"dy":{{"type":"integer"}},"notches":{{"type":"integer","minimum":-50,"maximum":50}},"ctrl":{{"type":"boolean"}},"shift":{{"type":"boolean"}},{}}},"required":["id"],"additionalProperties":false}})",
			wait_property);
		t.annotations.destructive = true;
		t.handler = [&h, &used](const core::mcp::call_ptr& call)
		{
			const auto refuse = [&call](std::string why)
			{
				call->finish(core::mcp::tool_result::error(std::move(why)));
			};

			act_request request;
			request.tool = "ui_act";
			request.id = call->text("id");
			request.action = call->text("action", "press");
			request.text = call->text("text");
			request.drag = {static_cast<int>(call->number("dx").value_or(0)),
			                static_cast<int>(call->number("dy").value_or(0))};
			request.notches = static_cast<int>(call->number("notches").value_or(-1));
			request.keys.control = call->flag("ctrl", false);
			request.keys.shift = call->flag("shift", false);

			if (request.action == "key" && !parse_key_chord(call->text("key"), request.key, request.keys))
				return refuse(std::format("'{}' is no key: ctrl+a, escape, f2 and the like", call->text("key")));
			if (request.action == "drag" && request.drag == core::pointi{})
				return refuse("Say how far to drag it: dx, dy or both, in pixels");

			h.app().agent_update();
			const auto targets = h.targets();
			const auto* const target = find_target(targets, request.id);

			if (!target)
			{
				const auto like = similar_ids(targets, request.id);
				return refuse(std::format("Nothing shown now is {}{}", request.id,
				                          like.empty() ? ": ui_controls lists what is"s
				                                       : std::format(". Perhaps: {}", join(like, ", "))));
			}

			const auto pointing = request.action == "hover" || request.action == "wheel";

			if (!pointing && !target->enabled)
			{
				return refuse(std::format("{} is disabled{}", target->id,
				                          target->why_disabled.empty() ? "" : ": " + target->why_disabled));
			}

			if (request.action == "type" && target->kind != "edit")
				return refuse(std::format("{} is a {}, not a box to type into", target->id, target->kind));

			// What a press runs needs what its command needs.
			if (!pointing)
			{
				if (auto why = h.command_refusal(target->command); !why.empty()) return refuse(std::move(why));
			}

			if (dialog_awaits_answer(h) && target->scope != "dialog" && target->scope != "menu")
				return refuse("A dialog holds the window, and input waits behind it: work the dialog first");

			act(h, call, std::move(request), used);
		};
		h.add(std::move(t), agent_tier::write, true);
	}

	{
		core::mcp::tool t;
		t.name = "menu_respond";
		t.title = "Choose from a menu";
		t.description =
			"Chooses from the menu open now, as ui_state shows it: a row by its text - Name - or by its path from the "
			"first level down - Sort by > Name - each submenu on the way opened as a press opens it, the row pressed "
			"where the menu shows it; or cancels the menu, as Escape does. A row named alone is looked for in the "
			"deepest level open first. What is chosen needs what its command needs - a row made for what the menu is on "
			"can change anything, so needs -mcp-allow:write - and cancelling needs nothing. command_run opens a "
			"command's menu, and ui_act's right_click a context menu. Answers once the menu has closed, with what the "
			"window shows then, or with the dialog or menu the choice opened.";
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"choose":{{"type":"string","description":"A row's text, or a path of them joined by >"}},"cancel":{{"type":"boolean"}},{}}},"additionalProperties":false}})",
			wait_property);
		t.handler = [&h, &used](const core::mcp::call_ptr& call)
		{
			const auto refuse = [&call](std::string why)
			{
				call->finish(core::mcp::tool_result::error(std::move(why)));
			};

			if (!open_menu())
			{
				return refuse("No menu is open: command_run opens a command's menu, and ui_act's right_click a context "
				              "menu");
			}

			act_request request;
			request.tool = "menu_respond";
			request.cancel = call->flag("cancel", false);
			const auto choose = call->text("choose");

			if (request.cancel == !choose.empty()) return refuse("Choose a row, or cancel: one of them");

			for (auto rest = std::string_view(choose); !rest.empty();)
			{
				const auto split = rest.find('>');
				const auto row = core::trim(rest.substr(0, split));
				if (!row.empty()) request.path.emplace_back(row);
				rest = split == std::string_view::npos ? std::string_view{} : rest.substr(split + 1);
			}

			if (!request.cancel && request.path.empty()) return refuse("Name the row to choose");
			request.id = request.cancel ? "menu" : join(request.path, " > ");
			act(h, call, std::move(request), used);
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "screenshot";
		t.title = "Take a screenshot";
		t.description =
			"A picture of the window - or of the dialog in front, or with target presentation of what the application "
			"shows on another screen - as it is drawn, on the desktop or out of sight. The menus, lists and bubbles "
			"open over the window or the dialog are drawn where the user sees them unless popups is false, the picture "
			"grown to hold one that reaches past it; the result says where each is. Waits up to settle_s seconds for "
			"the window to settle first. Saved to path where one is given, as PNG or another type the application "
			"saves by its extension, and returned as a PNG unless it was saved and image is false. max_size bounds its "
			"longer side in pixels: 1600 for a picture returned, none for one only saved.";
		t.input_schema =
			R"({"type":"object","properties":{"target":{"type":"string","enum":["window","dialog","presentation"]},"popups":{"type":"boolean","description":"Draw the menus, lists and bubbles open over it; true by default"},"path":{"type":"string","description":"The full path to save it to"},"image":{"type":"boolean"},"max_size":{"type":"integer","minimum":64,"maximum":16384},"settle_s":{"type":"number","minimum":0,"maximum":120,"description":"How long to wait for the window to settle; 10 by default"}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.handler = [&h](const core::mcp::call_ptr& call)
		{
			const auto target = call->text("target", "window");
			const auto popups = call->flag("popups", true);
			const auto path = call->text("path");
			const auto refuse = [&call](std::string why)
			{
				call->finish(core::mcp::tool_result::error(std::move(why)));
			};

			if (!path.empty())
			{
				if (!core::is_path(path)) return refuse(std::format("Give the full path to save to, not {}", path));

				const auto extension = core::file_path(path).extension();
				auto types = h.app().agent_image_types();
				types.insert(types.begin(), ".png");

				if (std::ranges::none_of(types,
				                         [extension](const std::string& t) { return core::icmp(t, extension) == 0; }))
					return refuse(std::format("Save as {}", join(types, ", ")));

				if (auto why = replace_refusal(h, core::file_path(path)); !why.empty()) return refuse(std::move(why));
			}

			const auto include_image = call->flag("image", path.empty());
			const auto max_size = static_cast<int>(call->number("max_size").value_or(include_image ? 1600 : 0));
			const auto settle_s = call->number("settle_s").value_or(10.0);

			h.answer_when(call, "screenshot", [&h, settle_s]
			{ return settle_s <= 0.0 || (h.settled() && h.app().agent_caught_up()); }, settle_s > 0.0 ? 0.3 : 0.0,
			              settle_s, false, [&h, target, path, include_image, max_size, popups](const bool settled)
			{ return take_screenshot(h, target, path, include_image, max_size, settled, popups); });
		};
		h.add(std::move(t), agent_tier::capture, true);
	}

	{
		core::mcp::tool t;
		t.name = "coverage";
		t.title = "What has been exercised";
		t.description =
			"What the session has exercised: how often each command has run and each command's menu opened - from its "
			"button, a menu, its keys, command_run or ui_act - and the commands that have not, each with whether it can "
			"run now, why not, and what it needs; and of everything ui_controls has listed, what has been used - by "
			"ui_act, menu_respond or any input that reached it - and what has not. reset starts counting again.";
		t.input_schema =
			R"({"type":"object","properties":{"reset":{"type":"boolean"},"list":{"type":"integer","minimum":0,"maximum":5000,"description":"How many of what has not been exercised to name; 200 by default"}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			auto& record = _state->usage;
			const auto listed_most = static_cast<size_t>(call->number("list").value_or(200));

			if (call->flag("reset", false))
			{
				record.runs.clear();
				record.menus.clear();
				record.listed.clear();
				record.used.clear();
				record.used_unlisted.clear();
				call->finish(core::mcp::structured_result("Coverage starts again from nothing.", R"({"reset":true})"));
				return;
			}

			_app.agent_update();
			const auto all = _app.agent_commands();
			const auto count = [](const std::map<std::string, int, std::less<>>& counts, const std::string& name)
			{
				const auto found = counts.find(name);
				return found == counts.end() ? 0 : found->second;
			};

			core::json::writer json;
			json.object().key("commands").object().key("run").array();
			auto total = 0;
			auto exercised = 0;
			// What has run is counted whether the window offers it now or not; what has not, only where it does.
			const auto offered = [](const agent_command& c)
			{
				return c.command->visible && !c.in_hidden_menu;
			};

			for (const auto& c : all)
			{
				if (!c.command) continue;
				const auto runs = count(record.runs, c.name);
				const auto menus = count(record.menus, c.name);

				if (runs == 0 && menus == 0)
				{
					if (offered(c)) ++total;
					continue;
				}

				++total;
				++exercised;
				json.object().text("name", c.name).integer("runs", runs).integer("menus", menus).end_object();
			}

			json.end_array().key("not_run").array();
			std::vector<std::string> not_run_text;

			for (const auto& c : all)
			{
				if (!c.command || !offered(c) || count(record.runs, c.name) != 0 || count(record.menus, c.name) != 0)
					continue;
				if (not_run_text.size() >= listed_most) break;

				const auto& command = c.command;
				const auto need = agent_tier_name(c.need);
				json.object().text("name", c.name).boolean("enabled", command->enable);
				if (!command->enable && !command->disabled_reason.empty())
					json.text("why_disabled", command->disabled_reason);
				if (!need.empty()) json.text("needs", need);
				json.end_object();
				not_run_text.push_back(
					std::format("{}{}{}", c.name, need.empty() ? ""s : std::format(" [{}]", need),
				                command->enable ? ""s
				                                : std::format(" (disabled{})", command->disabled_reason.empty()
				                                                                   ? ""s
				                                                                   : ": " + command->disabled_reason)));
			}

			json.end_array().integer("total", total).integer("exercised", exercised).end_object();

			std::vector<std::string> not_used;
			json.key("controls").object().key("not_used").array();

			for (const auto& [id, where] : record.listed)
			{
				if (record.used.contains(id) || not_used.size() >= listed_most) continue;
				json.text(id);
				not_used.push_back(id);
			}

			const auto used_count = std::ranges::count_if(record.listed, [&record](const auto& entry)
			{ return record.used.contains(entry.first); });
			json.end_array().integer("listed", static_cast<int64_t>(record.listed.size()));
			json.integer("used", static_cast<int64_t>(used_count)).key("used_unlisted").array();
			for (const auto& [what, uses] : record.used_unlisted)
				json.object().text("what", what).integer("uses", uses).end_object();
			json.end_array().end_object().end_object();

			auto text = std::format("Commands: {} of {} exercised. Controls: {} of {} listed used.", exercised, total,
			                        used_count, record.listed.size());
			if (!not_run_text.empty()) text += "\nNot run: " + join(not_run_text, ", ");
			if (!not_used.empty()) text += "\nNot used: " + join(not_used, ", ");
			call->finish(core::mcp::structured_result(std::move(text), json.str()));
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	agent_detail::add_input_tool(h);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// ui_input
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// One step of input: what it is, the words after it, and the line it came from.
	struct input_step
	{
		std::string verb;
		std::vector<std::string> words;
		std::string line;
	};

	// The words of a line: runs without spaces, or 'quoted' text, where \n is a new line and \' a quote.
	std::optional<std::vector<std::string>> split_words(const std::string_view line)
	{
		std::vector<std::string> words;

		for (size_t i = 0; i < line.size();)
		{
			if (line[i] == ' ' || line[i] == '\t')
			{
				++i;
				continue;
			}

			std::string word;

			if (line[i] == '\'')
			{
				auto closed = false;

				for (++i; i < line.size(); ++i)
				{
					if (line[i] == '\\' && i + 1 < line.size())
					{
						++i;
						word += line[i] == 'n' ? '\n' : line[i];
					}
					else if (line[i] == '\'')
					{
						closed = true;
						++i;
						break;
					}
					else
					{
						word += line[i];
					}
				}

				if (!closed) return std::nullopt;
			}
			else
			{
				while (i < line.size() && line[i] != ' ' && line[i] != '\t') word += line[i++];
			}

			words.push_back(std::move(word));
		}

		return words;
	}

	// Where the pointer goes, as a step names it: a fraction of the window (at x y), or of what the application shows
	// on another screen (presentation x y), a target ui_controls lists (control <id>), or the button a command has
	// (button <command>). Where it is in its frame, or why not.
	std::optional<std::pair<ui::frame_ptr, core::pointi>> find_anchor(ui::agent_host& host,
	                                                                  const std::vector<std::string>& words,
	                                                                  std::string& why)
	{
		if (words.size() >= 3 && words[0] == "at")
		{
			const auto window = host.app().agent_window();
			const auto x = core::to_double(words[1]);
			const auto y = core::to_double(words[2]);
			const auto extent = window->client_extent();
			return std::pair{window, core::pointi{core::round(x * extent.cx), core::round(y * extent.cy)}};
		}

		if (words.size() >= 3 && words[0] == "presentation")
		{
			const auto shown = host.app().agent_window()->shown_windows();
			const auto found = std::ranges::find_if(shown, [](const ui::shown_window& w)
			{ return w.type == ui::shown_window::kind::presentation; });
			if (found == shown.end())
			{
				why = "nothing is shown on another screen";
				return std::nullopt;
			}
			const auto extent = found->frame->client_extent();
			return std::pair{found->frame, core::pointi{core::round(core::to_double(words[1]) * extent.cx),
			                                            core::round(core::to_double(words[2]) * extent.cy)}};
		}

		if (words.size() >= 2 && (words[0] == "control" || words[0] == "button"))
		{
			const auto by_id = words[0] == "control";
			const auto command = by_id ? std::nullopt : host.find_command(words[1]);
			const auto matches = [&](const ui::agent_target& t)
			{
				if (by_id) return t.id == words[1];
				return command && command->command && t.command == command->command &&
				       (t.kind == "button" || t.kind == "menu");
			};

			auto targets = host.targets();
			auto found = std::ranges::find_if(targets, matches);

			if (found != targets.end() && found->reveal && !found->visible.is_empty() &&
			    !found->visible.contains(found->bounds.center()))
			{
				found->reveal(found->bounds);
				if (found->frame) found->frame->layout();
				targets = host.targets();
				found = std::ranges::find_if(targets, matches);
			}

			if (found != targets.end()) return std::pair{found->frame, found->bounds.center()};
			why = std::format("nothing shown is {} {}", words[0], words[1]);
			return std::nullopt;
		}

		why = "an anchor is at <x> <y>, presentation <x> <y>, control <id> or button <command>";
		return std::nullopt;
	}

	// How long each key a press step types is held, and the pause after it: long enough for a machine that looks at its
	// keyboard sixty times a second - an emulated computer, a game - to see each key go down and come up.
	constexpr double typed_key_seconds = 0.04;
	constexpr double typed_gap_seconds = 0.04;

	// A key a step holds down - key-down, hold, press - and the window it went down in.
	struct held_key
	{
		ui::frame_ptr frame;
		char32_t key = 0;
	};

	std::vector<char32_t> code_points(const std::string_view text)
	{
		std::vector<char32_t> result;
		for (auto i = text.begin(); i < text.end();)
			result.push_back(static_cast<char32_t>(core::pop_utf8_char(i, text.end())));
		return result;
	}

	std::string utf8_of(const char32_t c)
	{
		std::string result;
		core::char32_to_utf8(std::back_inserter(result), c);
		return result;
	}

	// The steps of one ui_input call, acted out a step at a time, each once the window has caught up with the one
	// before, and ended as soon as a dialog or menu opens. A key a step holds is let go of by its step, or as the steps
	// end, however they end.
	class input_player final : public std::enable_shared_from_this<input_player>
	{
	public:
		input_player(ui::agent_host& host, ui::agent_job_ptr job, std::vector<input_step> steps) :
			_host(host), _job(std::move(job)), _steps(std::move(steps))
		{
		}

		void start()
		{
			const auto before = modal_now(_host);
			const auto self = shared_from_this();

			_job->on_cancel([self] { platform::run_ui([self] { self->finish({}, true); }); });

			_host.when([self, before] { return self->_job->is_done() || opened_since(self->_host, before); }, 0.0,
			           ui::agent_host::longest_wait_seconds, [self](const bool met)
			{
				if (met) self->finish("A dialog or menu opened, which ended the steps");
			});

			next();
		}

	private:
		void next()
		{
			const auto self = shared_from_this();

			platform::run_ui([self]
			{
				if (self->_job->is_done()) return;

				if (self->_next >= self->_steps.size())
				{
					self->finish({});
					return;
				}

				const auto& step = self->_steps[self->_next++];
				self->_job->progress(static_cast<double>(self->_next) / static_cast<double>(self->_steps.size()),
				                     step.line);
				self->act(step);
			});
		}

		// After a step: once the window has caught up, or once seconds have passed, or once it has settled.
		void then_next(const double seconds = 0.0, const bool settle = false)
		{
			const auto self = shared_from_this();
			auto& host = _host;

			if (seconds > 0.0)
			{
				host.when([] { return false; }, 0.0, seconds, [self](bool) { self->next(); });
			}
			else if (settle)
			{
				host.when([&host] { return host.settled() && host.app().agent_caught_up(); }, 0.3, 60.0,
				          [self](bool) { self->next(); });
			}
			else
			{
				host.when([&host] { return host.app().agent_caught_up(); }, caught_up_quiet_s, caught_up_timeout_s,
				          [self](bool) { self->next(); });
			}
		}

		// The steps over - all acted out, ended by a dialog or menu, or cancelled - with every key they held let go of.
		void finish(const std::string& ended, const bool cancelled = false)
		{
			if (_job->is_done()) return;
			release_all();
			_job->complete(cancelled ? core::mcp::tool_result::error("ui_input was cancelled") : answer(ended));
		}

		// then, once seconds have passed, unless the steps have ended meanwhile.
		void after(const double seconds, std::function<void()> then)
		{
			const auto self = shared_from_this();
			_host.when([] { return false; }, 0.0, seconds, [self, then = std::move(then)](bool)
			{
				if (!self->_job->is_done()) then();
			});
		}

		void missed(const input_step& step, const std::string& why)
		{
			_missed.push_back(std::format("{} ({})", step.line, why));
		}

		// Where the keys go: the window the pointer is on, or the application's.
		ui::frame_ptr keyboard_window() const { return _frame ? _frame : _host.app().agent_window(); }

		bool holds(const char32_t key) const
		{
			return std::ranges::any_of(_held, [key](const held_key& h) { return h.key == key; });
		}

		// The modifiers held down, which a key pressed meanwhile is pressed with, as on a keyboard.
		platform::key_state held_modifiers() const
		{
			platform::key_state keys;
			keys.control = holds(platform::keys::CONTROL);
			keys.shift = holds(platform::keys::SHIFT);
			keys.alt = holds(platform::keys::ALT);
			return keys;
		}

		platform::key_state with_held(platform::key_state keys) const
		{
			const auto held = held_modifiers();
			keys.control = keys.control || held.control;
			keys.shift = keys.shift || held.shift;
			keys.alt = keys.alt || held.alt;
			return keys;
		}

		void press_down(const char32_t key)
		{
			const auto window = keyboard_window();
			_held.push_back({window, key});
			ui::send_key_down(window, key, held_modifiers());
		}

		void let_go(const char32_t key)
		{
			const auto found = std::ranges::find_if(_held, [key](const held_key& h) { return h.key == key; });
			if (found == _held.end()) return;
			const auto frame = found->frame;
			_held.erase(found);
			ui::send_key_up(frame, key, held_modifiers());
		}

		// A chord's key held down after the modifiers it names, each a key of its own, as fingers press them.
		void hold_chord(const char32_t key, const platform::key_state keys)
		{
			using namespace platform::keys;
			if (keys.control && !holds(CONTROL)) press_down(CONTROL);
			if (keys.shift && !holds(SHIFT)) press_down(SHIFT);
			if (keys.alt && !holds(ALT)) press_down(ALT);
			if (!holds(key)) press_down(key);
		}

		// A chord's key let go of, then the modifiers it names.
		void release_chord(const char32_t key, const platform::key_state keys)
		{
			using namespace platform::keys;
			let_go(key);
			if (keys.alt) let_go(ALT);
			if (keys.shift) let_go(SHIFT);
			if (keys.control) let_go(CONTROL);
		}

		// A chord pressed and let go as a keyboard sends it: each modifier it names and is not held already pressed
		// as a key of its own before the key, and let go after it, for what reads the keys themselves - an
		// emulator's keyboard - and not only the modifiers each key carries.
		void press_chord(const char32_t key, const platform::key_state keys)
		{
			using namespace platform::keys;
			std::vector<char32_t> pressed;
			for (const auto& [named, modifier] :
			     {std::pair{keys.control, CONTROL}, std::pair{keys.shift, SHIFT}, std::pair{keys.alt, ALT}})
			{
				if (!named || key == modifier || holds(modifier)) continue;
				press_down(modifier);
				pressed.push_back(modifier);
			}
			ui::send_key(keyboard_window(), key, with_held(keys));
			for (auto i = pressed.rbegin(); i != pressed.rend(); ++i) let_go(*i);
		}

		void release_all()
		{
			while (!_held.empty()) let_go(_held.back().key);
		}

		// press: each character's key pressed, held a moment and let go - with Shift for one that needs it, as a
		// typist's fingers type it - then the next, a moment later.
		void type_keys(const input_step& step, const std::shared_ptr<const std::vector<char32_t>>& text, size_t at)
		{
			char32_t key = 0;
			auto shift = false;

			for (; at < text->size(); ++at)
			{
				if (!ui::key_for_character((*text)[at], key, shift))
					missed(step, std::format("no key types {}", utf8_of((*text)[at])));
				else if (holds(key)) missed(step, std::format("{} is held", utf8_of((*text)[at])));
				else break;
			}

			if (at >= text->size())
			{
				then_next();
				return;
			}

			const auto with_shift = shift && !holds(platform::keys::SHIFT);
			if (with_shift) press_down(platform::keys::SHIFT);
			press_down(key);

			const auto self = shared_from_this();
			after(typed_key_seconds, [self, step, text, at, key, with_shift]
			{
				self->let_go(key);
				if (with_shift) self->let_go(platform::keys::SHIFT);
				self->after(typed_gap_seconds, [self, step, text, at] { self->type_keys(step, text, at + 1); });
			});
		}

		void act(const input_step& step)
		{
			const auto left = platform::pointer_button::left;
			const auto& w = step.words;
			auto why = std::string{};

			if (step.verb == "point" || step.verb == "drag")
			{
				const auto anchor = find_anchor(_host, w, why);

				if (!anchor) missed(step, why);
				else if (step.verb == "point" || !_frame)
				{
					_frame = anchor->first;
					_pointer = anchor->second;
					ui::send_pointer(_frame, platform::pointer_action::move, left, _pointer);
				}
				else
				{
					// Pressed where the pointer is, and let go at the anchor in its frame.
					constexpr auto steps = 8;
					const auto from = _pointer;
					const auto to = anchor->second;
					ui::send_pointer(_frame, platform::pointer_action::down, left, from);
					for (auto i = 1; i <= steps; ++i)
						ui::send_pointer(_frame, platform::pointer_action::move, left,
						                 {from.x + (to.x - from.x) * i / steps, from.y + (to.y - from.y) * i / steps});
					ui::send_pointer(_frame, platform::pointer_action::up, left, to);
					_pointer = to;
				}
			}
			else if (step.verb == "click" || step.verb == "double-click" || step.verb == "right-click")
			{
				platform::key_state keys;
				keys.control = std::ranges::find(w, "ctrl") != w.end();
				keys.shift = std::ranges::find(w, "shift") != w.end();

				if (!_frame) missed(step, "point first: the pointer is not on the window");
				else if (step.verb == "right-click")
				{
					send_click(_frame, _pointer, platform::pointer_button::right, keys);
					ui::send_context_menu(_frame, _pointer);
				}
				else
				{
					send_click(_frame, _pointer, left, keys);

					if (step.verb == "double-click")
					{
						ui::send_pointer(_frame, platform::pointer_action::double_click, left, _pointer, keys);
						ui::send_pointer(_frame, platform::pointer_action::up, left, _pointer, keys);
					}
				}
			}
			else if (step.verb == "wheel")
			{
				constexpr auto wheel_detent = 120;
				const auto notches = w.size() >= 2 ? std::max(1, core::to_int(w[1])) : 1;
				if (!_frame) missed(step, "point first: the pointer is not on the window");
				else ui::send_wheel(_frame, _pointer, (w.front() == "up" ? notches : -notches) * wheel_detent);
			}
			else if (step.verb == "text" || step.verb == "type")
			{
				const auto window = _frame ? _frame : _host.app().agent_window();

				if (step.verb == "type")
				{
					platform::key_state control;
					control.control = true;
					ui::send_key(window, U'A', control);
				}

				const auto& text = w.front();
				size_t start = 0;

				for (auto end = text.find('\n'); start <= text.size(); end = text.find('\n', start))
				{
					const auto line = std::string_view(text).substr(start,
					                                                end == std::string::npos ? end : end - start);
					if (!line.empty()) ui::send_text(window, line);
					if (end == std::string::npos) break;
					ui::send_key(window, platform::keys::RETURN, {});
					start = end + 1;
				}
			}
			else if (step.verb == "key")
			{
				char32_t key = 0;
				platform::key_state keys;
				ui::parse_key_chord(w.front(), key, keys);
				press_chord(key, keys);
			}
			else if (step.verb == "key-down" || step.verb == "key-up" || step.verb == "hold")
			{
				char32_t key = 0;
				platform::key_state keys;
				ui::parse_key_chord(w.front(), key, keys);

				if (step.verb == "key-up")
				{
					if (holds(key)) release_chord(key, keys);
					else missed(step, "it is not held");
				}
				else if (holds(key))
				{
					missed(step, "it is held already");
				}
				else
				{
					hold_chord(key, keys);

					if (step.verb == "hold")
					{
						const auto self = shared_from_this();
						after(std::clamp(core::to_double(w[1]), 0.0, 60.0), [self, key, keys]
						{
							self->release_chord(key, keys);
							self->then_next();
						});
						return;
					}
				}
			}
			else if (step.verb == "press")
			{
				type_keys(step, std::make_shared<const std::vector<char32_t>>(code_points(w.front())), 0);
				return;
			}
			else if (step.verb == "command")
			{
				const auto c = _host.find_command(w.front());

				if (!c || !c->command) missed(step, "there is no such command");
				else if (!c->command->enable)
					missed(step,
					       c->command->disabled_reason.empty() ? "it cannot run now" : c->command->disabled_reason);
				else if (!c->command->invoke && c->command->menu)
				{
					if (!_host.open_command_menu(c->command)) missed(step, "the menu did not open");
				}
				else if (const auto result = _host.app().agent_run(*c); !result) missed(step, result.diagnostic);
			}
			else if (step.verb == "wait")
			{
				then_next(std::clamp(core::to_double(w.front()), 0.0, 60.0));
				return;
			}
			else if (step.verb == "settle")
			{
				then_next(0.0, true);
				return;
			}

			then_next();
		}

		core::mcp::tool_result answer(const std::string& ended) const
		{
			core::json::writer json;
			json.object().boolean("ok", _missed.empty() && ended.empty());
			json.integer("steps", static_cast<int64_t>(_next)).integer("of", static_cast<int64_t>(_steps.size()));
			json.key("missed").array();
			for (const auto& m : _missed) json.text(m);
			json.end_array();
			json.key("window").raw(_host.view_json(10));
			json.key("dialogs").raw(_host.dialogs_json());
			json.key("menu").raw(_host.menu_json());
			json.end_object();

			auto text = std::format("Acted out {} of {} steps", _next, _steps.size());
			if (!ended.empty()) text += ". " + ended;
			if (!_missed.empty()) text += ". Nothing to act on for: " + join(_missed, "; ");
			if (const auto view = _host.view_text(0); !view.empty()) text += ". " + view;
			text += _host.dialogs_text() + _host.menu_text();
			return core::mcp::structured_result(std::move(text), json.str(), !_missed.empty());
		}

		ui::agent_host& _host;
		ui::agent_job_ptr _job;
		std::vector<input_step> _steps;
		size_t _next = 0;
		ui::frame_ptr _frame;
		core::pointi _pointer;
		std::vector<std::string> _missed;
		std::vector<held_key> _held;
	};

	// The steps, each checked before any is acted out; why not, where one is not a step.
	std::vector<input_step> read_steps(const ui::agent_host& host, const std::string_view text, std::string& why)
	{
		std::vector<input_step> steps;
		auto number = 0;

		for (const auto raw : core::split(text, false, [](const char c) { return c == '\n'; }))
		{
			++number;
			const auto line = core::trim(raw);
			if (line.empty() || line.starts_with('#')) continue;

			const auto words = split_words(line);

			if (!words || words->empty())
			{
				why = std::format("line {}: a quote is not closed: {}", number, line);
				return {};
			}

			input_step step{core::to_lower((*words)[0]), {words->begin() + 1, words->end()}, std::string(line)};
			const auto& w = step.words;
			const auto& verb = step.verb;
			auto valid = false;

			if (verb == "point" || verb == "drag") valid = !w.empty();
			else if (verb == "click" || verb == "double-click" || verb == "right-click")
				valid = std::ranges::all_of(w, [](const std::string& m) { return m == "ctrl" || m == "shift"; });
			else if (verb == "wheel") valid = !w.empty() && (w[0] == "up" || w[0] == "down");
			else if (verb == "text" || verb == "type" || verb == "press" || verb == "command" || verb == "wait")
				valid = w.size() == 1;
			else if (verb == "settle") valid = w.empty();
			else if (verb == "key" || verb == "key-down" || verb == "key-up" || verb == "hold")
			{
				char32_t key = 0;
				platform::key_state keys;
				valid = w.size() == (verb == "hold" ? 2u : 1u) && ui::parse_key_chord(w[0], key, keys) &&
				        (verb != "hold" || core::to_double(w[1]) > 0.0);
			}

			if (!valid)
			{
				why = std::format("line {}: '{}' is not a step: point, click, double-click, right-click, drag, wheel, "
				                  "type, text, press, key, key-down, key-up, hold, command, wait or settle",
				                  number, line);
				return {};
			}

			// A step reaches the commands command_run does, and is held to the same tiers.
			if (verb == "command")
			{
				if (const auto c = host.find_command(w[0]))
				{
					if (auto refused = host.command_refusal(*c); !refused.empty())
					{
						why = std::format("line {}: {}", number, refused);
						return {};
					}
				}
			}

			steps.push_back(std::move(step));
		}

		if (steps.empty()) why = "There are no steps";
		return steps;
	}
}

void ui::agent_detail::add_input_tool(agent_host& host)
{
	core::mcp::tool t;
	t.name = "ui_input";
	t.title = "Act out input";
	t.description =
		"Acts out steps in the window as a user would, one step a line, each once the window has caught up with the "
		"one before: point <anchor> moves the pointer - at <x> <y> (fractions of the window from its top left), "
		"presentation <x> <y> (fractions of what it shows on another screen), control <id> (an id ui_controls lists) "
		"or button <command> - then click [ctrl] [shift], double-click, "
		"right-click, drag <anchor>, wheel up|down [<notches>], type '<text>' (replacing what the box with the keyboard "
		"holds), text '<text>' (typed where the keyboard is), press '<text>' (typed as key presses, each key held a "
		"moment, Shift with those that need it - for what reads keys rather than text: an emulator, a game), key <key> "
		"(ctrl+s, escape, f2, comma or ,), key-down <key> and key-up <key> (a key held down and let go of), hold <key> "
		"<seconds> (a key held that long), command <name>, wait <seconds> and settle. The pointer and keys are given to "
		"the window as its own input, so they reach what a user's would; the user's own pointer and keyboard are not "
		"used. A key held is let go of as the steps end, however they end. A dialog or menu that opens ends the steps, "
		"and ui_state shows it.";
	t.input_schema = std::format(
		R"({{"type":"object","properties":{{"steps":{{"type":"string","description":"One step a line"}},{}}},"required":["steps"],"additionalProperties":false}})",
		wait_property);
	t.annotations.destructive = true;
	t.handler = [&host](const core::mcp::call_ptr& call)
	{
		if (host.refused_while_modal(call)) return;

		std::string why;
		auto steps = read_steps(host, call->text("steps"), why);

		if (!why.empty())
		{
			call->finish(core::mcp::tool_result::error(std::move(why)));
			return;
		}

		const auto job = host.start_job("ui_input");
		std::make_shared<input_player>(host, job, std::move(steps))->start();
		host.wait(call, job, agent_host::wait_seconds(*call), false);
	};
	host.add(std::move(t), agent_tier::write, true);
}
