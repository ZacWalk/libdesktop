// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Boxes with completions with no window: routing by prefix, the editing session, the results list, the box
// over a scheduler the test drives - answers a newer keystroke overtook, previewing, accepting and choosing, the keys
// it claims and those it leaves to the application, the end of a session, and its results drawn onto a picture of a
// window that makes no popups - and the breadcrumbs.

#include "libdesktop/ui.h"
#include "libdesktop/ui/breadcrumbs.h"
#include "libdesktop/ui/completion_box.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

using namespace std::literals;

namespace
{
	// Queues work the way a message loop would, so a test chooses when a worker's answer arrives
	struct manual_executor
	{
		std::vector<core::move_only_function<void()>> background;
		std::vector<core::move_only_function<void()>> foreground;

		platform::executor executor()
		{
			return {[this](core::move_only_function<void()> task)
			{
				background.push_back(std::move(task));
				return true;
			}, [this](core::move_only_function<void()> task)
			{
				foreground.push_back(std::move(task));
				return true;
			}};
		}

		void run()
		{
			for (int round = 0; round < 8 && !(background.empty() && foreground.empty()); ++round)
			{
				for (auto& task : std::exchange(background, {})) task();
				for (auto& task : std::exchange(foreground, {})) task();
			}
		}
	};

	// Answers with an item for each of its words that starts with what was typed
	class word_provider final : public ui::completion_provider
	{
	public:
		std::vector<std::string> words;
		std::vector<std::string> asked;
		std::vector<std::string> committed;

		explicit word_provider(std::vector<std::string> w) : words(std::move(w)) {}

		ui::completion_job prepare(const ui::completion_query& q) override
		{
			asked.push_back(q.full_text());
			return [q, words = words]
			{
				ui::completion_results results;
				for (const auto& w : words)
				{
					if (!w.starts_with(q.text)) continue;
					ui::completion_item item;
					item.text = w;
					item.edit_text = q.prefix + w;
					results.items.push_back(std::move(item));
				}
				return results;
			};
		}

		void commit(const ui::completion_query& q, const ui::completion_item* item) override
		{
			committed.push_back(item ? "item:" + item->text : "text:" + q.full_text());
		}
	};

	void should_route_completions_by_the_longest_prefix()
	{
		auto files = std::make_shared<word_provider>(std::vector<std::string>{"app.cpp"});
		auto commands = std::make_shared<word_provider>(std::vector<std::string>{"Build"});
		auto both = std::make_shared<word_provider>(std::vector<std::string>{"both"});
		ui::completion_router router;
		router.default_route("Go to File", files);
		router.add(">", "Commands", commands);
		router.add(">>", "Both", both);

		ui::completion_query q;
		assert_equal(true, router.route_of(">Bu", q) && q.prefix == ">" && q.text == "Bu", "'>' chooses the commands");
		assert_equal(true, router.route_of(">>b", q) && q.prefix == ">>", "the longest prefix wins");
		assert_equal(true, router.route_of("app", q) && q.prefix.empty() && q.text == "app",
		             "no prefix is the default");

		ui::completion_query asked;
		asked.text = ">Bu";
		const auto results = router.prepare(asked)();
		assert_equal(1, static_cast<int>(results.items.size()), "the commands answered");
		assert_equal_strict(">Build", results.items.front().edit_text, "with their prefix kept");
		assert_equal_strict(">Bu", commands->asked.back(), "asked with the prefix taken off");

		asked.text = "?";
		const auto help = router.prepare(asked)();
		assert_equal(4, static_cast<int>(help.items.size()), "'?' lists the default, each prefix and itself");
		assert_equal(true, help.items[1].accept_on_enter && help.items[1].edit_text == ">",
		             "choosing one puts it in the box");

		ui::completion_query commit;
		commit.text = ">Build";
		router.commit(commit, nullptr);
		assert_equal_strict("text:>Build", commands->committed.back(), "Enter goes where the text routes");
	}

	void should_keep_the_draft_through_previews()
	{
		ui::completion_session session;
		session.begin("committed");
		session.typed("dra");
		session.preview();
		assert_equal(true, session.is_previewing(), "the arrows preview");
		assert_equal_strict("dra", session.typed_text(), "without changing the draft");

		auto outcome = session.escape();
		assert_equal(true, outcome.set_edit_text && outcome.edit_text == "dra" && !outcome.close_popup,
		             "the first Escape goes back to the draft");
		outcome = session.escape();
		assert_equal(true, outcome.close_popup && outcome.edit_text == "committed",
		             "the second to where editing began");

		session.begin("x");
		session.typed("dr");
		session.preview();
		outcome = session.end();
		assert_equal(true, outcome.set_edit_text && outcome.edit_text == "dr", "leaving the box restores the draft");

		session.begin("");
		outcome = session.accept(true, "draft.cpp");
		assert_equal(true, outcome.refresh_completions && session.typed_text() == "draft.cpp",
		             "Tab accepts into the draft");
		assert_equal_strict("sel", session.commit(true, "sel", "visible"), "Enter takes the selection");
		assert_equal_strict("visible", session.commit(false, "", "visible"), "or what the box says");
	}

