// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Window-free models the drawn controls edit with - text editing, segmented date editing,
// slider track coordinate mapping, and spelling word-range extraction - tested without a window.

#pragma once

#include "libdesktop/ui/command.h"

#include <cctype>

namespace ui
{
	// Text, a caret and a selection, edited a UTF-8 code point at a time. Offsets are bytes and always
	// land on a code point boundary. A single-line model folds the line breaks it is given to spaces; a
	// multi-line one keeps them, as '\n' whatever they arrived as.
	class text_edit_model
	{
		std::string _text;
		std::string _original_text;
		size_t _caret = 0;
		size_t _anchor = 0;
		bool _multi_line = false;

		struct edit_state
		{
			std::string text;
			size_t caret = 0;
			size_t anchor = 0;
		};

		std::vector<edit_state> _undo;
		std::vector<edit_state> _redo;
		// Tracks whether the last single-character insert can coalesce the next typed character into one undo step.
		bool _coalesce_insert = false;
		size_t _coalesce_caret = 0;
		bool _coalesce_was_space = false;

		static bool is_continuation(const unsigned char c) noexcept { return (c & 0xc0) == 0x80; }

		static bool is_word_byte(const unsigned char c) noexcept
		{
			return c >= 0x80 || std::isalnum(c) != 0 || c == '_';
		}

		void break_undo_burst() noexcept { _coalesce_insert = false; }

		void record_undo()
		{
			_coalesce_insert = false;
			_undo.push_back({_text, _caret, _anchor});
			if (_undo.size() > 100) _undo.erase(_undo.begin());
			_redo.clear();
		}

		void restore(std::vector<edit_state>& from, std::vector<edit_state>& to)
		{
			_coalesce_insert = false;
			if (from.empty()) return;
			to.push_back({_text, _caret, _anchor});
			auto state = std::move(from.back());
			from.pop_back();
			_text = std::move(state.text);
			_caret = state.caret;
			_anchor = state.anchor;
		}

		void erase_selection_impl()
		{
			if (!has_selection()) return;
			const auto start = selection_start();
			_text.erase(start, selection_end() - start);
			_caret = _anchor = start;
		}

		void collapse_or_move(const bool right, const bool extend)
		{
			if (has_selection() && !extend)
			{
				_caret = _anchor = right ? selection_end() : selection_start();
				return;
			}

			_caret = right ? next_boundary(_caret) : previous_boundary(_caret);
			if (!extend) _anchor = _caret;
		}

		std::string normalize(const std::string_view value) const
		{
			std::string result;
			result.reserve(value.size());

			for (size_t i = 0; i < value.size(); ++i)
			{
				const auto c = value[i];

				if (c == '\r' || c == '\n')
				{
					if (_multi_line)
					{
						result.push_back('\n');
						if (c == '\r' && i + 1 < value.size() && value[i + 1] == '\n') ++i;
					}
					else if (result.empty() || result.back() != ' ')
					{
						result.push_back(' ');
					}
				}
				else
				{
					result.push_back(c);
				}
			}

			return result;
		}

	public:
		explicit text_edit_model(const bool multi_line = false) noexcept : _multi_line(multi_line) {}

		const std::string& text() const noexcept { return _text; }
		bool multi_line() const noexcept { return _multi_line; }
		size_t caret() const noexcept { return _caret; }
		size_t anchor() const noexcept { return _anchor; }
		bool has_selection() const noexcept { return _caret != _anchor; }
		size_t selection_start() const noexcept { return std::min(_caret, _anchor); }
		size_t selection_end() const noexcept { return std::max(_caret, _anchor); }
		bool can_undo() const noexcept { return !_undo.empty(); }

		size_t clamp_boundary(size_t pos) const noexcept
		{
			pos = std::min(pos, _text.size());
			while (pos > 0 && pos < _text.size() && is_continuation(static_cast<unsigned char>(_text[pos]))) --pos;
			return pos;
		}

