// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Lets a test of the POSIX backend, or of a system's beneath it, change an environment variable for the length
// of a scope, since what the services read from the environment is part of what they are tested against.

#pragma once

#include <cstdlib>
#include <optional>
#include <string>

class environment_override
{
	std::string _name;
	std::optional<std::string> _previous;

public:
	// A null value removes the variable.
	environment_override(std::string name, const char* const value) : _name(std::move(name))
	{
		if (const auto* const old = std::getenv(_name.c_str())) _previous = old;
		if (value) ::setenv(_name.c_str(), value, 1);
		else ::unsetenv(_name.c_str());
	}

	environment_override(const environment_override&) = delete;
	environment_override& operator=(const environment_override&) = delete;

	~environment_override()
	{
		if (_previous) ::setenv(_name.c_str(), _previous->c_str(), 1);
		else ::unsetenv(_name.c_str());
	}
};
