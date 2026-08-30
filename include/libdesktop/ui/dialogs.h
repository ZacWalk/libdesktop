// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn dialogs - the form, the message box and the choice - shown over a frame, the same on every
// platform and in the palette's colours, which platform's own calls reach only where the system has none; and the
// dialogs showing now, for whoever works them from outside.

#pragma once

#include "libdesktop/ui.h"

namespace ui
{
	// The form platform::show_modal_dialog describes, drawn over parent, which takes no input until it closes: each
	// field's value by id where the user accepted, and nullopt where they cancelled or there was no window to show it
	// over.
	std::optional<std::map<uint32_t, platform::modal_value>> show_modal_dialog(const frame_ptr& parent,
	                                                                           platform::modal_definition definition);

	// platform's message box and choice, drawn over parent. A message box has the system's buttons in its order, the
	// first the default, and Escape answers the last - Cancel, or else OK or No. A choice has its own buttons, the
	// default the one it names, an information icon or a warning, and Escape answers 0. Each answers as unavailable -
	// none, 0 - where there was no window to show it over.
	platform::message_box_result show_message_box(const frame_ptr& parent, std::string_view text,
	                                              std::string_view title, platform::message_box_style style = {});
	int show_choice(const frame_ptr& parent, const platform::choice_definition& definition);

	// A drawn dialog showing now - a form, a question, a file picker: its window, its title and message, and its host,
	// whose elements (frame_host::visit_elements) hold its controls in the order Tab visits them.
	struct shown_dialog
	{
		dialog_frame_ptr frame;
		std::string title;
		std::string message;
		std::weak_ptr<frame_host> host;
	};

	// The drawn dialogs showing now, the one in front last. On the UI thread.
	std::vector<shown_dialog> shown_dialogs();
}