		size_t previous_boundary(size_t pos) const noexcept
		{
			pos = clamp_boundary(pos);
			if (pos == 0) return 0;
			--pos;
			while (pos > 0 && is_continuation(static_cast<unsigned char>(_text[pos]))) --pos;
			return pos;
		}

		size_t next_boundary(size_t pos) const noexcept
		{
			pos = clamp_boundary(pos);
			if (pos >= _text.size()) return _text.size();
			++pos;
			while (pos < _text.size() && is_continuation(static_cast<unsigned char>(_text[pos]))) ++pos;
			return pos;
		}

		size_t previous_word(size_t pos) const noexcept
		{
			pos = clamp_boundary(pos);
			while (pos > 0 && !is_word_byte(static_cast<unsigned char>(_text[previous_boundary(pos)])))
				pos = previous_boundary(pos);
			while (pos > 0 && is_word_byte(static_cast<unsigned char>(_text[previous_boundary(pos)])))
				pos = previous_boundary(pos);
			return pos;
		}

		size_t next_word(size_t pos) const noexcept
		{
			pos = clamp_boundary(pos);
			while (pos < _text.size() && is_word_byte(static_cast<unsigned char>(_text[pos]))) pos = next_boundary(pos);
			while (pos < _text.size() && !is_word_byte(static_cast<unsigned char>(_text[pos])))
				pos = next_boundary(pos);
			return pos;
		}

		// The start and end of the paragraph holding pos: the text between two line breaks.
		size_t paragraph_start(size_t pos) const noexcept
		{
			pos = clamp_boundary(pos);
			const auto found = pos == 0 ? std::string::npos : _text.rfind('\n', pos - 1);
			return found == std::string::npos ? 0 : found + 1;
		}

		size_t paragraph_end(size_t pos) const noexcept
		{
			pos = clamp_boundary(pos);
			const auto found = _text.find('\n', pos);
			return found == std::string::npos ? _text.size() : found;
		}

		void text(const std::string& value)
		{
			_text = normalize(value);
			_caret = _anchor = _text.size();
			_undo.clear();
			_redo.clear();
			_coalesce_insert = false;
		}

		void begin_edit() { _original_text = _text; }

		void cancel_edit() { text(_original_text); }

		void select(const size_t anchor, const size_t caret)
		{
			_anchor = clamp_boundary(anchor);
			_caret = clamp_boundary(caret);
		}

		void select_all()
		{
			_anchor = 0;
			_caret = _text.size();
		}

		// Moves the caret to a position the view chose - a line above or below - extending the selection
		// when asked to.
		void move_to(const size_t pos, const bool extend = false)
		{
			_caret = clamp_boundary(pos);
			if (!extend) _anchor = _caret;
		}

		void move_left(const bool extend = false) { collapse_or_move(false, extend); }
		void move_right(const bool extend = false) { collapse_or_move(true, extend); }

		void move_word_left(const bool extend = false)
		{
			if (has_selection() && !extend)
			{
				_caret = _anchor = selection_start();
				return;
			}
			_caret = previous_word(_caret);
			if (!extend) _anchor = _caret;
		}

		void move_word_right(const bool extend = false)
		{
			if (has_selection() && !extend)
			{
				_caret = _anchor = selection_end();
				return;
			}
			_caret = next_word(_caret);
			if (!extend) _anchor = _caret;
		}

		void move_home(const bool extend = false)
		{
			_caret = 0;
			if (!extend) _anchor = _caret;
		}

		void move_end(const bool extend = false)
		{
			_caret = _text.size();
			if (!extend) _anchor = _caret;
		}

		void erase_selection()
		{
			if (!has_selection()) return;
			record_undo();
			erase_selection_impl();
		}

		std::string selected_text() const
		{
			return _text.substr(selection_start(), selection_end() - selection_start());
		}

