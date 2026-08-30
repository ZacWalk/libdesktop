// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The message boxes and choices a layer above supplies, and SDL's where it supplies none.

#include "libdesktop/platform.h"
#include "../agent.h"

#include <SDL3/SDL.h>

#include <mutex>

namespace
{
	std::mutex message_boxes_mutex;
	std::shared_ptr<const platform::message_boxes> installed_message_boxes;

	// A prompt in progress holds the message boxes it began with, whatever is installed after.
	std::shared_ptr<const platform::message_boxes> current_message_boxes()
	{
		const std::scoped_lock lock(message_boxes_mutex);
		return installed_message_boxes;
	}

	SDL_Window* native_owner(platform::window* owner)
	{
		if (!owner) return nullptr;
		const auto handle = owner->native_handle();
		if (const auto value = std::any_cast<SDL_Window*>(&handle)) return *value;
		return nullptr;
	}

	SDL_MessageBoxFlags message_box_flags(const platform::message_box_icon icon)
	{
		switch (icon)
		{
		case platform::message_box_icon::info: return SDL_MESSAGEBOX_INFORMATION;
		case platform::message_box_icon::warning: return SDL_MESSAGEBOX_WARNING;
		case platform::message_box_icon::error: return SDL_MESSAGEBOX_ERROR;
		case platform::message_box_icon::none: return 0;
		case platform::message_box_icon::question: return SDL_MESSAGEBOX_INFORMATION;
		}
		return 0;
	}

	void add_button(std::vector<SDL_MessageBoxButtonData>& buttons, std::vector<std::string>& labels, const int id,
	                const std::string_view text, const SDL_MessageBoxButtonFlags flags = 0)
	{
		labels.emplace_back(text);
		buttons.push_back({flags, id, labels.back().c_str()});
	}

	platform::message_box_result result_for_id(const int id)
	{
		switch (id)
		{
		case 1: return platform::message_box_result::ok;
		case 2: return platform::message_box_result::cancel;
		case 3: return platform::message_box_result::yes;
		case 4: return platform::message_box_result::no;
		case 5: return platform::message_box_result::retry;
		default: return platform::message_box_result::none;
		}
	}
}

platform::message_box_result platform::message_box(platform::window* owner, const std::string_view text,
                                                   const std::string_view title, const message_box_style style)
{
	if (detail::agent_skips("a message box")) return message_box_result::none;
	if (const auto boxes = current_message_boxes(); boxes && boxes->message_box)
		return boxes->message_box(owner, text, title, style);
	std::vector<SDL_MessageBoxButtonData> buttons;
	std::vector<std::string> labels;
	buttons.reserve(3);
	labels.reserve(3);
	switch (style.buttons)
	{
	case message_box_buttons::ok: add_button(buttons, labels, 1, "OK", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT); break;
	case message_box_buttons::ok_cancel:
		add_button(buttons, labels, 1, "OK", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT);
		add_button(buttons, labels, 2, "Cancel", SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);
		break;
	case message_box_buttons::yes_no:
		add_button(buttons, labels, 3, "Yes", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT);
		add_button(buttons, labels, 4, "No", 0);
		break;
	case message_box_buttons::yes_no_cancel:
		add_button(buttons, labels, 3, "Yes", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT);
		add_button(buttons, labels, 4, "No", 0);
		add_button(buttons, labels, 2, "Cancel", SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);
		break;
	case message_box_buttons::retry_cancel:
		add_button(buttons, labels, 5, "Retry", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT);
		add_button(buttons, labels, 2, "Cancel", SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);
		break;
	}
	const std::string title_text(title);
	const std::string message_text(text);
	const SDL_MessageBoxData data{message_box_flags(style.icon),
	                              native_owner(owner),
	                              title_text.c_str(),
	                              message_text.c_str(),
	                              static_cast<int>(buttons.size()),
	                              buttons.data(),
	                              nullptr};
	int selected = 0;
	if (!SDL_ShowMessageBox(&data, &selected)) return message_box_result::none;
	return result_for_id(selected);
}

int platform::show_choice(platform::window* owner, const choice_definition& definition)
{
	if (detail::agent_skips("a choice")) return 0;
	if (definition.buttons.empty()) return 0;
	if (const auto boxes = current_message_boxes(); boxes && boxes->show_choice)
		return boxes->show_choice(owner, definition);
	std::vector<SDL_MessageBoxButtonData> buttons;
	std::vector<std::string> labels;
	buttons.reserve(definition.buttons.size());
	labels.reserve(definition.buttons.size());
	for (const auto& [id, label] : definition.buttons)
	{
		const auto flags = id == definition.default_id ? SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT : 0;
		add_button(buttons, labels, id, label, flags);
	}
	std::string message = definition.heading;
	if (!definition.message.empty())
	{
		if (!message.empty()) message += "\n\n";
		message += definition.message;
	}
	const SDL_MessageBoxData data{definition.warning ? SDL_MESSAGEBOX_WARNING : SDL_MESSAGEBOX_INFORMATION,
	                              native_owner(owner),
	                              definition.title.c_str(),
	                              message.c_str(),
	                              static_cast<int>(buttons.size()),
	                              buttons.data(),
	                              nullptr};
	int selected = 0;
	return SDL_ShowMessageBox(&data, &selected) ? selected : 0;
}

void platform::set_message_boxes(message_boxes boxes)
{
	auto value = boxes.message_box || boxes.show_choice ? std::make_shared<const message_boxes>(std::move(boxes))
	                                                    : nullptr;
	const std::scoped_lock lock(message_boxes_mutex);
	installed_message_boxes = std::move(value);
}
