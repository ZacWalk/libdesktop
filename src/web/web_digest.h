// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SHA-256, as sha256sum computes it, streamed - the hash a download's file is held to - and the hash of a file
// read through sys. Internal to web, and read by its tests: nothing here is public. C17 that also compiles as C++.

#ifndef LIBDESKTOP_WEB_DIGEST_H
#define LIBDESKTOP_WEB_DIGEST_H

#include "libdesktop/base.h"
#include "libdesktop/sys/file.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	WEB_SHA256_BYTES = 32
};

// A hash in progress: the state, the block not yet full, and the bytes hashed so far.
typedef struct web_sha256
{
	uint32_t state[8];
	uint8_t block[64];
	size_t block_size;
	uint64_t bytes;
} web_sha256;

void web_sha256_init(web_sha256* hash);
void web_sha256_update(web_sha256* hash, dd_view_u8 bytes);
// The digest of everything hashed so far. The hash may go on being updated afterwards.
void web_sha256_finish(const web_sha256* hash, uint8_t out[WEB_SHA256_BYTES]);

// The SHA-256 of the file at path, read in pieces. DD_IO where the file cannot be read.
dd_status web_file_sha256(dd_string path, uint8_t out[WEB_SHA256_BYTES]);
// The SHA-256 of the whole of an open file, read in pieces through it. DD_IO where it cannot be read.
dd_status web_open_file_sha256(const sys_file* file, uint8_t out[WEB_SHA256_BYTES]);

#ifdef __cplusplus
}
#endif

#endif