	void should_step_page_and_hit_completion_rows()
	{
		ui::completion_list::options o;
		o.rows_shown = 3;
		ui::completion_list list(o);
		ui::completion_results r;
		for (int i = 0; i < 5; ++i)
		{
			ui::completion_item item;
			item.text = std::format("row {}", i);
			item.section = i < 2 ? "recent" : "files";
			r.items.push_back(std::move(item));
		}
		list.show(r);
		assert_equal(0, list.selected(), "the first row is selected");

		list.step(-1);
		assert_equal(4, list.selected(), "Up from the first wraps to the last");
		assert_equal(2, list.top(), "which scrolls into view");
		list.step(1);
		assert_equal(0, list.selected(), "Down from the last wraps to the first");
		list.page(1);
		assert_equal(2, list.selected(), "a page is the rows shown but one");
		list.page(5);
		assert_equal(4, list.selected(), "and stops at the end");

		ui::test::fake_measure_context mc;
		list.layout(mc, {0, 0, 300, list.height(mc)});
		const auto row = list.row_height(mc);
		assert_equal(3 * row + 2, list.height(mc), "three rows and a border");
		assert_equal(list.top() + 1, list.row_at({10, 1 + row + row / 2}), "the second row shown is hit");
		assert_equal(-1, list.row_at({10, 400}), "nothing below the rows");

		list.show({});
		assert_equal(-1, list.selected(), "no rows, no selection");
		assert_equal(row + 2, list.height(mc), "but a row for the message");
	}

	void should_drop_completions_a_newer_keystroke_overtook()
	{
		manual_executor executor;
		auto provider = std::make_shared<word_provider>(std::vector<std::string>{"apple", "apricot", "banana"});
		const auto box = ui::completion_box::make({}, {}, executor.executor());

		box->begin(provider, "", false);
		box->typed("a");
		box->typed("ap");
		box->typed("apr");
		assert_equal(4, static_cast<int>(executor.background.size()), "beginning and every keystroke asked");
		executor.run();
		assert_equal(1, static_cast<int>(box->list()->size()), "only the newest answer is shown");
		assert_equal_strict("apricot", box->list()->items().front().text, "the one for what was typed last");
	}

	void should_preview_accept_and_commit_completions()
	{
		manual_executor executor;
		std::vector<ui::completion_box::end_reason> ended;
		auto provider = std::make_shared<word_provider>(std::vector<std::string>{"apple", "apricot"});
		const auto box = ui::completion_box::make({},
		                                          {[&](const ui::completion_box::end_reason r) { ended.push_back(r); }},
		                                          executor.executor());

		box->begin(provider, "", false);
		box->typed("ap");
		executor.run();
		assert_equal(2, static_cast<int>(box->list()->size()), "two answers");

		box->key(platform::key::down, {});
		assert_equal_strict("apricot", box->text(), "Down previews the next in the box");
		assert_equal_strict("ap", box->session().typed_text(), "and keeps the draft");
		box->key(platform::key::escape, {});
		assert_equal_strict("ap", box->text(), "Escape puts the draft back");
		assert_equal(true, box->active(), "and leaves the box open");

		box->key(platform::key::down, {});
		box->key(platform::key::tab, {});
		assert_equal_strict("apricot", box->session().typed_text(), "Tab accepts it into the draft");
		executor.run();
		assert_equal(1, static_cast<int>(box->list()->size()), "and asks again");

		box->key(platform::key::enter, {});
		assert_equal(false, box->active(), "Enter closes the box");
		assert_equal(1, static_cast<int>(ended.size()), "and says so");
		assert_equal(true, ended.front() == ui::completion_box::end_reason::committed, "as a choice");
		assert_equal_strict("item:apricot", provider->committed.back(), "the provider acts on the item");
	}

