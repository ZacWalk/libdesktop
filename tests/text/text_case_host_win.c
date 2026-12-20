// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the golden file of the case mappings on Windows, whose UCRT keeps 212 lower-case and 229 upper-case mappings
// unchanged. CMake builds this file on that system alone.

#include "text_tests.h"

const char* const txt_test_case_golden = "text_case_win.txt";
