// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a verified download - the file fetched from its publisher's host, held to what the publisher says of it, and
// put in place only then - and the application's updates folder. The file is staged beside its destination, so a failed
// download leaves nothing behind and no file of that name is replaced by one that is wrong. The platform's part - where
// the folder is, how paths join, what a file is held to - is in web_download_win.c or web_download_posix.c.

#include "web_digest.h"
#include "web_internal.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// The longest name a log line or an error carries, and the room a line has for one.
enum
{
	DOWNLOAD_NAME_CHARS = 512,
	DOWNLOAD_LINE_BYTES = 1024,
};
// The largest digest file a publisher may serve, and the most header bytes a download's answer may carry, which bounds
// the answer packed in the arena.
enum
{
	DOWNLOAD_DIGEST_MAX_BYTES = 1024,
	DOWNLOAD_HEADER_MAX_BYTES = 65536,
};

// What a download writes its file through: each piece at the end of what it holds so far.
typedef struct download_sink
{
	sys_file file;
	bool open;
	uint64_t written;
	dd_status flush_status;
	const sys_cancel* cancel;
} download_sink;

static bool is_unreserved(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
	       c == '.' || c == '~';
}

static bool is_blank(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int32_t hex_value(const uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

// The text of a name, cut to what a line holds, between prefix and suffix, written into out.
static void name_text(char* out, const size_t capacity, const char* prefix, const dd_string name, const char* suffix)
{
	const size_t length = name.len < DOWNLOAD_NAME_CHARS ? name.len : DOWNLOAD_NAME_CHARS;
	const char* const bytes = length != 0 ? (const char*)name.p : "";
	snprintf(out, capacity, "%s%.*s%s", prefix, (int)length, bytes, suffix);
}

static void log_text(const web_log* log, const char* text)
{
	if (log->write != NULL)
	{
		log->write(log->ctx, dd_string_cstr(text));
	}
}

static void log_named(const web_log* log, const char* prefix, const dd_string name, const char* suffix)
{
	char text[DOWNLOAD_LINE_BYTES];
	name_text(text, sizeof text, prefix, name, suffix);
	log_text(log, text);
}

// Fails with status and text, which the log is given as well, so the log says why a download fails.
static dd_status fail_text(const web_log* log, dd_error* error, const dd_status status, const char* text)
{
	log_text(log, text);
	return web_fail(error, status, text);
}

static dd_status fail_named(const web_log* log, dd_error* error, const dd_status status, const char* prefix,
                            const dd_string name, const char* suffix)
{
	char text[DOWNLOAD_LINE_BYTES];
	name_text(text, sizeof text, prefix, name, suffix);
	return fail_text(log, error, status, text);
}

// The digest a publisher serves beside a file, as sha256sum writes it: the digest in hex, then perhaps a name.
static bool parse_digest(const dd_view_u8 text, uint8_t digest[WEB_SHA256_BYTES])
{
	size_t start = 0;
	while (start < text.len && is_blank(text.p[start]))
	{
		++start;
	}
	size_t end = start;
	while (end < text.len && !is_blank(text.p[end]))
	{
		++end;
	}
	if (end - start != WEB_SHA256_BYTES * 2)
	{
		return false;
	}

	for (size_t i = 0; i < WEB_SHA256_BYTES; ++i)
	{
		const int32_t high = hex_value(text.p[start + 2 * i]);
		const int32_t low = hex_value(text.p[start + 2 * i + 1]);
		if (high < 0 || low < 0)
		{
			return false;
		}
		digest[i] = (uint8_t)(high << 4 | low);
	}
	return true;
}

dd_status web_file_verify_sha256(const dd_string path, const dd_string expected, dd_error* error)
{
	uint8_t want[WEB_SHA256_BYTES];
	uint8_t actual[WEB_SHA256_BYTES];
	if (expected.p == NULL || expected.len != sizeof want * 2 || !parse_digest(dd_string_bytes(expected), want))
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("expected a 64-digit hexadecimal SHA-256"));
	}
	if (web_file_sha256(path, actual) != DD_OK)
	{
		return dd_fail(error, DD_IO, dd_string_cstr("cannot read the file for SHA-256 verification"));
	}
	if (memcmp(want, actual, sizeof want) != 0)
	{
		return dd_fail(error, DD_MALFORMED, dd_string_cstr("the file's SHA-256 does not match"));
	}
	return DD_OK;
}

