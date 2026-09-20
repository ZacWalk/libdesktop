// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the code points glibc 2.39 (Unicode 15.1) keeps unchanged where the Unicode simple case mapping changes
// them: 12 lower-case and 12 upper-case. CMake builds this file on Linux alone.

#include "txt_internal.h"

// clang-format off
static const uint32_t txt_case_kept_lower_cps[] = {
	0x1C89, 0xA7CB, 0xA7CC, 0xA7CE, 0xA7D2, 0xA7D4, 0xA7DA, 0xA7DC, 0xA7DD, 0xA7E2, 0xAB6C, 0xAB6D,
};
static const uint32_t txt_case_kept_upper_cps[] = {
	0x019B, 0x0264, 0x0277, 0x027C, 0x1C8A, 0xA7CD, 0xA7CF, 0xA7D3, 0xA7D5, 0xA7DB, 0xAB4B, 0xAB4C,
};
const txt_case_kept txt_case_kept_lower = {txt_case_kept_lower_cps,
                                                  sizeof txt_case_kept_lower_cps / sizeof txt_case_kept_lower_cps[0]};
const txt_case_kept txt_case_kept_upper = {txt_case_kept_upper_cps,
                                                  sizeof txt_case_kept_upper_cps / sizeof txt_case_kept_upper_cps[0]};
// clang-format on
