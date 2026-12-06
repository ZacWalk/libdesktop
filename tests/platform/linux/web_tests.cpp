// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A download on Linux, whose downloads folder $XDG_DOWNLOAD_DIR names: one that cannot reach its host tells
// the caller once and makes no folder for what never came.

#include "libdesktop/platform.h"
#include "platform/posix/environment_override.h"
#include "platform/test_support.h"
#include "test.h"

using namespace std::literals;

namespace
{
	void should_tell_the_caller_once_when_the_host_cannot_be_reached()
	{
		const auto folder = temps.folder().combine("not-yet-made");
		const environment_override downloads("XDG_DOWNLOAD_DIR", std::string(folder.text().sv()).c_str());

		// download_and_verify asks the host over TLS on the standard port, which nothing here answers.
		auto calls = 0;
		auto is_empty = false;
		platform::download_and_verify("127.0.0.1", "app.bin", "Example Publisher", [&](const core::file_path downloaded)
		{
			++calls;
			is_empty = downloaded.is_empty();
		});

		assert_equal(1, calls, "the caller is told once");
		assert_equal(true, is_empty, "that nothing came");
		assert_equal(false, platform::exists(folder), "and the downloads folder was not made for it");
	}
}

void register_linux_web_tests(test_registry& tests)
{
	tests.add("Should tell the caller once when the host cannot be reached"s,
	          should_tell_the_caller_once_when_the_host_cannot_be_reached);
}
