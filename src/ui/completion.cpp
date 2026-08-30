// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Routing a box's text to the provider its prefix names, the list of prefixes, and where jobs run.

#include "libdesktop/ui.h"
#include "libdesktop/ui/completion.h"

namespace ui
{
	void completion_router::default_route(std::string description, completion_provider_ptr provider,
	                                      const icon_index icon)
	{
		_default = {{}, std::move(description), std::move(provider), icon};
	}

	void completion_router::add(std::string prefix, std::string description, completion_provider_ptr provider,
	                            const icon_index icon)
	{
		_routes.push_back({std::move(prefix), std::move(description), std::move(provider), icon});
	}

	void completion_router::help(std::string prefix, std::string description, const icon_index icon)
	{
		_help_prefix = std::move(prefix);
		_help_description = std::move(description);
		_help_icon = icon;
	}

	const completion_router::route* completion_router::route_of(const std::string_view text, completion_query& q) const
	{
		// The longest prefix the text starts with, so '>>' is chosen over '>'
		const route* chosen = nullptr;
		for (const auto& r : _routes)
			if (!r.prefix.empty() && text.starts_with(r.prefix) && (!chosen || r.prefix.size() > chosen->prefix.size()))
				chosen = &r;

		if (chosen)
		{
			q.prefix = chosen->prefix;
			q.text = text.substr(chosen->prefix.size());
			return chosen;
		}

		q.prefix.clear();
		q.text = text;
		return _default.provider ? &_default : nullptr;
	}

	completion_results completion_router::help_results() const
	{
		completion_results result;

		const auto add = [&](const route& r)
		{
			completion_item item;
			item.icon = r.icon;
			item.text = r.prefix.empty() ? std::string("...") : r.prefix;
			item.description = r.description;
			item.edit_text = r.prefix;
			item.accept_on_enter = true;
			result.items.push_back(std::move(item));
		};

		// In the order they were added
		if (_default.provider) add(_default);
		for (const auto& r : _routes) add(r);

		completion_item self;
		self.icon = _help_icon;
		self.text = _help_prefix;
		self.description = _help_description;
		self.edit_text = _help_prefix;
		self.accept_on_enter = true;
		result.items.push_back(std::move(self));
		return result;
	}

	completion_job completion_router::prepare(const completion_query& q)
	{
		const auto text = q.full_text();

		if (!_help_prefix.empty() && text.starts_with(_help_prefix))
			return [results = help_results()]
			{
				return results;
			};

		auto routed = q;
		const auto* r = route_of(text, routed);
		if (!r)
			return []
			{
				return completion_results{};
			};
		return r->provider->prepare(routed);
	}

	void completion_router::commit(const completion_query& q, const completion_item* item)
	{
		auto routed = q;
		if (const auto* r = route_of(q.full_text(), routed)) r->provider->commit(routed, item);
	}

	std::string completion_router::placeholder() const
	{
		return _default.provider ? _default.provider->placeholder() : std::string{};
	}

	void sort_completions(completion_items& items)
	{
		std::ranges::stable_sort(items, [](const completion_item& l, const completion_item& r)
		{
			if (l.score != r.score) return l.score > r.score;
			if (l.text.size() != r.text.size()) return l.text.size() < r.text.size();
			if (l.description.size() != r.description.size()) return l.description.size() < r.description.size();
			if (const auto order = l.text.compare(r.text); order != 0) return order < 0;
			return l.description < r.description;
		});
	}
}
