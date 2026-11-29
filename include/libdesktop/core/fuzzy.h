// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Fuzzy matching of what was typed against names, as a quick open ranks files. Every character of a term
// must appear in the text in order; a match earns more at the start of a word, on a camelCase hump, after a path
// separator and for running on from the character before, so a few keystrokes pick a file out of thousands. An item -
// a file's name and its folder - is scored by its name first: a term matched in the name, best at its start, outranks
// one found across the folder. Case folds as core::to_lower folds it, character by character, and offsets are UTF-8
// bytes.

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace core::fuzzy
{
	// A run of matched bytes in the text that was scored.
	struct span
	{
		uint32_t offset = 0;
		uint32_t length = 0;

		bool operator==(const span&) const = default;
	};

	// The buffers scoring reuses, so ranking thousands of candidates allocates once rather than per candidate. One per
	// thread: it is not shared.
	struct scratch
	{
		std::vector<int> scores;
		std::vector<uint16_t> runs;
		// The text being scored: its characters, folded, and where each starts, with its length after the last.
		std::vector<char32_t> chars;
		std::vector<char32_t> lower;
		std::vector<uint32_t> offsets;
		std::vector<uint32_t> matched;
		std::vector<uint32_t> term_positions;
		std::vector<uint32_t> label_positions;
		std::vector<uint32_t> description_positions;
		std::string joined;
	};

	// One term of a query: as typed, its characters, and the same folded to lower case.
	struct term
	{
		std::string text;
		std::u32string chars;
		std::u32string lower;
		bool ascii = true;
	};

	// A query prepared once per keystroke: its terms, split at spaces and tabs. Every term must match.
	struct query
	{
		std::string text;
		std::vector<term> terms;

		[[nodiscard]] bool empty() const { return terms.empty(); }
	};

	[[nodiscard]] query prepare(std::string_view text);

	// Above every score a match inside a name can reach, and above that every match at a name's start.
	constexpr int label_score = 1 << 16;
	constexpr int label_prefix_score = 1 << 17;

	// Scores text against one term: 0 when the term's characters are not all in the text in order. positions, when
	// given, receives the offset of every byte of each character matched, ascending.
	[[nodiscard]] int score(std::string_view text, const term& t, scratch& s,
	                        std::vector<uint32_t>* positions = nullptr);

	// What matched in an item's label and description.
	struct item_spans
	{
		std::vector<span> label;
		std::vector<span> description;
	};

	// Scores an item - a label such as a file name and a description such as its folder, joined by separator when
	// both are matched together - against every term of a query, adding the terms' scores. A term found in the label
	// scores in the label's tiers; one that is not is matched across the description and label. Zero when any term
	// matches nowhere. Ranking scores every candidate without spans, and asks for them only for those it shows.
	[[nodiscard]] int score_item(const query& q, std::string_view label, std::string_view description, scratch& s,
	                             item_spans* spans = nullptr, char separator = '/');

	// Ascending byte offsets merged into runs.
	void to_spans(std::span<const uint32_t> positions, std::vector<span>& out);

	// Whether text starts with prefix, case folded as matching folds it, either path separator matching either.
	[[nodiscard]] bool starts_with_folded(std::string_view text, std::string_view prefix);
}
