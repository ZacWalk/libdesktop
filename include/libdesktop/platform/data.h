// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the packed results the platform hands out - text, bytes, and a list of paths - each one block that refers
// only inside itself (dd.h), made through a dd_pack: the caller's buffer first, then the caller's allocator. What the
// clipboard holds, what is dropped on a window, what a file dialog answers and how a drag ended are these. A block is
// read through the accessors below, which check every ref, so even a block read back from elsewhere cannot reach
// outside itself. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_DATA_H
#define LIBDESKTOP_PLATFORM_DATA_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The magic of each kind, as dd_block.magic, and the layout's version they share. */
enum
{
	PF_TEXT_MAGIC = 0x58544650,  /* "PFTX" */
	PF_BYTES_MAGIC = 0x59424650, /* "PFBY" */
	PF_PATHS_MAGIC = 0x41504650, /* "PFPA" */
	PF_DATA_VERSION = 1
};

/* Text: UTF-8, with a zero byte after it in the block. */
typedef struct pf_text_block
{
	dd_block header;
	dd_ref text;
} pf_text_block;

/* Bytes: a PNG as it came. */
typedef struct pf_bytes_block
{
	dd_block header;
	dd_ref bytes;
} pf_bytes_block;

/* What a list of paths is of. */
typedef enum pf_paths_kind
{
	PF_PATHS_FILES = 1, /* each is a path */
	PF_PATHS_TEXT,      /* each is text */
	PF_PATHS_URLS       /* each is an address */
} pf_paths_kind;

/* pf_paths_block.flags */
enum
{
	PF_PATHS_MOVE = 1u << 0,     /* the files were cut, to be moved where they are pasted or dropped */
	PF_PATHS_CANCELLED = 1u << 1 /* a dialog was closed with nothing chosen: there are no paths */
};

/* A list of paths, texts or addresses, in the order the system gave them, each followed by a zero byte in the block. */
typedef struct pf_paths_block
{
	dd_block header;
	dd_span items;   /* dd_ref records */
	uint32_t kind;   /* pf_paths_kind */
	uint32_t flags;  /* PF_PATHS_* */
	uint32_t filter; /* a file dialog's answer: the filter the paths were chosen under, from 0 */
	uint32_t effect; /* PF_DROP_* (drag.h): a paste's, the cut's move or the copy's copy; a drop's, those it offered */
} pf_paths_block;

/* bytes as a block of the kind - a posted payload, a copy kept - or null unless it is exactly one (dd_block_check). It
   lives in bytes. */
const pf_text_block* pf_text_check(dd_view_u8 bytes);
const pf_bytes_block* pf_bytes_check(dd_view_u8 bytes);
const pf_paths_block* pf_paths_check(dd_view_u8 bytes);

/* What a block holds; empty where a ref does not lie inside it. Valid as long as the block is. */
dd_string pf_text_string(const pf_text_block* block);
dd_view_u8 pf_bytes_view(const pf_bytes_block* block);
size_t pf_paths_count(const pf_paths_block* block);
/* The index-th item, from 0; empty past the last. */
dd_string pf_paths_at(const pf_paths_block* block, size_t index);

/* A block of each kind of what the caller holds, into pack: what a test, a fake backend or the application makes to
   post. DD_TOO_SMALL with pack->needed where there is neither room nor an allocator, DD_NO_MEMORY when the allocator
   refuses, and DD_TOO_LARGE past 4 GiB. On failure *out is untouched. */
dd_status pf_text_pack(dd_string text, dd_pack* pack, const pf_text_block** out);
dd_status pf_bytes_pack(dd_view_u8 bytes, dd_pack* pack, const pf_bytes_block** out);
dd_status pf_paths_pack(dd_view_string items, uint32_t kind, uint32_t flags, uint32_t filter, uint32_t effect,
                        dd_pack* pack, const pf_paths_block** out);

#ifdef __cplusplus
}
#endif

#endif
