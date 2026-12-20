// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the packed results the platform hands out - text, bytes and lists of paths - made through dd.h's two-pass
// packer and read through accessors that check every ref against the block.

#include "libdesktop/platform/data.h"

#include <string.h>

_Static_assert(sizeof(pf_text_block) == 24, "a text block's record is its header and one ref");
_Static_assert(sizeof(pf_bytes_block) == 24, "a bytes block's record is its header and one ref");
_Static_assert(sizeof(pf_paths_block) == 40, "a paths block's record is its header, a span and four words");

/* ---- Reading ----------------------------------------------------------------------------------------------------- */

const pf_text_block* pf_text_check(dd_view_u8 bytes)
{
	const dd_block* b = dd_block_check(bytes, PF_TEXT_MAGIC, PF_DATA_VERSION);
	return b != NULL && b->size >= sizeof(pf_text_block) ? (const pf_text_block*)(const void*)b : NULL;
}

const pf_bytes_block* pf_bytes_check(dd_view_u8 bytes)
{
	const dd_block* b = dd_block_check(bytes, PF_BYTES_MAGIC, PF_DATA_VERSION);
	return b != NULL && b->size >= sizeof(pf_bytes_block) ? (const pf_bytes_block*)(const void*)b : NULL;
}

const pf_paths_block* pf_paths_check(dd_view_u8 bytes)
{
	const dd_block* b = dd_block_check(bytes, PF_PATHS_MAGIC, PF_DATA_VERSION);
	return b != NULL && b->size >= sizeof(pf_paths_block) ? (const pf_paths_block*)(const void*)b : NULL;
}

dd_string pf_text_string(const pf_text_block* block)
{
	if (block == NULL || block->header.magic != PF_TEXT_MAGIC)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_block_string(&block->header, block->text);
}

dd_view_u8 pf_bytes_view(const pf_bytes_block* block)
{
	if (block == NULL || block->header.magic != PF_BYTES_MAGIC)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_block_bytes(&block->header, block->bytes);
}

static const dd_ref* paths_items(const pf_paths_block* block, size_t* count)
{
	*count = 0;
	if (block == NULL || block->header.magic != PF_PATHS_MAGIC)
	{
		return NULL;
	}
	return (const dd_ref*)dd_block_array(&block->header, block->items, sizeof(dd_ref), _Alignof(dd_ref), count);
}

size_t pf_paths_count(const pf_paths_block* block)
{
	size_t count = 0;
	(void)paths_items(block, &count);
	return count;
}

dd_string pf_paths_at(const pf_paths_block* block, size_t index)
{
	size_t count = 0;
	const dd_ref* items = paths_items(block, &count);
	if (items == NULL || index >= count)
	{
		return dd_string_make(NULL, 0);
	}
	dd_ref r;
	memcpy(&r, &items[index], sizeof r);
	return dd_block_string(&block->header, r);
}

/* ---- Making ------------------------------------------------------------------------------------------------------ */

static void layout_text(dd_packer* p, const void* draft)
{
	const dd_string* text = (const dd_string*)draft;
	const dd_ref head = dd_pack_space(p, sizeof(pf_text_block), 8);
	const dd_ref body = dd_pack_string(p, *text);
	pf_text_block* b = (pf_text_block*)dd_packer_at(p, head);
	if (b != NULL)
	{
		b->text = body;
	}
}

static void layout_bytes(dd_packer* p, const void* draft)
{
	const dd_view_u8* bytes = (const dd_view_u8*)draft;
	const dd_ref head = dd_pack_space(p, sizeof(pf_bytes_block), 8);
	const dd_ref body = dd_pack_bytes(p, *bytes);
	pf_bytes_block* b = (pf_bytes_block*)dd_packer_at(p, head);
	if (b != NULL)
	{
		b->bytes = body;
	}
}

typedef struct paths_draft
{
	dd_view_string items;
	uint32_t kind;
	uint32_t flags;
	uint32_t filter;
	uint32_t effect;
} paths_draft;

static void layout_paths(dd_packer* p, const void* draft)
{
	const paths_draft* d = (const paths_draft*)draft;
	const dd_ref head = dd_pack_space(p, sizeof(pf_paths_block), 8);
	const dd_span items = dd_pack_array(p, d->items.len, sizeof(dd_ref), _Alignof(dd_ref));
	dd_ref* refs = (dd_ref*)dd_packer_records(p, items);
	for (size_t i = 0; i < d->items.len; ++i)
	{
		const dd_ref r = dd_pack_string(p, d->items.p[i]);
		if (refs != NULL)
		{
			memcpy(&refs[i], &r, sizeof r);
		}
	}
	pf_paths_block* b = (pf_paths_block*)dd_packer_at(p, head);
	if (b != NULL)
	{
		b->items = items;
		b->kind = d->kind;
		b->flags = d->flags;
		b->filter = d->filter;
		b->effect = d->effect;
	}
}

dd_status pf_text_pack(dd_string text, dd_pack* pack, const pf_text_block** out)
{
	const dd_block* b = NULL;
	const dd_status status = dd_pack_make(layout_text, &text, PF_TEXT_MAGIC, PF_DATA_VERSION, pack, &b);
	if (status == DD_OK)
	{
		*out = (const pf_text_block*)(const void*)b;
	}
	return status;
}

dd_status pf_bytes_pack(dd_view_u8 bytes, dd_pack* pack, const pf_bytes_block** out)
{
	const dd_block* b = NULL;
	const dd_status status = dd_pack_make(layout_bytes, &bytes, PF_BYTES_MAGIC, PF_DATA_VERSION, pack, &b);
	if (status == DD_OK)
	{
		*out = (const pf_bytes_block*)(const void*)b;
	}
	return status;
}

dd_status pf_paths_pack(dd_view_string items, uint32_t kind, uint32_t flags, uint32_t filter, uint32_t effect,
                        dd_pack* pack, const pf_paths_block** out)
{
	paths_draft draft;
	draft.items = items;
	draft.kind = kind;
	draft.flags = flags;
	draft.filter = filter;
	draft.effect = effect;
	const dd_block* b = NULL;
	const dd_status status = dd_pack_make(layout_paths, &draft, PF_PATHS_MAGIC, PF_DATA_VERSION, pack, &b);
	if (status == DD_OK)
	{
		*out = (const pf_paths_block*)(const void*)b;
	}
	return status;
}