// The path of name in folder, joined with the platform's separator, made in arena.
static dd_status join_path(const dd_string folder, const dd_string name, dd_arena* arena, dd_string* out)
{
	web_buf b;
	web_buf_init(&b, arena);
	dd_status status = web_buf_put_string(&b, folder);
	const bool has_separator = folder.len != 0 && (folder.p[folder.len - 1] == '/' || folder.p[folder.len - 1] == '\\');
	if (status == DD_OK && folder.len != 0 && !has_separator)
	{
		status = web_buf_put_byte(&b, (uint8_t)web_path_separator());
	}
	if (status == DD_OK)
	{
		status = web_buf_put_string(&b, name);
	}
	if (status != DD_OK)
	{
		return status;
	}
	return web_buf_finish(&b, out);
}

// Percent-encodes file_name as a root URL path segment, followed by suffix, made in arena.
static dd_status encode_path_segment(const dd_string name, const char* suffix, dd_arena* arena, dd_string* out)
{
	static const char hex_digits[] = "0123456789ABCDEF";
	web_buf b;
	web_buf_init(&b, arena);
	dd_status status = web_buf_put_byte(&b, '/');
	for (size_t i = 0; status == DD_OK && i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		if (is_unreserved(c))
		{
			status = web_buf_put_byte(&b, c);
		}
		else if (web_buf_put_byte(&b, '%') != DD_OK || web_buf_put_byte(&b, (uint8_t)hex_digits[c >> 4]) != DD_OK ||
		         web_buf_put_byte(&b, (uint8_t)hex_digits[c & 15]) != DD_OK)
		{
			status = b.status;
		}
	}
	if (status == DD_OK && suffix[0] != '\0')
	{
		status = web_buf_put_string(&b, dd_string_cstr(suffix));
	}
	if (status != DD_OK)
	{
		return status;
	}
	return web_buf_finish(&b, out);
}

// A name, random and in folder, for the file a download is written to before it verifies. It keeps the file's
// extension, so the staged file has the type of the file it becomes.
static dd_status stage_path(const dd_string folder, const dd_string file_name, dd_arena* arena, dd_string* out,
                            dd_error* error)
{
	uint8_t random[16];
	dd_error serr;
	memset(&serr, 0, sizeof serr);
	if (sys_random_bytes(dd_slice_u8_make(random, sizeof random), &serr) != DD_OK)
	{
		return web_fail(error, DD_IO, "no random name for the download's file");
	}

	char hex[2 * sizeof random + 1];
	for (size_t i = 0; i < sizeof random; ++i)
	{
		snprintf(hex + 2 * i, 3, "%02" PRIx32, (uint32_t)random[i]);
	}
	hex[2 * sizeof random] = '\0';

	web_buf b;
	web_buf_init(&b, arena);
	dd_status status = web_buf_put_string(&b, dd_string_cstr(hex));
	size_t dot = file_name.len;
	for (size_t i = file_name.len; i-- > 0;)
	{
		if (file_name.p[i] == '.')
		{
			dot = i;
			break;
		}
	}
	if (status == DD_OK && dot != file_name.len && dot != 0)
	{
		status = web_buf_put(&b, ld_view_u8_make(file_name.p + dot, file_name.len - dot));
	}
	dd_string staged_name = ld_string_make(NULL, 0);
	if (status == DD_OK)
	{
		status = web_buf_finish(&b, &staged_name);
	}
	if (status != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the download's file name");
	}
	status = join_path(folder, staged_name, arena, out);
	if (status != DD_OK)
	{
		return web_fail(error, status, "no memory for the download's file name");
	}
	return DD_OK;
}

