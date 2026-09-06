// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The scoring matrix a fuzzy match fills, a character at a time over the text's decoded characters, and the
// tiers an item's name and folder are ranked in above it.

#include <algorithm>

#include "libdesktop/core.h"
#include "libdesktop/core/fuzzy.h"

namespace core::fuzzy
{
	namespace
	{
		// Beyond these the matrix would cost more than it tells, so a greedy match stands in
		constexpr size_t max_term_length = 64;
		constexpr size_t max_text_length = 1024;

		char32_t fold(const char32_t c)
		{
			if (c < 0x80) return c >= U'A' && c <= U'Z' ? c + (U'a' - U'A') : c;
			return static_cast<char32_t>(core::to_lower(static_cast<int>(c)));
		}

		bool is_path_separator(const char32_t c)
		{
			return c == U'/' || c == U'\\';
		}

		// A character that folds to another is a capital: a hump
		bool is_upper(const char32_t c, const char32_t lower)
		{
			return c != lower;
		}

		// A path separator matches either spelling of one
		bool same(const char32_t lower_query, const char32_t lower_text)
		{
			return lower_query == lower_text || (is_path_separator(lower_query) && is_path_separator(lower_text));
		}

		int separator_bonus(const char32_t c)
		{
			switch (c)
			{
			case U'/':
			case U'\\': return 5;
			case U'_':
			case U'-':
			case U'.':
			case U' ':
			case U'\'':
			case U'"':
			case U':': return 4;
			default: return 0;
			}
		}

		char32_t next_char(std::string_view::const_iterator& i, const std::string_view::const_iterator end)
		{
			if (static_cast<unsigned char>(*i) < 0x80) return static_cast<char32_t>(*i++);
			const auto start = i;
			const auto c = static_cast<char32_t>(core::pop_utf8_char(i, end));
			// A byte the decoder could not read stands for itself, so the text is still walked to its end
			if (i == start) ++i;
			return c;
		}

		// The text's characters, folded, and where each starts, with its length after the last
		void decode(const std::string_view text, scratch& s)
		{
			s.chars.clear();
			s.lower.clear();
			s.offsets.clear();

			for (auto i = text.begin(); i < text.end();)
			{
				s.offsets.push_back(static_cast<uint32_t>(i - text.begin()));
				const auto c = next_char(i, text.end());
				s.chars.push_back(c);
				s.lower.push_back(fold(c));
			}

			s.offsets.push_back(static_cast<uint32_t>(text.size()));
		}

		enum class prefilter
		{
			match,
			no_match,
			unsure,
		};

		// An ASCII term against the text's bytes, which decides for ASCII text without decoding it. In other text a
		// character may fold to an ASCII one, so a miss there is not the last word.
		prefilter ascii_subsequence(const std::string_view text, const std::u32string& lower)
		{
			size_t matched = 0;
			auto other = false;

			for (const auto byte : text)
			{
				const auto b = static_cast<unsigned char>(byte);
				if (b >= 0x80)
				{
					other = true;
					continue;
				}
				if (matched < lower.size() && same(lower[matched], fold(static_cast<char32_t>(b)))) ++matched;
				if (matched == lower.size()) return prefilter::match;
			}

			return other ? prefilter::unsure : prefilter::no_match;
		}

		// run is how many characters before this one matched consecutively
		int char_score(const char32_t query_char, const char32_t lower_query, const scratch& s, const size_t i,
		               const int run)
		{
			if (!same(lower_query, s.lower[i])) return 0;

			auto result = 1;
			if (run > 0) result += run * 5;
			if (query_char == s.chars[i]) result += 1;

			if (i == 0) result += 8;
			else if (const auto bonus = separator_bonus(s.chars[i - 1]); bonus != 0) result += bonus;
			// A hump only counts where a run does not carry on through it: NPE finds NullPointerException, HTTP is not
			// rewarded four times over in HTTP
			else if (is_upper(s.chars[i], s.lower[i]) && run == 0) result += 2;

			return result;
		}

		bool is_subsequence(const std::u32string& lower_term, const std::vector<char32_t>& lower_text)
		{
			size_t matched = 0;

			for (size_t i = 0; i < lower_text.size() && matched < lower_term.size(); ++i)
				if (same(lower_term[matched], lower_text[i])) ++matched;

			return matched == lower_term.size();
		}

		// Each byte of the characters matched, ascending
		void add_positions(const scratch& s, std::vector<uint32_t>& positions)
		{
			for (const auto i : s.matched)
				for (auto b = s.offsets[i]; b < s.offsets[i + 1]; ++b) positions.push_back(b);
		}

		// The first place each character fits, for a term or text too long for the matrix
		int greedy_score(const term& t, scratch& s, std::vector<uint32_t>* positions)
		{
			auto total = 0;
			auto run = 0;
			size_t q = 0;
			s.matched.clear();

			for (size_t i = 0; i < s.lower.size() && q < t.lower.size(); ++i)
			{
				const auto value = char_score(t.chars[q], t.lower[q], s, i, run);

				if (value == 0)
				{
					run = 0;
					continue;
				}

				total += value;
				++run;
				++q;
				s.matched.push_back(static_cast<uint32_t>(i));
			}

			if (q != t.lower.size()) return 0;
			if (positions) add_positions(s, *positions);
			return total;
		}
	}

	query prepare(const std::string_view text)
	{
		query result;
		result.text = text;
		size_t i = 0;

		while (i < text.size())
		{
			while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
			const auto start = i;
			while (i < text.size() && text[i] != ' ' && text[i] != '\t') ++i;
			if (i == start) continue;

			term t;
			t.text = text.substr(start, i - start);
			const std::string_view typed = t.text;
			for (auto c = typed.begin(); c < typed.end();)
			{
				const auto ch = next_char(c, typed.end());
				t.chars.push_back(ch);
				t.lower.push_back(fold(ch));
				t.ascii = t.ascii && ch < 0x80;
			}
			result.terms.push_back(std::move(t));
		}

		return result;
	}

