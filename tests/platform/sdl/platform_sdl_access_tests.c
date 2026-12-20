// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: accessibility over SDL, which has no provider yet (access_sdl.c): the capability is clear, nothing is
// wanted, and a snapshot the loop hands over once a provider would want one is taken and given straight back - its
// block is the run's, which the test's allocator counts.

#include "platform_sdl.h"

#include "pf_internal.h"

#include <string.h>

static bool access_told(pt_fixture* f, void* ctx)
{
	(void)f;
	(void)ctx;
	const pf_window* w = pf_window_find(PT_MAIN);
	return w != NULL && w->access_told;
}

static void test_a_snapshot_with_no_provider_is_given_back(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	ld_size size;
	size.width = 320;
	size.height = 200;
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size));
	pt_settle(&f);
	DD_EXPECT_EQ_U64(t, 0, pf_capabilities() & PF_CAP_ACCESSIBILITY);
	pf_native* native = pt_sdl_native_of(PT_MAIN);
	DD_EXPECT(t, native != NULL && !pf_native_accessibility_wanted(native));
	DD_EXPECT(t, !access_told(&f, NULL));
	/* What a provider does when assistive technology first asks: the loop hands the tree over at the next pass. */
	if (native != NULL)
	{
		native->accessibility_wanted = true;
		DD_EXPECT(t, pt_pump_until(&f, access_told, NULL, PT_PATIENCE_MS));
		native->accessibility_wanted = false;
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static const dd_test_case cases[] = {
	{"no_provider", test_a_snapshot_with_no_provider_is_given_back},
};

const dd_test_suite pt_backend_access_suite = {"platform_sdl_access", cases, sizeof cases / sizeof cases[0]};
