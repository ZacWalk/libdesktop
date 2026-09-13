// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Semantic accessibility tree built directly from the UI element tree (shared with agent inspection and
// backing Windows UI Automation and future AT-SPI backends).

#include "libdesktop/ui/accessibility.h"
#include "libdesktop/ui/selectable_text.h"

#include <cmath>

namespace
{
	std::string strip_mnemonic(const std::string_view label)
	{
		return ui::parse_mnemonic(label).text;
	}

	std::string field_label_from(const std::string& before, const std::string& cue)
	{
		if (!cue.empty()) return cue;
		constexpr size_t longest = 80;
		auto label = std::string(core::trim(before));
		if (const auto stop = label.find(". "); stop != std::string::npos) label.resize(stop);
		while (!label.empty() && (label.back() == ':' || label.back() == ' ' || label.back() == '.')) label.pop_back();
		return label.size() <= longest ? label : std::string{};
	}

	int32_t runtime_id_for(const ui::element* const ptr, const int32_t sub_index = 0) noexcept
	{
		// Stable positive 31-bit runtime id derived from the live element pointer (and optional sub-item index).
		const auto raw = reinterpret_cast<uintptr_t>(ptr);
		uint64_t h = (raw ^ (raw >> 17)) * 0x9E3779B97F4A7C15ull;
		h ^= static_cast<uint64_t>(sub_index) * 0x517CC1B727220A95ull;
		const auto id = static_cast<int32_t>((h ^ (h >> 32)) & 0x7FFFFFFFu);
		return id == 0 ? 1 : id;
	}

	struct resolved_entry
	{
		platform::a11y_node node;
		ui::element* element = nullptr;
		ui::command_ptr command;
		int tab_index = -1;
		// Which link of a selectable text the node is; -1 for the text itself and everything else.
		int link = -1;
	};

	core::recti to_screen(const ui::frame& f, const core::recti client_bounds)
	{
		return {f.client_to_screen(client_bounds.top_left()), client_bounds.extent()};
	}