	int score(const std::string_view text, const term& t, scratch& s, std::vector<uint32_t>* positions)
	{
		const auto qn = t.lower.size();
		if (qn == 0 || text.size() < qn) return 0;
		if (t.ascii && ascii_subsequence(text, t.lower) == prefilter::no_match) return 0;

		decode(text, s);
		const auto tn = s.lower.size();
		if (tn < qn || !is_subsequence(t.lower, s.lower)) return 0;
		if (qn > max_term_length || tn > max_text_length) return greedy_score(t, s, positions);

		// Row q holds the best score for the term's first q + 1 characters within each prefix of the text, and how
		// long the run of matches ending at that character is
		s.scores.assign(qn * tn, 0);
		s.runs.assign(qn * tn, 0);

		for (size_t q = 0; q < qn; ++q)
		{
			const auto row = q * tn;

			for (size_t i = 0; i < tn; ++i)
			{
				const auto current = row + i;
				const auto left = i > 0 ? s.scores[current - 1] : 0;
				const auto diagonal = q > 0 && i > 0 ? s.scores[current - tn - 1] : 0;
				const int run = q > 0 && i > 0 ? s.runs[current - tn - 1] : 0;

				// Past the first character a match carries on only from one the character before had, so the term
				// is matched in order
				const auto value = q > 0 && diagonal == 0 ? 0 : char_score(t.chars[q], t.lower[q], s, i, run);

				if (value > 0 && diagonal + value >= left)
				{
					s.runs[current] = static_cast<uint16_t>(run + 1);
					s.scores[current] = diagonal + value;
				}
				else
				{
					s.runs[current] = 0;
					s.scores[current] = left;
				}
			}
		}

		const auto result = s.scores[qn * tn - 1];

		if (positions && result > 0)
		{
			s.matched.clear();
			auto q = static_cast<int64_t>(qn) - 1;
			auto i = static_cast<int64_t>(tn) - 1;

			while (q >= 0 && i >= 0)
			{
				if (s.runs[static_cast<size_t>(q) * tn + static_cast<size_t>(i)] == 0)
				{
					--i;
					continue;
				}

				s.matched.push_back(static_cast<uint32_t>(i));
				--q;
				--i;
			}

			std::ranges::reverse(s.matched);
			add_positions(s, *positions);
		}

		return result;
	}

	bool starts_with_folded(const std::string_view text, const std::string_view prefix)
	{
		auto t = text.begin();
		auto p = prefix.begin();

		while (p < prefix.end())
		{
			if (t >= text.end()) return false;
			if (!same(fold(next_char(p, prefix.end())), fold(next_char(t, text.end())))) return false;
		}

		return true;
	}

	void to_spans(const std::span<const uint32_t> positions, std::vector<span>& out)
	{
		out.clear();

		for (const auto p : positions)
		{
			if (!out.empty() && out.back().offset + out.back().length == p) ++out.back().length;
			else if (out.empty() || out.back().offset + out.back().length < p) out.push_back({p, 1});
		}
	}

	int score_item(const query& q, const std::string_view label, const std::string_view description, scratch& s,
	               item_spans* spans, const char separator)
	{
		if (q.empty() || label.empty()) return 0;

		// Positions in the label and in the description, gathered across terms
		auto* const positions = spans ? &s.term_positions : nullptr;
		s.label_positions.clear();
		s.description_positions.clear();
		auto total = 0;

		for (const auto& t : q.terms)
		{
			auto term_score = 0;

			// A term naming a folder is matched across the path; any other is looked for in the name first
			const auto names_folder = std::ranges::any_of(t.lower, is_path_separator);

			if (!names_folder || description.empty())
			{
				s.term_positions.clear();

				if (const auto value = score(label, t, s, positions); value > 0)
				{
					// The shorter the name a prefix matches, the closer it is to what was typed: window.ts before
					// windowActions.ts. The scratch still holds the label's characters.
					const auto prefix = starts_with_folded(label, t.text);
					const auto label_chars = std::max<size_t>(1, s.chars.size());
					const auto share = static_cast<double>(t.lower.size()) / static_cast<double>(label_chars);
					const auto base = prefix ? label_prefix_score + static_cast<int>(std::lround(100.0 * share))
					                         : label_score;
					term_score = base + value;
					if (spans)
						s.label_positions.insert(s.label_positions.end(), s.term_positions.begin(),
						                         s.term_positions.end());
				}
			}

			if (term_score == 0 && !description.empty())
			{
				s.joined.assign(description);
				s.joined.push_back(separator);
				s.joined.append(label);
				s.term_positions.clear();

				if (const auto value = score(s.joined, t, s, positions); value > 0)
				{
					term_score = value;
					const auto split = static_cast<uint32_t>(description.size());

					if (spans)
						for (const auto p : s.term_positions)
						{
							if (p < split) s.description_positions.push_back(p);
							else if (p > split) s.label_positions.push_back(p - split - 1);
						}
				}
			}

			if (term_score == 0) return 0;
			total += term_score;
		}

		if (spans)
		{
			const auto normalize = [](std::vector<uint32_t>& found, std::vector<span>& out)
			{
				std::ranges::sort(found);
				found.erase(std::ranges::unique(found).begin(), found.end());
				to_spans(found, out);
			};

			normalize(s.label_positions, spans->label);
			normalize(s.description_positions, spans->description);
		}

		return total;
	}
}
