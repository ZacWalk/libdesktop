// This file is part of libdesktop, a C++23 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UTF-8 JSON parsing returning core::expected with diagnostic errors.
#include "libdesktop/core.h"
#include "libdesktop/core/json.h"

#include <rapidjson/error/en.h>

core::expected<core::json::json_doc, std::string> core::json::parse(const std::string_view text)
{
	json_doc doc;
	doc.Parse(text.data(), text.size());
	if (doc.HasParseError())
	{
		return core::unexpected(
			std::format("{} at offset {}", rapidjson::GetParseError_En(doc.GetParseError()), doc.GetErrorOffset()));
	}
	return doc;
}