		void select_word(const size_t pos)
		{
			auto start = clamp_boundary(pos);
			if (start == _text.size() && start > 0) start = previous_boundary(start);
			if (start >= _text.size()) return select(start, start);
			const auto word = is_word_byte(static_cast<unsigned char>(_text[start]));
			auto end = next_boundary(start);
			while (start > 0 && is_word_byte(static_cast<unsigned char>(_text[previous_boundary(start)])) == word)
				start = previous_boundary(start);
			while (end < _text.size() && is_word_byte(static_cast<unsigned char>(_text[end])) == word)
				end = next_boundary(end);
			select(start, end);
		}

		void insert(const std::string_view value)
		{
			const auto normalized = normalize(value);
			if (normalized.empty() && !has_selection()) return;

			// Coalesce consecutive single-codepoint typed characters into one undo step per word.
			const auto single_char = !has_selection() && !normalized.empty() &&
			                         core::utf8_codepoint_count(normalized) == 1 && normalized[0] != '\n';
			const auto is_space = single_char && (normalized[0] == ' ' || normalized[0] == '\t');
			const auto can_coalesce = single_char && _coalesce_insert && _caret == _coalesce_caret &&
			                          !(_coalesce_was_space && !is_space);

			if (!can_coalesce) record_undo();
			erase_selection_impl();
			_text.insert(_caret, normalized);
			_caret += normalized.size();
			_anchor = _caret;

			_coalesce_insert = single_char;
			_coalesce_caret = _caret;
			_coalesce_was_space = is_space;
		}

		void backspace()
		{
			if (has_selection())
			{
				record_undo();
				erase_selection_impl();
				return;
			}
			if (_caret == 0) return;
			record_undo();
			const auto previous = previous_boundary(_caret);
			_text.erase(previous, _caret - previous);
			_caret = _anchor = previous;
		}

		bool paste_from_clipboard(const core::function_ref<std::optional<std::string>()> read_text)
		{
			const auto value = read_text();
			if (!value) return false;
			insert(*value);
			return true;
		}

		bool cut_to_clipboard(const core::function_ref<bool(std::string_view)> write_text)
		{
			const auto selected = selected_text();
			if (selected.empty()) return false;
			if (!write_text(selected)) return false;
			erase_selection();
			return true;
		}

		void delete_forward()
		{
			if (has_selection())
			{
				record_undo();
				erase_selection_impl();
				return;
			}
			if (_caret >= _text.size()) return;
			record_undo();
			const auto next = next_boundary(_caret);
			_text.erase(_caret, next - _caret);
			_anchor = _caret;
		}

		void backspace_word()
		{
			if (has_selection()) return backspace();
			const auto previous = previous_word(_caret);
			if (previous == _caret) return;
			record_undo();
			_text.erase(previous, _caret - previous);
			_caret = _anchor = previous;
		}

		void delete_word()
		{
			if (has_selection()) return delete_forward();
			const auto next = next_word(_caret);
			if (next == _caret) return;
			record_undo();
			_text.erase(_caret, next - _caret);
			_anchor = _caret;
		}

		void undo() { restore(_undo, _redo); }
		void redo() { restore(_redo, _undo); }
	};

	enum class date_segment : uint8_t
	{
		year,
		month,
		day,
		hour,
		minute,
		second,
	};

	// The order the display locale writes a date in. Only the date part varies: every locale writes
	// a clock most-significant first.
	enum class date_field_order : uint8_t
	{
		ymd,
		dmy,
		mdy,
	};

	// The segmented date field's state. Segment order, typing, stepping and roll-over are arithmetic,
	// tested without a window.
	class date_edit_model
	{
		std::vector<date_segment> _segments;
		core::date_t _value;
		size_t _active = 0;
		// Digits typed into the active segment since it was entered. Typing runs left to right, so a
		// segment holds a partial value until it is full or the field is left.
		int _typed = 0;
		int _typed_digits = 0;

		static constexpr int days_in_month(const int year, const int month) noexcept
		{
			constexpr int lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
			if (month < 1 || month > 12) return 31;
			if (month != 2) return lengths[month - 1];
			const auto leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
			return leap ? 29 : 28;
		}

		core::day_t parts() const { return _value.date(); }

