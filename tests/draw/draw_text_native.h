// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system text engine's suite: the host of the system the tests run on, which a file of each system's own
// makes - DirectWrite on Windows, Pango on Linux, CoreText on macOS - and the suite that holds it to the seam.

#ifndef LIBDESKTOP_TESTS_DRAW_TEXT_NATIVE_H
#define LIBDESKTOP_TESTS_DRAW_TEXT_NATIVE_H

#include "draw_tests.h"

/* The system's host, its state one block from alloc. */
dd_status draw_test_native_host_create(const dd_allocator* alloc, draw_text_host* host);
void draw_test_native_host_destroy(draw_text_host* host, const dd_allocator* alloc);
/* The system's name for the host, for a test's notes. */
const char* draw_test_native_host_name(void);

extern const dd_test_suite draw_text_native_suite;

#endif
