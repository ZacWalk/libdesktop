// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a box with completions shows and where it comes from. A provider ranks items for what was typed; an
// application has one, or several a router chooses between by a prefix such as '>' or '@'. Matching runs off the UI
// thread on a snapshot the provider takes on it, and a generation number discards an answer a newer keystroke has
// overtaken, so typing never waits on it.

#pragma once

#include "libdesktop/core/fuzzy.h"
#include "libdesktop/ui/fwd.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ui
{
	// One row of the results: what it shows and what choosing it does.
	struct completion_item
	{
		icon_index icon{};
		// The primary text, and what matched in it.
		std::string text;
		std::vector<core::fuzzy::span> text_spans;
		// Dimmed after the text - a file's folder - and what matched in it.
		std::string description;
		std::vector<core::fuzzy::span> description_spans;
		// Right-aligned at the end: a key, a count.
		std::string detail;
		// The section this item starts or continues: a change of section from the item before draws a rule, and the
		// section's name at the end of the row.
		std::string section;
		// What previewing it with the arrows, and accepting it with Tab, put in the box; empty leaves the draft.
		std::string edit_text;
		// Enter accepts it as Tab does - its edit_text replaces the draft and the box asks again - rather than choosing
		// it: a prefix in a list of prefixes, a folder to go into.
		bool accept_on_enter = false;
		int score = 0;
		// The application's own.
		std::shared_ptr<const void> payload;
		// Runs on the UI thread when the item is chosen, after the box has closed. Without one the provider's commit
		// decides.
		std::function<void()> action;
	};

	using completion_items = std::vector<completion_item>;

	struct completion_results
	{
		completion_items items;
		// Shown in place of items when there are none.
		std::string message;
		// The item selected first; -1 for the first when the box selects one.
		int selected = -1;
	};

	// What a provider is asked: the text, with the prefix that chose it taken off, and the generation that tells a
	// job it has been overtaken.
	struct completion_query
	{
		std::string text;
		// The prefix that chose the provider; empty for the default.
		std::string prefix;
		uint64_t generation = 0;
		std::shared_ptr<const std::atomic<uint64_t>> latest;

		[[nodiscard]] bool overtaken() const { return latest && latest->load(std::memory_order_relaxed) != generation; }

		// The whole text the box held.
		[[nodiscard]] std::string full_text() const { return prefix + text; }
	};

	// Runs off the UI thread and reads only the snapshot it was made with. It may give up early once its query is
	// overtaken; what it returns then is dropped.
	using completion_job = std::function<completion_results()>;

	class completion_provider
	{
	public:
		virtual ~completion_provider() = default;

		// On the UI thread for each keystroke: takes what matching needs and returns the job that matches it. An answer
		// that needs no work - a fixed list, a line number - is a job that returns it.
		virtual completion_job prepare(const completion_query& q) = 0;

		// Enter with no item, or with an item that has no action: what the text means. Called after the box closed.
		virtual void commit(const completion_query& /*q*/, const completion_item* /*item*/) {}

		// The text the box's cue shows while this provider has it.
		[[nodiscard]] virtual std::string placeholder() const { return {}; }
	};

	using completion_provider_ptr = std::shared_ptr<completion_provider>;

	// One provider per prefix, and a default for text that starts with none: the longest prefix the text starts with
	// chooses, and is taken off before the provider is asked. Its help prefix, '?' unless set, lists the prefixes,
	// each choosing which puts it in the box.
	class completion_router final : public completion_provider
	{
	public:
		struct route
		{
			std::string prefix;
			std::string description;
			completion_provider_ptr provider;
			icon_index icon{};
		};

		void default_route(std::string description, completion_provider_ptr provider, icon_index icon = {});
		void add(std::string prefix, std::string description, completion_provider_ptr provider, icon_index icon = {});
		void help(std::string prefix, std::string description, icon_index icon = {});

		// The route text goes to, and the query its provider is asked. Null when nothing is registered for it.
		[[nodiscard]] const route* route_of(std::string_view text, completion_query& q) const;
		[[nodiscard]] const std::vector<route>& routes() const { return _routes; }
		[[nodiscard]] const route& default_route() const { return _default; }

		completion_job prepare(const completion_query& q) override;
		void commit(const completion_query& q, const completion_item* item) override;
		[[nodiscard]] std::string placeholder() const override;

		// The items '?' lists: each prefix and what it is for.
		[[nodiscard]] completion_results help_results() const;

	private:
		route _default;
		std::vector<route> _routes;
		std::string _help_prefix = "?";
		std::string _help_description = "Help";
		icon_index _help_icon{};
	};

	using completion_router_ptr = std::shared_ptr<completion_router>;

	// Ranks scored items: score, then a shorter text, then a shorter description, then text and description in order.
	void sort_completions(completion_items& items);
}
