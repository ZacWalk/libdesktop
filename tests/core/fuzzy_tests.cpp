// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Fuzzy matching: characters found in order, what a match earns where it falls, names ranked over the folders
// they are in, every term of a query matched, the bytes a match highlights, and case folded beyond ASCII.

#include "libdesktop/core.h"
#include "libdesktop/core/fuzzy.h"
#include "test.h"

using namespace std::literals;

namespace
{
	std::string spans_text(const std::vector<core::fuzzy::span>& spans)
	{
		std::string result;
		for (const auto& s : spans) result += std::format("[{},{}]", s.offset, s.length);
		return result;
	}

	int score_of(const std::string_view text, const std::string_view query)
	{
		core::fuzzy::scratch s;
		const auto q = core::fuzzy::prepare(query);
		return q.empty() ? 0 : core::fuzzy::score(text, q.terms.front(), s);
	}

	std::string positions_of(const std::string_view text, const std::string_view query)
	{
		core::fuzzy::scratch s;
		std::vector<uint32_t> positions;
		const auto q = core::fuzzy::prepare(query);
		(void)core::fuzzy::score(text, q.terms.front(), s, &positions);
		std::string result;
		for (const auto p : positions) result += std::format("{} ", p);
		return result;
	}

	void should_find_the_characters_of_a_term_in_order()
	{
		assert_equal(true, score_of("app.cpp", "ac") > 0, "a then c is found");
		assert_equal(0, score_of("app.cpp", "ca"), "but not c then a");
		assert_equal(0, score_of("app.cpp", "apps"), "nor more than the text holds");
		assert_equal_strict("0 4 ", positions_of("app.cpp", "ac"), "each character where it scores best");
	}

	void should_reward_word_starts_humps_and_runs()
	{
		assert_equal_strict("0 4 11 ", positions_of("NullPointerException", "npe"), "camelCase humps");
		assert_equal(true, score_of("abc.cpp", "abc") > score_of("a_b_c.cpp", "abc"),
		             "a run beats separated characters");
		assert_equal(true, score_of("app_commands.h", "ac") > score_of("abacus.h", "ac"),
		             "a word start beats the middle");
		assert_equal(true, score_of("Foo", "F") > score_of("foo", "F"), "the same case scores more");
		assert_equal(true, score_of("src\\app.cpp", "src/app") > 0, "either path separator matches either");
	}

	void should_rank_names_over_their_folders()
	{
		core::fuzzy::scratch s;
		const auto q = core::fuzzy::prepare("app");
		const auto prefix = core::fuzzy::score_item(q, "app.cpp", "src", s);
		const auto inside = core::fuzzy::score_item(q, "myapp.cpp", "src", s);
		const auto folder = core::fuzzy::score_item(q, "index.h", "app", s);

		assert_equal(true, prefix >= core::fuzzy::label_prefix_score,
		             "a name that starts with the query is in the top tier");
		assert_equal(true, inside >= core::fuzzy::label_score && inside < core::fuzzy::label_prefix_score,
		             "one that holds it is next");
		assert_equal(true, folder > 0 && folder < core::fuzzy::label_score, "and a folder that holds it is last");
		assert_equal(true,
		             core::fuzzy::score_item(core::fuzzy::prepare("window"), "window.ts", "", s) >
		                 core::fuzzy::score_item(core::fuzzy::prepare("window"), "windowActions.ts", "", s),
		             "the shorter of two names a prefix matches");
	}

	void should_match_every_term_of_a_query()
	{
		core::fuzzy::scratch s;
		core::fuzzy::item_spans spans;
		const auto q = core::fuzzy::prepare("libdesktop readme");
		assert_equal(2, static_cast<int>(q.terms.size()), "two terms");

		assert_equal(true, core::fuzzy::score_item(q, "README.md", "libdesktop", s, &spans) > 0,
		             "both terms match the item");
		assert_equal_strict("[0,6]", spans_text(spans.label), "readme in the name");
		assert_equal_strict("[0,10]", spans_text(spans.description), "libdesktop in the folder");
		assert_equal(0, core::fuzzy::score_item(q, "README.md", "tools", s), "every term must match");

		const auto across = core::fuzzy::score_item(core::fuzzy::prepare("ui/app"), "app_bars.h",
		                                            "include/libdesktop/ui", s, &spans);
		assert_equal(true, across > 0, "a term with a separator is matched across folder and name");
		assert_equal_strict("[0,3]", spans_text(spans.label), "its name part highlighted");
	}

	// "Ärger" and "привет": a capital beyond ASCII folds to its small letter, and a match covers all of a character's
	// bytes.
	void should_fold_case_beyond_ascii()
	{
		constexpr auto anger = "\xC3\x84rger.txt"sv;
		constexpr auto hello = "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82.md"sv;

		assert_equal(true, score_of(anger, "\xC3\xA4r") > 0, "a small letter finds its capital");
		assert_equal_strict("0 1 2 ", positions_of(anger, "\xC3\xA4r"), "and every byte of it is matched");
		assert_equal(true, score_of(hello, "\xD0\xBF\xD1\x80") > 0, "Cyrillic folds as well");
		assert_equal(true, score_of(anger, "\xC3\x84r") > score_of(anger, "\xC3\xA4r"),
		             "the same case still scores more");

		core::fuzzy::scratch s;
		core::fuzzy::item_spans spans;
		assert_equal(true,
		             core::fuzzy::score_item(core::fuzzy::prepare("\xD0\xBF\xD1\x80\xD0\xB8"), hello, "notes", s,
		                                     &spans) >= core::fuzzy::label_prefix_score,
		             "a name that starts with the query beyond ASCII is in the top tier");
		assert_equal_strict("[0,6]", spans_text(spans.label), "its three two-byte letters highlighted as one run");
		assert_equal(true, core::fuzzy::starts_with_folded(anger, "\xC3\xA4RG"), "a prefix is folded too");
		assert_equal(false, core::fuzzy::starts_with_folded(anger, "\xC3\xA4rgs"), "and must be all there");
	}
}

void register_core_fuzzy_tests(test_registry& tests)
{
	tests.add("Should find the characters of a fuzzy term in order"s, should_find_the_characters_of_a_term_in_order);
	tests.add("Should reward word starts, humps and runs in a fuzzy match"s, should_reward_word_starts_humps_and_runs);
	tests.add("Should rank names over their folders in a fuzzy match"s, should_rank_names_over_their_folders);
	tests.add("Should match every term of a fuzzy query"s, should_match_every_term_of_a_query);
	tests.add("Should fold case beyond ASCII in a fuzzy match"s, should_fold_case_beyond_ascii);
}
