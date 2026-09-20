// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the golden file of the case mappings on Linux, whose glibc 2.39 keeps 12 lower-case and 12 upper-case
// mappings unchanged. CMake builds this file on that system alone.

#include "text_tests.h"

const char* const txt_test_case_golden = "text_case_linux.txt";