	// The keys that work the results are the box's before the application's while a session is under way; the rest
	// are the edit's, and what it has no use for goes on to the application
	void should_claim_the_keys_that_work_completions()
	{
		manual_executor executor;
		auto provider = std::make_shared<word_provider>(std::vector<std::string>{"apple"});
		const auto box = ui::completion_box::make({}, {}, executor.executor());
		platform::key_state control;
		control.control = true;

		assert_equal(false, box->claims_key(platform::key::escape, {}), "no session, no claim");
		box->begin(provider, "", false);
		for (const auto key :
		     {platform::key::escape, platform::key::enter, platform::key::up, platform::key::down, platform::key::tab})
			assert_equal(true, box->claims_key(key, {}), std::format("key {} is claimed", static_cast<int>(key)));
		assert_equal(false, box->claims_key(platform::key::p, control), "a shortcut is not");
		assert_equal(false, box->key(platform::key::p, control), "nor taken");
		assert_equal(true, box->edit()->traits.forwards_unhandled_keys, "so the edit passes it on to the application");
		assert_equal(true, box->edit()->claims_key(platform::key::down, {}), "the edit claims what the box does");
	}

	// A box with a default provider needs no begin: the keyboard arriving, typing, and the keys that work results each
	// begin a session with it
	void should_begin_with_the_default_provider()
	{
		manual_executor executor;
		std::vector<ui::completion_box::end_reason> ended;
		auto provider = std::make_shared<word_provider>(std::vector<std::string>{"apple", "apricot"});
		const auto box = ui::completion_box::make({},
		                                          {[&](const ui::completion_box::end_reason r) { ended.push_back(r); }},
		                                          executor.executor());
		box->default_provider(provider);

		assert_equal(true, box->claims_key(platform::key::enter, {}) && box->claims_key(platform::key::escape, {}),
		             "with no session, Enter and Escape are the box's");
		assert_equal(false, box->claims_key(platform::key::tab, {}), "but Tab moves on");

		box->focus_changed(true);
		executor.run();
		assert_equal(true, box->active() && box->list()->size() == 2, "the keyboard arriving begins a session");
		box->key(platform::key::escape, {});
		assert_equal(false, box->active(), "which Escape ends");

		box->edit()->text("apr");
		box->typed("apr");
		executor.run();
		assert_equal(true, box->active() && box->list()->size() == 1, "typing begins another");
		box->cancel();

		assert_equal(true, box->key(platform::key::down, {}) && box->active(), "Down begins one and asks");
		executor.run();
		assert_equal(1, static_cast<int>(box->list()->size()), "for what the box says");
		box->cancel();

		box->key(platform::key::enter, {});
		assert_equal(false, box->active(), "Enter with no session chooses at once");
		assert_equal_strict("text:apr", provider->committed.back(), "what the box says");
		assert_equal(true, ended.back() == ui::completion_box::end_reason::committed, "as a choice");
	}

	void should_end_completion_when_the_keyboard_leaves()
	{
		manual_executor executor;
		std::vector<ui::completion_box::end_reason> ended;
		auto provider = std::make_shared<word_provider>(std::vector<std::string>{"apple", "apricot"});
		const auto box = ui::completion_box::make({},
		                                          {[&](const ui::completion_box::end_reason r) { ended.push_back(r); }},
		                                          executor.executor());

		box->begin(provider, "", false);
		box->typed("ap");
		executor.run();
		box->key(platform::key::down, {});
		box->focus_changed(false);
		assert_equal(true,
		             !box->active() && ended.size() == 1 && ended.front() == ui::completion_box::end_reason::focus_lost,
		             "losing the keyboard ends the session");
		assert_equal_strict("ap", box->text(), "with the draft put back over the preview");

		box->begin(provider, "", false);
		box->typed("a");
		box->cancel();
		executor.run();
		assert_equal(true, box->list()->size() == 0 && !box->popup()->visible(),
		             "an answer after the end shows nothing");
	}

	void should_run_a_completions_action_after_closing()
	{
		manual_executor executor;
		bool closed_first = false;
		bool ran = false;
		std::unique_ptr<ui::completion_box> box;

		class action_provider final : public ui::completion_provider
		{
		public:
			std::function<void()> action;
			ui::completion_job prepare(const ui::completion_query&) override
			{
				return [action = action]
				{
					ui::completion_results r;
					ui::completion_item item;
					item.text = "act";
					item.action = action;
					r.items.push_back(std::move(item));
					return r;
				};
			}
		};

		const auto provider = std::make_shared<action_provider>();
		provider->action = [&]
		{
			closed_first = box && !box->active();
			ran = true;
		};
		box = ui::completion_box::make({}, {}, executor.executor());
		box->begin(provider, "", false);
		executor.run();
		box->choose(0);
		assert_equal(true, ran && closed_first, "a click runs the action once the box has closed");
	}

