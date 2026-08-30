// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A whole application composed with compose.h - columns and rows of text and controls, a tab view, a drop-down
// list, a slider moving a progress bar - and no drawing code of its own, with the agent mode every shell has: -mcp
// serves its window to an agent over MCP, and -tool: calls one tool. With --offscreen it draws without showing and
// ends once it is up, which is how its test runs it.

#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/shell.h"

namespace
{
	class hello final : public ui::shell
	{
	public:
		hello() : shell({.title = "Hello", .client_size = {560, 420}}) {}

		bool parse_command_line(const std::string_view command_line) override
		{
			_check = command_line.find("--offscreen") != std::string_view::npos;
			initial_options().offscreen = _check;
			return serve_agent(command_line);
		}

		ui::element_ptr make_content() override
		{
			_greeting = ui::heading("Hello, World");
			const auto name = ui::text_input("World", [this](const std::string& typed) { greet(typed); });

			return ui::column({.gap = 12, .padding = 16}, _greeting,
			                  ui::row({.gap = 8}, ui::label("Name"), ui::grow(name)),
			                  ui::grow(ui::tabs({{"General", general()}, {"Appearance", appearance()}})),
			                  ui::row({.justify = ui::flex_justify::end, .gap = 8},
			                          ui::push_button("Close", [this] { quit(0); }, ui::button_role::primary)));
		}

		bool start(std::string_view /*command_line*/) override
		{
			// Offscreen, it has shown that it starts, and ends once the window's first events are handled.
			if (_check) platform::run_ui([this] { quit(content_bounds().is_empty() ? 1 : 0); });
			return true;
		}

	private:
		bool _check = false;
		std::shared_ptr<ui::text_element> _greeting;
		ui::progress_bar_ptr _done;

		void greet(const std::string& name)
		{
			_greeting->text("Hello, " + (name.empty() ? std::string("World") : name));
			// Text is measured as the tree is laid out, so a longer greeting asks for a layout.
			invalidate(ui::host_invalid::layout | ui::host_invalid::redraw);
		}

		ui::element_ptr general()
		{
			return ui::column({.gap = 8, .padding = 12}, ui::checkbox("Show hidden files", false),
			                  ui::text("Ctrl+Tab and Ctrl+Shift+Tab move between the pages, and the arrows along the "
			                           "tabs while they have the keyboard."),
			                  ui::row({.gap = 8}, ui::label("Size"),
			                          ui::radio_group({"Small", "Medium", "Large"}, 1, {}, ui::flex_direction::row)));
		}

		ui::element_ptr appearance()
		{
			_done = ui::progress(0.3);
			const auto done = ui::slider(30, 0, 100,
			                             [this](const int percent, bool) { _done->value(percent / 100.0); });

			return ui::column({.gap = 8, .padding = 12},
			                  ui::row({.gap = 8}, ui::label("Theme"), ui::dropdown({"System", "Light", "Dark"})),
			                  ui::row({.gap = 8}, ui::label("Done"), ui::grow(done)), _done);
		}
	};
}

int main(const int argc, char** argv)
{
	return ui::run<hello>("LibDesktop-Hello", argc, argv);
}