		void assign(core::day_t d)
		{
			// A month or year step can land on a day the new month does not have, and 31 April is
			// not a date. Clamping keeps the segment the user is not editing where they left it.
			d.year = std::clamp<int>(d.year, min_year, max_year);
			d.month = std::clamp<int>(d.month, 1, 12);
			d.day = std::clamp<int>(d.day, 1, days_in_month(d.year, d.month));
			_value = core::date_t(d.year, d.month, d.day, d.hour, d.minute, d.second);
		}

		void step_ticks(const int64_t ticks)
		{
			const auto current = static_cast<int64_t>(_value.to_int64());
			if (ticks < 0 && current + ticks < 0) return;
			const auto stepped = core::date_t(static_cast<uint64_t>(current + ticks));
			const auto d = stepped.date();
			if (d.year < min_year || d.year > max_year) return;
			_value = stepped;
		}

	public:
		// core::date_t counts from 1601, so 1600 is not a date it can hold: on Windows the conversion
		// fails and takes the whole value with it, and on Linux it wraps to a far-future one.
		static constexpr int min_year = 1601;
		static constexpr int max_year = 9999;

		date_edit_model(const date_field_order order, const bool include_time)
		{
			switch (order)
			{
			case date_field_order::ymd: _segments = {date_segment::year, date_segment::month, date_segment::day}; break;
			case date_field_order::mdy: _segments = {date_segment::month, date_segment::day, date_segment::year}; break;
			default: _segments = {date_segment::day, date_segment::month, date_segment::year}; break;
			}

			if (include_time)
			{
				_segments.push_back(date_segment::hour);
				_segments.push_back(date_segment::minute);
				_segments.push_back(date_segment::second);
			}
		}

		const std::vector<date_segment>& segments() const noexcept { return _segments; }
		size_t active() const noexcept { return _active; }
		date_segment active_segment() const noexcept { return _segments[_active]; }
		core::date_t value() const noexcept { return _value; }

		void value(const core::date_t v)
		{
			_value = v;
			commit_typing();
		}

		void active(const size_t index)
		{
			if (index >= _segments.size() || index == _active) return;
			commit_typing();
			_active = index;
		}

		// Left and Right walk the segments and stop at the ends, so the arrow keys stay inside the
		// field. Tab asks the same question and takes a false answer as "leave the control".
		bool move(const int direction)
		{
			if (direction == 0) return false;
			const auto next = static_cast<int>(_active) + (direction > 0 ? 1 : -1);
			if (next < 0 || next >= static_cast<int>(_segments.size())) return false;
			active(static_cast<size_t>(next));
			return true;
		}

		static int digit_count(const date_segment segment) noexcept { return segment == date_segment::year ? 4 : 2; }

		int maximum(const date_segment segment) const
		{
			const auto d = parts();

			switch (segment)
			{
			case date_segment::year: return max_year;
			case date_segment::month: return 12;
			case date_segment::day: return days_in_month(d.year, d.month);
			case date_segment::hour: return 23;
			case date_segment::minute:
			case date_segment::second: return 59;
			}

			return 0;
		}

		static int minimum(const date_segment segment) noexcept
		{
			switch (segment)
			{
			case date_segment::year: return min_year;
			case date_segment::month:
			case date_segment::day: return 1;
			default: return 0;
			}
		}

		int field(const date_segment segment) const
		{
			const auto d = parts();

			switch (segment)
			{
			case date_segment::year: return d.year;
			case date_segment::month: return d.month;
			case date_segment::day: return d.day;
			case date_segment::hour: return d.hour;
			case date_segment::minute: return d.minute;
			case date_segment::second: return d.second;
			}

			return 0;
		}

		void field(const date_segment segment, const int v)
		{
			auto d = parts();

			switch (segment)
			{
			case date_segment::year: d.year = v; break;
			case date_segment::month: d.month = v; break;
			case date_segment::day: d.day = v; break;
			case date_segment::hour: d.hour = v; break;
			case date_segment::minute: d.minute = v; break;
			case date_segment::second: d.second = v; break;
			}

			assign(d);
		}