// The digest the publisher serves beside the file. It is asked for before the file, so a host that publishes none is
// not asked for the file.
static dd_status fetch_digest(web_host* host, const web_download* download, dd_arena* arena,
                              uint8_t digest[WEB_SHA256_BYTES], dd_error* error)
{
	dd_string digest_path = ld_string_make(NULL, 0);
	dd_status status = encode_path_segment(download->file_name, ".sha256", arena, &digest_path);
	if (status != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the digest's name");
	}

	web_request req;
	memset(&req, 0, sizeof req);
	req.path = digest_path;
	req.max_response_bytes = DOWNLOAD_DIGEST_MAX_BYTES;
	req.max_header_bytes = DOWNLOAD_HEADER_MAX_BYTES;
	req.cancel = download->cancel;
	// The digest's answer is small, and is packed into the arena.
	const size_t room_bytes = DOWNLOAD_DIGEST_MAX_BYTES + DOWNLOAD_HEADER_MAX_BYTES * 2 + 4096;
	const dd_slice_u8 room = dd_slice_u8_make((uint8_t*)dd_arena_alloc(arena, room_bytes, 8), room_bytes);
	if (room.p == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the digest");
	}
	dd_pack pack = dd_pack_into(room);
	const web_response* response = NULL;
	status = web_send(host, &req, arena, &pack, &response, error);
	if (status != DD_OK)
	{
		return status;
	}

	const int32_t code = response->status;
	const bool parsed = code == 200 && parse_digest(web_response_body(response), digest);
	if (!parsed)
	{
		char text[DOWNLOAD_LINE_BYTES];
		name_text(text, sizeof text, "no usable SHA-256 is published for ", download->file_name, "");
		return web_fail(error, DD_NOT_FOUND, text);
	}
	return DD_OK;
}

static dd_status sink_write(void* ctx, const dd_view_u8 bytes)
{
	download_sink* const sink = (download_sink*)ctx;
	if (sys_cancel_requested(sink->cancel))
	{
		return DD_IO;
	}
	size_t offset = 0;
	while (offset < bytes.len)
	{
		dd_view_u8 piece;
		piece.p = bytes.p + offset;
		piece.len = bytes.len - offset;
		size_t done = 0;
		dd_error serr;
		memset(&serr, 0, sizeof serr);
		if (sys_file_write_at(&sink->file, sink->written, piece, &done, &serr) != DD_OK || done == 0)
		{
			return DD_IO;
		}
		sink->written += done;
		offset += done;
	}
	return DD_OK;
}

static void close_sink(download_sink* sink)
{
	if (sink->open)
	{
		sys_file_close(&sink->file);
		sink->open = false;
	}
}

// A complete file is flushed and stays open: the handle that wrote it, which lets no one else write it, is the one it
// is verified through and held by until it is put in place.
static void sink_finish(void* ctx, const bool complete)
{
	download_sink* const sink = (download_sink*)ctx;
	if (complete && sink->open)
	{
		dd_error serr;
		memset(&serr, 0, sizeof serr);
		sink->flush_status = sys_file_flush(&sink->file, &serr);
		return;
	}
	close_sink(sink);
}

// Removes a file a download made and no longer keeps, closing the sink's handle on it first. One that cannot be removed
// is left where it is.
static void discard_staged(download_sink* sink, const dd_string path)
{
	close_sink(sink);
	dd_error serr;
	memset(&serr, 0, sizeof serr);
	(void)sys_path_delete(dd_string_make(path.p, path.len), &serr);
}

