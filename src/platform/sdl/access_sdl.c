// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: accessibility over SDL, for a provider to write: on Linux AT-SPI (or AccessKit, which covers both systems
// from one tree) and on macOS NSAccessibility, fed by the window's ui's snapshot, which the loop hands over after each
// frame and each change for a window that has set accessibility_wanted - which a provider does when assistive
// technology first asks. Until one is written nothing is wanted, a snapshot handed over is given straight back, and the
// capability bit is clear. It is fenced: it calls the system.

#include "sdl_internal.h"

bool pf_native_accessibility_wanted(const pf_native* native)
{
	return native != NULL && native->accessibility_wanted;
}

void pf_native_accessibility_update(pf_native* native, const ui_snapshot* snapshot)
{
	(void)native;
	const dd_allocator* alloc = pf_core_alloc();
	if (snapshot != NULL && alloc != NULL)
	{
		dd_block_free(&snapshot->block, alloc);
	}
}

void pf_native_accessibility_changed(pf_native* native, uint32_t change, uint32_t view, uint32_t id, uint64_t item)
{
	(void)native;
	(void)change;
	(void)view;
	(void)id;
	(void)item;
}

uint32_t sdl_access_caps(void)
{
	return 0;
}
