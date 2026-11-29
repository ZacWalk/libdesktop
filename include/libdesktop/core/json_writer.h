// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A writer that builds a JSON value as it goes, as compact text - a tool's structured answer, a set of
// counters. Not in core.h; what writes JSON includes it.

#pragma once

#include "libdesktop/core/json.h"

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace core::json
{
	// A JSON value written as it is built, each call naming what comes next.
	class writer
	{
	public:
		writer() = default;
		writer(const writer&) = delete;
		writer& operator=(const writer&) = delete;

		writer& object()
		{
			_writer.StartObject();
			return *this;
		}

		writer& end_object()
		{
			_writer.EndObject();
			return *this;
		}

		writer& array()
		{
			_writer.StartArray();
			return *this;
		}

		writer& end_array()
		{
			_writer.EndArray();
			return *this;
		}

		writer& key(const std::string_view k)
		{
			// NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): the length is passed, so no terminator is read
			_writer.Key(k.data(), size_of(k));
			return *this;
		}

		writer& text(const std::string_view v)
		{
			// NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): the length is passed, so no terminator is read
			_writer.String(v.data(), size_of(v));
			return *this;
		}

		// A number that is not finite has no JSON spelling, so it is written as null.
		writer& number(const double v)
		{
			if (std::isfinite(v)) _writer.Double(v);
			else _writer.Null();
			return *this;
		}

		writer& integer(const int64_t v)
		{
			_writer.Int64(v);
			return *this;
		}

		writer& boolean(const bool v)
		{
			_writer.Bool(v);
			return *this;
		}

		writer& null()
		{
			_writer.Null();
			return *this;
		}

		// A value that is JSON already.
		writer& raw(const std::string_view json)
		{
			_writer.RawValue(json.data(), json.size(), rapidjson::kObjectType);
			return *this;
		}

		writer& text(const std::string_view k, const std::string_view v) { return key(k).text(v); }
		writer& number(const std::string_view k, const double v) { return key(k).number(v); }
		writer& integer(const std::string_view k, const int64_t v) { return key(k).integer(v); }
		writer& boolean(const std::string_view k, const bool v) { return key(k).boolean(v); }

		std::string str() const { return {_buffer.GetString(), _buffer.GetSize()}; }

	private:
		static rapidjson::SizeType size_of(const std::string_view text)
		{
			return static_cast<rapidjson::SizeType>(text.size());
		}

		rapidjson::StringBuffer _buffer;
		rapidjson::Writer<rapidjson::StringBuffer> _writer{_buffer};
	};
}
