// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: text in a code page the system has no converter for in sys (encoding.h). POSIX sys converts none: the bytes are
// kept as they are, as a copy in arena, which is what encoding.h says of a code page with no converter. Its NFC is the
// Hangul composition alone.

#include "app_posix.h"
#include "libdesktop/sys/encoding.h"

dd_status sys_transcode_code_page(dd_view_u8 bytes, uint32_t codepage, dd_arena* arena, dd_string* text)
{
	(void)codepage;
	uint8_t* copy = dd_arena_alloc_uninit(arena, bytes.len != 0 ? bytes.len : 1, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (bytes.len != 0)
	{
		memcpy(copy, bytes.p, bytes.len);
	}
	*text = (dd_string){copy, bytes.len};
	return DD_OK;
}

// No normalizer to ask: the Hangul syllables composed from their jamo, and nothing else.
dd_status sys_normalize_system(dd_string text, dd_arena* arena, dd_string* normalized)
{
	return sys_compose_hangul(text, arena, normalized);
}