// Downloads the file into folder, staged there, and verifies it; the path it is put at is written to path.
static dd_status download_into(web_host* host, const web_download* download, const dd_string folder, dd_arena* arena,
                               dd_string* path, dd_error* error)
{
	const web_log* const log = &download->log;
	const bool digested = web_download_needs_digest();
	uint8_t expected[WEB_SHA256_BYTES] = {0};
	if (digested)
	{
		const dd_status fetched = fetch_digest(host, download, arena, expected, error);
		if (fetched != DD_OK)
		{
			if (sys_cancel_requested(download->cancel))
			{
				return DD_OK;
			}
			if (fetched == DD_NOT_FOUND)
			{
				log_named(log, "", download->file_name, " has no published SHA-256");
			}
			else
			{
				log_named(log, "could not fetch the digest of ", download->file_name, "");
			}
			return fetched;
		}
	}

	dd_string staged = ld_string_make(NULL, 0);
	dd_status status = stage_path(folder, download->file_name, arena, &staged, error);
	if (status != DD_OK)
	{
		return status;
	}

	dd_string request_path = ld_string_make(NULL, 0);
	status = encode_path_segment(download->file_name, "", arena, &request_path);
	if (status != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the download's URL");
	}

	download_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.flush_status = DD_OK;
	sink.cancel = download->cancel;
	dd_error file_error;
	memset(&file_error, 0, sizeof file_error);
	// Others may read the staged file, and it may be renamed into place while open, but no one else may write it: the
	// bytes verified are the bytes put in place. POSIX does not enforce the share mode; there the hash is read through
	// this handle, and the folder is the user's own.
	const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_CREATE_NEW, SYS_SHARE_READ | SYS_SHARE_DELETE,
	                            0, true};
	const dd_status opened = sys_file_open(dd_string_make(staged.p, staged.len), mode, &sink.file, &file_error);
	if (opened != DD_OK)
	{
		return fail_named(log, error, opened, "could not make ", staged, "");
	}
	sink.open = true;

	web_request req;
	memset(&req, 0, sizeof req);
	req.path = request_path;
	req.sink.ctx = &sink;
	req.sink.write = sink_write;
	req.sink.finish = sink_finish;
	req.cancel = download->cancel;
	req.max_header_bytes = DOWNLOAD_HEADER_MAX_BYTES;
	// The body goes to the file, so the answer is its headers alone, packed into the arena.
	const size_t room_bytes = DOWNLOAD_HEADER_MAX_BYTES * 2 + 4096;
	const dd_slice_u8 room = dd_slice_u8_make((uint8_t*)dd_arena_alloc(arena, room_bytes, 8), room_bytes);
	dd_pack pack = dd_pack_into(room);
	const web_response* response = NULL;
	status = room.p != NULL ? web_send(host, &req, arena, &pack, &response, error)
	                        : web_fail(error, DD_NO_MEMORY, "no memory for the download's answer");
	if (status == DD_OK && !sink.open)
	{
		status = fail_named(log, error, DD_IO, "could not keep ", download->file_name, " open");
	}
	if (status == DD_OK && sink.flush_status != DD_OK)
	{
		status = fail_named(log, error, sink.flush_status, "could not flush ", download->file_name, "");
	}
	if (status != DD_OK)
	{
		discard_staged(&sink, staged);
		if (sys_cancel_requested(download->cancel))
		{
			return DD_OK;
		}
		if (sink.flush_status == DD_OK)
		{
			log_named(log, "could not download ", download->file_name, "");
		}
		return status;
	}
	LD_CHECK(response != NULL);
	const int32_t code = response->status;
	if (sys_cancel_requested(download->cancel))
	{
		discard_staged(&sink, staged);
		return DD_OK;
	}
	if (code != 200)
	{
		discard_staged(&sink, staged);
		char answered[64];
		snprintf(answered, sizeof answered, " was answered with status %" PRId32, code);
		return fail_named(log, error, DD_IO, "", download->file_name, answered);
	}

	if (digested)
	{
		uint8_t actual[WEB_SHA256_BYTES] = {0};
		const bool hashed = web_open_file_sha256(&sink.file, actual) == DD_OK;
		if (!hashed || memcmp(actual, expected, sizeof actual) != 0)
		{
			discard_staged(&sink, staged);
			return fail_named(log, error, DD_IO, "", download->file_name, " does not match its published SHA-256");
		}
	}
	else
	{
		dd_error reason;
		memset(&reason, 0, sizeof reason);
		status = web_download_check_signature(staged, &sink.file, download->expected_signer, arena, &reason);
		if (status != DD_OK)
		{
			discard_staged(&sink, staged);
			log_text(log, reason.text);
			if (error != NULL)
			{
				*error = reason;
			}
			return status;
		}
	}
	if (sys_cancel_requested(download->cancel))
	{
		discard_staged(&sink, staged);
		return DD_OK;
	}

	dd_string destination = ld_string_make(NULL, 0);
	status = join_path(folder, download->file_name, arena, &destination);
	if (status != DD_OK)
	{
		discard_staged(&sink, staged);
		return status;
	}
	dd_error place_error;
	memset(&place_error, 0, sizeof place_error);
	const dd_status placed = sys_path_replace(dd_string_make(staged.p, staged.len),
	                                          dd_string_make(destination.p, destination.len), &place_error);
	if (placed != DD_OK)
	{
		discard_staged(&sink, staged);
		return fail_named(log, error, placed, "could not place ", download->file_name, "");
	}
	close_sink(&sink);
	*path = destination;
	return DD_OK;
}