	void walk_element(const ui::frame& owner_frame, ui::element& e, const core::pointi offset, const bool enabled,
	                  std::string& last_text, std::vector<resolved_entry>& out)
	{
		if (!e.is_visible()) return;

		const auto here_enabled = enabled && e.is_enabled();
		const auto client_rect = e.bounds.offset(offset);

		if (e.kind == ui::element_kind::control)
		{
			auto& c = static_cast<ui::control&>(e);
			switch (c.traits.kind)
			{
			case ui::control_kind::button:
			{
				auto& button = static_cast<ui::button&>(c);
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.name = strip_mnemonic(button.text());
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled && button.enabled;
				entry.node.focusable = entry.node.enabled;
				entry.node.focused = button.has_focus();

				if (button.traits.push_button)
				{
					entry.node.role = platform::a11y_role::button;
				}
				else if (button.traits.radio_group >= 0)
				{
					entry.node.role = platform::a11y_role::radio_button;
					entry.node.checkable = true;
					entry.node.checked = button.checked();
					last_text = entry.node.name;
				}
				else
				{
					entry.node.role = platform::a11y_role::checkbox;
					entry.node.checkable = true;
					entry.node.checked = button.checked();
					last_text = entry.node.name;
				}
				out.push_back(std::move(entry));
				break;
			}
			case ui::control_kind::edit:
			{
				auto& edit = static_cast<ui::edit&>(c);
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.role = platform::a11y_role::edit;
				entry.node.name = field_label_from(last_text, edit.cue());
				entry.node.value = edit.text();
				entry.node.has_value = true;
				entry.node.read_only = false;
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled && edit.enabled;
				entry.node.focusable = entry.node.enabled;
				entry.node.focused = edit.has_focus();
				last_text.clear();
				out.push_back(std::move(entry));
				break;
			}
			case ui::control_kind::slider:
			{
				auto& slider = static_cast<ui::slider_control&>(c);
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.role = platform::a11y_role::slider;
				entry.node.name = field_label_from(last_text, {});
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled && slider.enabled;
				entry.node.focusable = entry.node.enabled;
				entry.node.focused = slider.has_focus();
				entry.node.has_range = true;
				entry.node.range_value = static_cast<double>(slider.value());
				entry.node.range_min = static_cast<double>(slider.min_value());
				entry.node.range_max = static_cast<double>(slider.max_value());
				last_text.clear();
				out.push_back(std::move(entry));
				break;
			}
			case ui::control_kind::dropdown:
			{
				auto& dd = static_cast<ui::dropdown_list&>(c);
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.role = platform::a11y_role::combo_box;
				entry.node.name = field_label_from(last_text, {});
				entry.node.value = dd.text();
				entry.node.has_value = true;
				entry.node.read_only = true;
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled && dd.enabled;
				entry.node.focusable = entry.node.enabled;
				entry.node.focused = dd.has_focus();
				last_text.clear();
				out.push_back(std::move(entry));
				break;
			}
			case ui::control_kind::date_time:
			{
				auto& dt = static_cast<ui::date_time_control&>(c);
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.role = platform::a11y_role::edit;
				entry.node.name = field_label_from(last_text, {});
				entry.node.value = dt.text();
				entry.node.has_value = true;
				entry.node.read_only = true;
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled && dt.enabled;
				entry.node.focusable = entry.node.enabled;
				entry.node.focused = dt.has_focus();
				last_text.clear();
				out.push_back(std::move(entry));
				break;
			}
			case ui::control_kind::progress:
			{
				auto& bar = static_cast<ui::progress_bar&>(c);
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.role = platform::a11y_role::progress_bar;
				entry.node.name = field_label_from(last_text, {});
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled && bar.enabled;
				if (const auto frac = bar.value())
				{
					entry.node.has_range = true;
					entry.node.range_min = 0.0;
					entry.node.range_max = 100.0;
					entry.node.range_value = std::clamp(*frac, 0.0, 1.0) * 100.0;
				}
				out.push_back(std::move(entry));
				break;
			}
			case ui::control_kind::toolbar:
			{
				auto& tb = static_cast<ui::toolbar&>(c);
				int32_t idx = 1;
				for (const auto& b : tb.buttons())
				{
					if (!b.visible || b.bounds.is_empty()) continue;
					resolved_entry entry;
					entry.element = &e;
					entry.command = b.command;
					entry.node.id = runtime_id_for(&e, idx++);
					entry.node.role = platform::a11y_role::button;
					entry.node.name = strip_mnemonic(b.text);
					entry.node.screen_bounds = to_screen(owner_frame, b.bounds);
					entry.node.enabled = here_enabled && tb.enabled && b.enabled;
					entry.node.focusable = entry.node.enabled;
					entry.node.checkable = b.command && b.command->checkable;
					entry.node.checked = b.checked;
					out.push_back(std::move(entry));
				}
				break;
			}
			default: break;
			}
		}
		else if (e.element_content() == ui::content_kind::link)
		{
			auto& link = static_cast<ui::link_element&>(e);
			resolved_entry entry;
			entry.element = &e;
			entry.node.id = runtime_id_for(&e);
			entry.node.role = platform::a11y_role::link;
			entry.node.name = strip_mnemonic(link.text());
			entry.node.screen_bounds = to_screen(owner_frame, client_rect);
			entry.node.enabled = here_enabled;
			out.push_back(std::move(entry));
		}
		else if (e.element_content() == ui::content_kind::text)
		{
			const auto& text = static_cast<const ui::text_element_base&>(e);
			if (!text.text().empty())
			{
				last_text = text.text();
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.role = platform::a11y_role::text;
				entry.node.name = text.text();
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled;
				out.push_back(std::move(entry));
			}
		}
		else if (e.element_content() == ui::content_kind::selectable_text)
		{
			// Text to read is read as text, and each address in it is a link of its own, which invoking opens.
			const auto& text = static_cast<const ui::selectable_text&>(e);
			if (!text.text().empty())
			{
				last_text = text.text();
				resolved_entry entry;
				entry.element = &e;
				entry.node.id = runtime_id_for(&e);
				entry.node.role = platform::a11y_role::text;
				entry.node.name = text.text();
				entry.node.screen_bounds = to_screen(owner_frame, client_rect);
				entry.node.enabled = here_enabled;
				out.push_back(std::move(entry));
			}

			const auto links = text.link_bounds();
			for (size_t i = 0; i < links.size(); ++i)
			{
				if (links[i].is_empty()) continue;
				resolved_entry entry;
				entry.element = &e;
				entry.link = static_cast<int>(i);
				entry.node.id = runtime_id_for(&e, static_cast<int32_t>(i) + 1);
				entry.node.role = platform::a11y_role::link;
				entry.node.name = text.links()[i].url;
				entry.node.screen_bounds = to_screen(owner_frame, links[i].offset(offset));
				entry.node.enabled = here_enabled;
				out.push_back(std::move(entry));
			}
		}

		const auto below = offset + e.children_offset();
		e.visit_children([&](ui::element& child)
		{ walk_element(owner_frame, child, below, here_enabled, last_text, out); });
	}