		// Up, Down and the wheel. One step is one unit of the active segment applied to the whole
		// date, so 23:59:59 rolls into the next day and December rolls into January of the next
		// year - which is what a clock does, and is why this is not a per-field wrap.
		void step(const int direction)
		{
			if (direction == 0) return;
			commit_typing();

			const auto delta = direction > 0 ? 1 : -1;
			auto d = parts();

			switch (active_segment())
			{
			case date_segment::year:
				d.year += delta;
				assign(d);
				return;
			case date_segment::month:
			{
				auto month = d.month + delta;
				while (month > 12)
				{
					month -= 12;
					++d.year;
				}
				while (month < 1)
				{
					month += 12;
					--d.year;
				}
				d.month = month;
				assign(d);
				return;
			}
			case date_segment::day: step_ticks(delta * static_cast<int64_t>(core::date_t::intervals_per_day)); return;
			case date_segment::hour:
				step_ticks(delta * static_cast<int64_t>(core::date_t::intervals_per_second) * 3600);
				return;
			case date_segment::minute:
				step_ticks(delta * static_cast<int64_t>(core::date_t::intervals_per_second) * 60);
				return;
			case date_segment::second:
				step_ticks(delta * static_cast<int64_t>(core::date_t::intervals_per_second));
				return;
			}
		}

		// Digits type left to right and the field advances when the segment can hold no more, so a
		// date is typed straight through without reaching for a separator key.
		bool type_digit(const char c)
		{
			if (c < '0' || c > '9') return false;

			const auto segment = active_segment();
			const auto digit = c - '0';
			const auto width = digit_count(segment);

			auto pending = _typed_digits > 0 ? _typed * 10 + digit : digit;
			auto digits = _typed_digits + 1;

			// A value the segment cannot hold starts the segment again from this digit rather than
			// being refused, which is what a user retyping a wrong month means by it.
			if (pending > maximum(segment))
			{
				pending = digit;
				digits = 1;
			}

			_typed = pending;
			_typed_digits = digits;

			// Applied as it is typed, so the field always shows what it holds. A partial value below
			// the minimum - a lone 0 in a month - is shown but not yet written.
			if (pending >= minimum(segment)) field(segment, pending);

			// Nothing further could be added, so the segment is finished.
			if (digits >= width || pending * 10 > maximum(segment))
			{
				commit_typing();
				move(1);
			}

			return true;
		}

		// What the segment displays, including a partial value that is still being typed.
		std::string text(const size_t index) const
		{
			if (index >= _segments.size()) return {};

			const auto segment = _segments[index];
			const auto width = digit_count(segment);
			const auto v = index == _active && _typed_digits > 0 ? _typed : field(segment);

			auto result = std::to_string(v);
			while (result.size() < static_cast<size_t>(width)) result.insert(result.begin(), '0');
			return result;
		}

		// The month is the one segment with a name, so it is the one segment worth a drop menu:
		// everything else is a number faster to type than to pick.
		bool active_has_menu() const noexcept { return active_segment() == date_segment::month; }

		void commit_typing()
		{
			_typed = 0;
			_typed_digits = 0;
		}
	};

	int slider_value_to_track_x(core::recti track_bounds, int value, int min_value, int max_value);

	// The value under x on the track. Pressing the thumb where it is drawn keeps current_value.
	int slider_track_x_to_value(core::recti track_bounds, int x, int min_value, int max_value, int current_value);

	// A word the dictionary does not know, as UTF-8 byte offsets into the text checked.
	struct spelling_range
	{
		std::string word;
		size_t start = 0;
		size_t end = 0;

		bool operator==(const spelling_range&) const = default;
	};

	// The words of text is_word_valid rejects. A word is a run of letters, digits, '_' and '\''.
	std::vector<spelling_range> spelling_ranges(std::string_view text,
	                                            core::function_ref<bool(std::string_view)> is_word_valid);

	// What an edit checking against this dictionary underlines; nothing without one.
	std::vector<spelling_range> unknown_words(std::string_view text, const spelling_dictionary* dictionary);
}
