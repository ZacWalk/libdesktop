// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Headless tests for ui::accessibility_tree: semantic roles, mnemonic-free labels, values,
// toggle/range state, focus, hit-testing, and assistive-technology action dispatch.

#include "libdesktop/ui/accessibility.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/selectable_text.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

using namespace std::literals;

namespace
{
	struct a11y_host final : ui::frame_host
	{
		ui::element* root = nullptr;
		ui::control* focused = nullptr;

		void on_window_layout(render::measure_context& mc, const core::sizei extent, bool) override
		{
			if (root) root->layout(mc, core::recti(extent));
		}

		void on_window_paint(render::draw_context&) override {}

		void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override
		{
			if (root) visit(*root, {});
		}
	};

	struct offset_frame final : ui::null_frame
	{
		core::pointi origin{100, 200};

		core::pointi client_to_screen(const core::pointi loc) const override { return loc + origin; }
		core::pointi screen_to_client(const core::pointi loc) const override { return loc - origin; }
	};

	void should_collect_semantic_accessibility_tree_and_dispatch_actions()
	{
		int clicked = 0;
		bool checked = false;

		ui::button* chk = nullptr;
		ui::edit* name_edit = nullptr;
		ui::slider_control* volume = nullptr;
		ui::dropdown_list* choice = nullptr;
		ui::progress_bar* bar = nullptr;
		ui::button* ok = nullptr;

		auto content = ui::column({.gap = 8, .padding = 12}, ui::label("User name:"),
		                          ui::bind(name_edit, ui::text_input("Alice")),
		                          ui::bind(chk, ui::checkbox("&Show hidden", false,
		                                                     [&checked](const bool on) { checked = on; })),
		                          ui::label("Volume"), ui::bind(volume, ui::slider(25, 0, 100)), ui::label("Size"),
		                          ui::bind(choice, ui::dropdown({"Small", "Medium", "Large"}, 1)),
		                          ui::bind(bar, ui::progress(0.5)), ui::bind(ok, ui::push_button("&OK", [&clicked] {
			++clicked;
		}, ui::button_role::primary)));

		ui::test::fake_window win(*content, {400, 400});
		a11y_host host;
		host.root = content.get();
		offset_frame frame;

		const auto nodes = ui::accessibility_tree::collect(frame, host);

		const auto find_role = [&](const platform::a11y_role role) -> const platform::a11y_node*
		{
			for (const auto& n : nodes)
				if (n.role == role) return &n;
			return nullptr;
		};

		const auto* const btn_node = find_role(platform::a11y_role::button);
		const auto* const chk_node = find_role(platform::a11y_role::checkbox);
		const auto* const edit_node = find_role(platform::a11y_role::edit);
		const auto* const slider_node = find_role(platform::a11y_role::slider);
		const auto* const combo_node = find_role(platform::a11y_role::combo_box);
		const auto* const prog_node = find_role(platform::a11y_role::progress_bar);

		assert_equal(true, btn_node != nullptr, "push button node exposed");
		assert_equal("OK"s, btn_node->name, "button mnemonic stripped");
		assert_equal(true, btn_node->screen_bounds.left >= 100 && btn_node->screen_bounds.top >= 200,
		             "screen bounds mapped through frame origin");

		assert_equal(true, chk_node != nullptr, "checkbox node exposed");
		assert_equal("Show hidden"s, chk_node->name, "checkbox mnemonic stripped");
		assert_equal(true, chk_node->checkable && !chk_node->checked, "checkbox initial toggle state");

		assert_equal(true, edit_node != nullptr, "edit node exposed");
		assert_equal("User name"s, edit_node->name, "edit inherits preceding label");
		assert_equal("Alice"s, edit_node->value, "edit exposes text value");

		assert_equal(true, slider_node != nullptr, "slider node exposed");
		assert_equal(true, slider_node->has_range, "slider exposes range");
		assert_equal(25.0, slider_node->range_value, "slider initial value");
		assert_equal(0.0, slider_node->range_min, "slider min");
		assert_equal(100.0, slider_node->range_max, "slider max");

		assert_equal(true, combo_node != nullptr, "dropdown exposed as combo_box");
		assert_equal("Medium"s, combo_node->value, "dropdown exposes selected item");

		assert_equal(true, prog_node != nullptr && prog_node->has_range, "progress bar exposed");
		assert_equal(50.0, prog_node->range_value, "progress bar percentage");

		// Hit test on screen coordinates
		const auto hit = ui::accessibility_tree::hit_test(frame, host, btn_node->screen_bounds.center());
		assert_equal(btn_node->id, hit, "hit_test resolves button by screen coordinates");

		// Actions: invoke button, toggle checkbox, set edit value, set slider range value
		assert_equal(true, ui::accessibility_tree::invoke(frame, host, btn_node->id), "invoke push button");
		assert_equal(1, clicked, "push button handler ran");

		assert_equal(true, ui::accessibility_tree::invoke(frame, host, chk_node->id), "toggle checkbox");
		assert_equal(true, chk->checked() && checked, "checkbox toggled on");

		assert_equal(true, ui::accessibility_tree::set_value(frame, host, edit_node->id, "Bob"), "set edit value");
		assert_equal("Bob"s, name_edit->text(), "edit text updated");

		assert_equal(true, ui::accessibility_tree::set_range_value(frame, host, slider_node->id, 72.0),
		             "set slider range value");
		assert_equal(72, volume->value(), "slider value updated");
	}

	// Text to read is read by a screen reader as text, and each address in it is a link it can open.
	void should_expose_selectable_text_and_its_links()
	{
		ui::selectable_text text("Trailer at https://example.com/heat now");
		std::vector<std::string> opened;
		text.open_links_with([&opened](const std::string_view url) { opened.emplace_back(url); });
		ui::test::fake_measure_context mc;
		text.layout(mc, {0, 0, 400, text.measure(mc, 400).cy});

		a11y_host host;
		host.root = &text;
		offset_frame frame;
		const auto nodes = ui::accessibility_tree::collect(frame, host);

		const auto* text_node = static_cast<const platform::a11y_node*>(nullptr);
		const auto* link_node = static_cast<const platform::a11y_node*>(nullptr);
		for (const auto& n : nodes)
		{
			if (n.role == platform::a11y_role::text) text_node = &n;
			if (n.role == platform::a11y_role::link) link_node = &n;
		}

		assert_equal(true, text_node && text_node->name == "Trailer at https://example.com/heat now",
		             "the text is read whole");
		assert_equal(true, link_node && link_node->name == "https://example.com/heat", "its address is a link");
		if (!link_node) return;
		assert_equal(link_node->id, ui::accessibility_tree::hit_test(frame, host, link_node->screen_bounds.center()),
		             "the link is found where it is drawn, over the text");
		assert_equal(true, ui::accessibility_tree::invoke(frame, host, link_node->id), "invoking the link");
		assert_equal(true, opened == std::vector<std::string>{"https://example.com/heat"}, "opens its address");
	}
}

void register_ui_accessibility_tests(test_registry& tests)
{
	tests.add("Should collect semantic accessibility tree and dispatch actions"s,
	          should_collect_semantic_accessibility_tree_and_dispatch_actions);
	tests.add("Should expose selectable text and its links"s, should_expose_selectable_text_and_its_links);
}