	std::vector<resolved_entry> resolve_entries(const ui::frame& owner_frame, ui::frame_host& host)
	{
		std::vector<resolved_entry> entries;
		std::string last_text;
		host.visit_elements([&](ui::element& root, const core::pointi offset)
		{ walk_element(owner_frame, root, offset, true, last_text, entries); });
		return entries;
	}
}

std::vector<platform::a11y_node> ui::accessibility_tree::collect(const frame& owner_frame, frame_host& host)
{
	auto entries = resolve_entries(owner_frame, host);
	std::vector<platform::a11y_node> result;
	result.reserve(entries.size());
	for (auto& e : entries) result.push_back(std::move(e.node));
	return result;
}

int32_t ui::accessibility_tree::focused_id(const frame& owner_frame, frame_host& host)
{
	for (const auto& entry : resolve_entries(owner_frame, host))
	{
		if (entry.node.focused) return entry.node.id;
	}
	return 0;
}

int32_t ui::accessibility_tree::hit_test(const frame& owner_frame, frame_host& host, const core::pointi screen_point)
{
	const auto entries = resolve_entries(owner_frame, host);
	// Reverse order so children / topmost controls win over containers.
	for (auto it = entries.rbegin(); it != entries.rend(); ++it)
	{
		if (it->node.screen_bounds.contains(screen_point)) return it->node.id;
	}
	return 0;
}

bool ui::accessibility_tree::invoke(const frame& owner_frame, frame_host& host, const int32_t id)
{
	for (const auto& entry : resolve_entries(owner_frame, host))
	{
		if (entry.node.id != id || !entry.node.enabled) continue;
		if (entry.command) return static_cast<bool>(ui::run_command(entry.command));
		if (entry.element && entry.element->kind == ui::element_kind::control &&
		    static_cast<ui::control*>(entry.element)->traits.kind == ui::control_kind::button)
		{
			static_cast<ui::button*>(entry.element)->click();
			return true;
		}
		if (entry.element && entry.element->element_content() == ui::content_kind::link)
		{
			entry.element->dispatch_event({ui::element_event_type::invoke, host.as_element_host()});
			return true;
		}
		if (entry.element && entry.link >= 0 && entry.element->element_content() == ui::content_kind::selectable_text)
		{
			static_cast<const ui::selectable_text*>(entry.element)->open_link(static_cast<size_t>(entry.link));
			return true;
		}
		return false;
	}
	return false;
}

bool ui::accessibility_tree::set_focus(const frame& owner_frame, frame_host& host, const int32_t id)
{
	for (const auto& entry : resolve_entries(owner_frame, host))
	{
		if (entry.node.id != id || !entry.node.enabled) continue;
		if (entry.element && entry.element->kind == ui::element_kind::control)
		{
			static_cast<ui::control*>(entry.element)->focus();
			return true;
		}
		return false;
	}
	return false;
}

bool ui::accessibility_tree::set_value(const frame& owner_frame, frame_host& host, const int32_t id,
                                       const std::string_view value)
{
	for (const auto& entry : resolve_entries(owner_frame, host))
	{
		if (entry.node.id != id || !entry.node.enabled) continue;
		if (entry.element && entry.element->kind == ui::element_kind::control &&
		    static_cast<ui::control*>(entry.element)->traits.kind == ui::control_kind::edit)
		{
			static_cast<ui::edit*>(entry.element)->text(value);
			return true;
		}
		return false;
	}
	return false;
}

bool ui::accessibility_tree::set_range_value(const frame& owner_frame, frame_host& host, const int32_t id,
                                             const double value)
{
	for (const auto& entry : resolve_entries(owner_frame, host))
	{
		if (entry.node.id != id || !entry.node.enabled) continue;
		if (entry.element && entry.element->kind == ui::element_kind::control &&
		    static_cast<ui::control*>(entry.element)->traits.kind == ui::control_kind::slider)
		{
			auto* const sl = static_cast<ui::slider_control*>(entry.element);
			sl->value(std::clamp(core::round(value), sl->min_value(), sl->max_value()));
			return true;
		}
		return false;
	}
	return false;
}