	// A test window makes no popups.
	void should_draw_completions_where_no_popup_shows_them()
	{
		manual_executor executor;
		auto provider = std::make_shared<word_provider>(std::vector<std::string>{"apple", "apricot"});
		const auto box = ui::completion_box::make({}, {}, executor.executor());
		ui::test::fake_window window(*box->edit(), {400, 30});

		constexpr uint32_t blank = 0xFF204060;
		const auto picture = std::make_shared<core::surface>();
		picture->alloc(core::sizei{600, 300}, core::pixel_format::bgra8);
		for (auto y = 0; y < 300; ++y) std::fill_n(reinterpret_cast<uint32_t*>(picture->pixels_line(y)), 600, blank);
		const auto pixel = [&](const int x, const int y)
		{
			return reinterpret_cast<const uint32_t*>(picture->pixels_line(y))[x];
		};

		box->begin(provider, "ap", false);
		assert_equal(false, box->draw_results(picture), "nothing to draw before the results come");
		executor.run();
		assert_equal(false, box->popup()->visible(), "the window gave the results no popup");
		assert_equal(true, box->draw_results(picture), "so they are drawn onto its picture");
		assert_equal(true, pixel(200, 33) != blank, "under the box");
		assert_equal(true, pixel(300, 10) == blank && pixel(200, 290) == blank && pixel(550, 50) == blank,
		             "centred on it, and nowhere else");

		box->cancel();
		assert_equal(false, box->draw_results(picture), "and not once the box has closed");
	}

	void should_lay_out_breadcrumbs_and_hand_presses_back()
	{
		std::vector<size_t> pressed;
		int edits = 0;
		const auto crumbs = std::make_unique<ui::breadcrumbs>(
			ui::breadcrumbs::events{[&](const size_t i, core::recti) { pressed.push_back(i); }, [&] { ++edits; }});
		crumbs->crumbs({{"apps"}, {"web"}, {"src"}, {"app.cpp"}});

		ui::test::fake_window window(*crumbs, {400, 24});
		assert_equal(0, static_cast<int>(crumbs->hidden()), "every part fits");
		const auto second = crumbs->crumb_bounds(1);
		assert_equal(false, second.is_empty(), "the second part is placed");

		window.click(second.center());
		assert_equal(true, pressed.size() == 1 && pressed.front() == 1, "a press on it names it");
		window.click({398, 12});
		assert_equal(1, edits, "a press beside the parts asks to type");

		ui::test::fake_window narrow(*crumbs, {120, 24});
		assert_equal(true, crumbs->hidden() > 0, "a narrow box hides the parts nearest the root");
		assert_equal(false, crumbs->crumb_bounds(3).is_empty(), "never the last");
		narrow.click(crumbs->overflow_bounds().center());
		assert_equal(true, !narrow.menus.empty() && narrow.menus.back().size() == crumbs->hidden(),
		             "the part they gave way to lists them");
		narrow.menus.back().front()->invoke();
		assert_equal(0, static_cast<int>(pressed.back()), "and choosing one names it");

		crumbs->hint("ctrl+P");
		{
			ui::test::fake_window wide(*crumbs, {400, 24});
			assert_equal(false, crumbs->hint_bounds().is_empty(), "a wide box says which key opens it");
		}
		auto hint_gave_way_first = false;
		for (auto width = 400; width >= 120; width -= 4)
		{
			ui::test::fake_window sized(*crumbs, {width, 24});
			assert_equal(true, crumbs->hint_bounds().is_empty() || crumbs->hidden() == 0,
			             "the hint never hides a part");
			hint_gave_way_first |= crumbs->hint_bounds().is_empty() && crumbs->hidden() == 0;
		}
		assert_equal(true, hint_gave_way_first, "it gives way first");
	}
}

void register_ui_completion_tests(test_registry& tests)
{
	tests.add("Should route completions by the longest prefix"s, should_route_completions_by_the_longest_prefix);
	tests.add("Should keep the draft through previews"s, should_keep_the_draft_through_previews);
	tests.add("Should step, page and hit completion rows"s, should_step_page_and_hit_completion_rows);
	tests.add("Should drop completions a newer keystroke overtook"s,
	          should_drop_completions_a_newer_keystroke_overtook);
	tests.add("Should preview, accept and commit completions"s, should_preview_accept_and_commit_completions);
	tests.add("Should claim the keys that work completions"s, should_claim_the_keys_that_work_completions);
	tests.add("Should begin completion with the default provider"s, should_begin_with_the_default_provider);
	tests.add("Should end completion when the keyboard leaves"s, should_end_completion_when_the_keyboard_leaves);
	tests.add("Should run a completion's action after closing"s, should_run_a_completions_action_after_closing);
	tests.add("Should draw completions where no popup shows them"s, should_draw_completions_where_no_popup_shows_them);
	tests.add("Should lay out breadcrumbs and hand presses back"s, should_lay_out_breadcrumbs_and_hand_presses_back);
}