// Writes text into out as *copy: DD_TOO_SMALL, writing nothing, when out is shorter.
static dd_status copy_out(const dd_string text, const dd_slice_u8 out, dd_string* copy, dd_error* error)
{
	if (text.len > out.len)
	{
		return web_fail(error, DD_TOO_SMALL, "the path is longer than its storage");
	}
	if (text.len != 0)
	{
		memcpy(out.p, text.p, text.len);
	}
	*copy = dd_string_make(out.p, text.len);
	return DD_OK;
}

dd_status web_updates_folder(const sys_app* app, dd_arena* scratch, const dd_slice_u8 out, dd_string* folder,
                             dd_error* error)
{
	if (app == NULL || scratch == NULL || folder == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no application to name the folder for");
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_string made = ld_string_make(NULL, 0);
	dd_status status = web_platform_updates_folder(app, scratch, &made, error);
	if (status == DD_OK && made.len > out.len)
	{
		status = web_fail(error, DD_TOO_SMALL, "the path is longer than its storage");
	}
	if (status == DD_OK)
	{
		status = sys_dir_create_chain(made, error);
	}
	if (status == DD_OK)
	{
		status = copy_out(made, out, folder, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status web_download_and_verify(const web_download* download, dd_arena* scratch, const dd_slice_u8 out,
                                  dd_string* path, dd_error* error)
{
	if (download == NULL || scratch == NULL || path == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no download to make");
	}
	*path = ld_string_make(NULL, 0);
	const web_log* const log = &download->log;

	if (!sys_name_is_valid(download->file_name))
	{
		return fail_named(log, error, DD_INVALID_ARGUMENT, "not a download to make: ", download->file_name, "");
	}
	if (!web_download_needs_digest() && download->expected_signer.len == 0)
	{
		return fail_text(log, error, DD_INVALID_ARGUMENT, "no publisher to check the signature against");
	}
	if (download->folder.len == 0 && download->app == NULL)
	{
		return fail_text(log, error, DD_INVALID_ARGUMENT, "no folder or application for the download");
	}
	if (sys_cancel_requested(download->cancel))
	{
		return DD_OK;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_arena* const arena = scratch;
	dd_string folder = download->folder;
	dd_status status = DD_OK;
	if (folder.len == 0)
	{
		status = web_platform_updates_folder(download->app, arena, &folder, error);
	}

	// The path the file is put at must fit out before any folder is made or anything is fetched.
	dd_string destination = ld_string_make(NULL, 0);
	if (status == DD_OK)
	{
		status = join_path(folder, download->file_name, arena, &destination);
		if (status != DD_OK)
		{
			web_fail(error, status, "no memory for the download's path");
		}
	}
	if (status == DD_OK && destination.len > out.len)
	{
		status = web_fail(error, DD_TOO_SMALL, "the path is longer than its storage");
	}
	if (status == DD_OK)
	{
		status = sys_dir_create_chain(folder, error);
		if (status != DD_OK)
		{
			status = fail_named(log, error, status, "could not make ", folder, "");
		}
	}

	web_host* host = NULL;
	if (status == DD_OK)
	{
		const size_t size = web_host_size(&download->host);
		uint8_t* const block = size != 0 ? (uint8_t*)dd_arena_alloc(arena, size, 8) : NULL;
		status = block != NULL ? web_host_init(dd_slice_u8_make(block, size), &download->host, &host, error)
		                       : web_fail(error, size == 0 ? DD_INVALID_ARGUMENT : DD_NO_MEMORY,
		                                  "the download's host cannot be made");
	}
	if (status == DD_OK)
	{
		dd_string placed = ld_string_make(NULL, 0);
		status = download_into(host, download, folder, arena, &placed, error);
		web_host_fini(host);
		if (status == DD_OK && placed.len != 0)
		{
			status = copy_out(placed, out, path, error);
		}
	}
	dd_arena_restore(scratch, mark);
	return status;
}
