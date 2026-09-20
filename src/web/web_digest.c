// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SHA-256, streamed, and the hash of a file read through sys. Portable C: the file is read with sys's calls.

#include "web_digest.h"
#include "web_internal.h"

#include "libdesktop/sys/file.h"

#include <string.h>

static const uint32_t round_constants[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
                                             0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
                                             0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
                                             0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
                                             0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
                                             0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
                                             0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
                                             0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
                                             0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
                                             0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
                                             0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static uint32_t rotate_right(const uint32_t value, const uint32_t amount)
{
	return (value >> amount) | (value << (32 - amount));
}

static void transform(web_sha256* hash, const uint8_t* block)
{
	uint32_t words[64];
	for (size_t i = 0; i < 16; ++i)
	{
		const size_t offset = i * 4;
		words[i] = (uint32_t)block[offset] << 24 | (uint32_t)block[offset + 1] << 16 |
		           (uint32_t)block[offset + 2] << 8 | (uint32_t)block[offset + 3];
	}
	for (size_t i = 16; i < 64; ++i)
	{
		const uint32_t s0 = rotate_right(words[i - 15], 7) ^ rotate_right(words[i - 15], 18) ^ (words[i - 15] >> 3);
		const uint32_t s1 = rotate_right(words[i - 2], 17) ^ rotate_right(words[i - 2], 19) ^ (words[i - 2] >> 10);
		words[i] = words[i - 16] + s0 + words[i - 7] + s1;
	}

	uint32_t a = hash->state[0];
	uint32_t b = hash->state[1];
	uint32_t c = hash->state[2];
	uint32_t d = hash->state[3];
	uint32_t e = hash->state[4];
	uint32_t f = hash->state[5];
	uint32_t g = hash->state[6];
	uint32_t h = hash->state[7];
	for (size_t i = 0; i < 64; ++i)
	{
		const uint32_t sum1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
		const uint32_t choice = (e & f) ^ (~e & g);
		const uint32_t t1 = h + sum1 + choice + round_constants[i] + words[i];
		const uint32_t sum0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
		const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
		const uint32_t t2 = sum0 + majority;
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	hash->state[0] += a;
	hash->state[1] += b;
	hash->state[2] += c;
	hash->state[3] += d;
	hash->state[4] += e;
	hash->state[5] += f;
	hash->state[6] += g;
	hash->state[7] += h;
}

void web_sha256_init(web_sha256* hash)
{
	static const uint32_t initial[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
	                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	memcpy(hash->state, initial, sizeof initial);
	memset(hash->block, 0, sizeof hash->block);
	hash->block_size = 0;
	hash->bytes = 0;
}

void web_sha256_update(web_sha256* hash, const dd_view_u8 bytes)
{
	hash->bytes += bytes.len;
	const uint8_t* data = bytes.p;
	size_t remaining = bytes.len;
	while (remaining != 0)
	{
		const size_t room = sizeof hash->block - hash->block_size;
		const size_t copied = room < remaining ? room : remaining;
		memcpy(hash->block + hash->block_size, data, copied);
		hash->block_size += copied;
		data += copied;
		remaining -= copied;
		if (hash->block_size == sizeof hash->block)
		{
			transform(hash, hash->block);
			hash->block_size = 0;
		}
	}
}

void web_sha256_finish(const web_sha256* hash, uint8_t out[WEB_SHA256_BYTES])
{
	web_sha256 copy = *hash;
	copy.block[copy.block_size++] = 0x80;
	if (copy.block_size > 56)
	{
		memset(copy.block + copy.block_size, 0, sizeof copy.block - copy.block_size);
		transform(&copy, copy.block);
		copy.block_size = 0;
	}
	memset(copy.block + copy.block_size, 0, 56 - copy.block_size);
	const uint64_t bits = copy.bytes * 8;
	for (size_t i = 0; i < 8; ++i)
	{
		copy.block[56 + i] = (uint8_t)(bits >> (56 - i * 8));
	}
	transform(&copy, copy.block);

	for (size_t i = 0; i < 8; ++i)
	{
		out[i * 4] = (uint8_t)(copy.state[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(copy.state[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(copy.state[i] >> 8);
		out[i * 4 + 3] = (uint8_t)copy.state[i];
	}
}

dd_status web_file_sha256(const dd_string path, uint8_t out[WEB_SHA256_BYTES])
{
	dd_error error;
	memset(&error, 0, sizeof error);
	sys_file file;
	memset(&file, 0, sizeof file);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	if (sys_file_open(dd_string_make(path.p, path.len), mode, &file, &error) != DD_OK)
	{
		return DD_IO;
	}
	const dd_status hashed = web_open_file_sha256(&file, out);
	sys_file_close(&file);
	return hashed;
}

dd_status web_open_file_sha256(const sys_file* file, uint8_t out[WEB_SHA256_BYTES])
{
	dd_error error;
	memset(&error, 0, sizeof error);
	web_sha256 hash;
	web_sha256_init(&hash);
	uint8_t chunk[8192];
	uint64_t offset = 0;
	for (;;)
	{
		size_t done = 0;
		if (sys_file_read_at(file, offset, dd_slice_u8_make(chunk, sizeof chunk), &done, &error) != DD_OK)
		{
			return DD_IO;
		}
		if (done == 0)
		{
			break;
		}
		web_sha256_update(&hash, ld_view_u8_make(chunk, done));
		offset += done;
	}
	web_sha256_finish(&hash, out);
	return DD_OK;
}
