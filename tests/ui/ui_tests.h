// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: ui's test program: its suites, the core's in tests/ui/core and each family's in tests/ui/controls, which
// ui_tests_main.c gathers into one run, over the offscreen ui of ui_test_support.h.

#ifndef UI_TESTS_H
#define UI_TESTS_H

#include "dd_test.h"
#include "ui_test_support.h"

#include <stddef.h>

/* The families' suites, each family's list defined in its own files of tests/ui/controls. */
const dd_test_suite* const* ui_family_plain_suites(size_t* count);
const dd_test_suite* const* ui_family_collections_suites(size_t* count);
const dd_test_suite* const* ui_family_documents_suites(size_t* count);
const dd_test_suite* const* ui_family_pictures_suites(size_t* count);

/* The core's suites, in tests/ui/core. */
extern const dd_test_suite ui_core_window_suite;
extern const dd_test_suite ui_core_layout_suite;
extern const dd_test_suite ui_core_events_suite;
extern const dd_test_suite ui_core_input_suite;
extern const dd_test_suite ui_core_commands_suite;
extern const dd_test_suite ui_core_bind_suite;
extern const dd_test_suite ui_core_paint_suite;
extern const dd_test_suite ui_core_snapshot_suite;
extern const dd_test_suite ui_core_agent_suite;
extern const dd_test_suite ui_core_diffractor_suite;
extern const dd_test_suite ui_core_generic_suite;

#endif
