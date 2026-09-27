// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the log (log.h). One block holds the instance: its state, the table of distinct messages SYS_LOG_ONCE has
// logged, the line being formatted, the path of the file, and a ring of the latest lines for a reader. A line is
// formatted in that block and written with one positional write, so a line costs no allocation. A line of usual length
// is copied to the writer's stack and its place in the file reserved under the lock, and the disk write is made after
// the lock is let go, so a slow disk holds up only the thread that logged.

#include "app_internal.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
	SYS_LOG_MAGIC = 0x4c4f4721,
	SYS_LOG_PATH_MAX = 4352,
	SYS_LOG_MIN_LINE = 64,
	SYS_LOG_CONTEXT_COLUMNS = 32,
	// A kept line's record in the ring: its length in four bytes, then its text.
	SYS_LOG_RECORD_HEADER = 4,
	// The longest line written to the file outside the lock; a longer one is written under it.
	SYS_LOG_OUTSIDE_LINE = 1024
};

// A line to write to the file once the lock is let go: its bytes and the place reserved for them.
typedef struct sys_log_pending
{
	uint64_t at;
	size_t len;
	uint8_t bytes[SYS_LOG_OUTSIDE_LINE];
} sys_log_pending;

struct sys_log
{
	uint32_t magic;
	size_t size; // the block's, for destroy
	sys_log_config config;
	sys_mutex lock;
	sys_mutex* lock_ptr; // points at lock so const getters can take it shared without casting away const
	sys_file file;
	bool open;
	uint32_t truncated; // atomic so sys_log_truncated is lock-free
	uint32_t writing;   // atomic: the writes made outside the lock that have not finished; close waits for them
	uint64_t offset;    // the bytes the file holds
	size_t counted;     // the text counted against max_bytes
	uint64_t start_ns;  // the first line's time: the milliseconds are since then
	sys_log_observer_fn observer;
	void* observer_ctx;
	uint64_t* once; // hashes of the distinct messages SYS_LOG_ONCE has logged
	size_t once_count;
	uint8_t* line; // the line being formatted: config.line_bytes
	uint8_t* ring; // the kept lines: config.keep_bytes, records from ring_head, ring_used bytes of them
	size_t ring_head;
	size_t ring_used;
	uint64_t first_number; // the number of the oldest line kept; next_number when none is
	uint64_t next_number;  // the number the next line takes: 1 for the first
	uint64_t cache_number; // cached cursor line number (0 = invalid) for O(1) sequential sys_log_read
	size_t cache_at;       // byte offset in ring for cache_number
	size_t path_len;
	uint8_t path[SYS_LOG_PATH_MAX];
	size_t previous_len;
	uint8_t previous[SYS_LOG_PATH_MAX];
};

// The block's parts, at 8-byte boundaries: the struct, the once table, the line and the ring. False when it does not fit.
static bool sys_log_layout(const sys_log_config* config, size_t* once_at, size_t* line_at, size_t* ring_at,
                           size_t* total)
{
	const size_t line = config->line_bytes < SYS_LOG_MIN_LINE ? (size_t)SYS_LOG_MIN_LINE : config->line_bytes;
	size_t at;
	size_t bytes;
	if (!dd_align_size(sizeof(sys_log), 8, &at))
	{
		return false;
	}
	*once_at = at;
	if (!dd_mul_size(config->once_capacity, sizeof(uint64_t), &bytes) || !dd_add_size(at, bytes, &at))
	{
		return false;
	}
	*line_at = at;
	if (!dd_add_size(at, line, &at) || !dd_align_size(at, 8, &at))
	{
		return false;
	}
	*ring_at = at;
	if (!dd_add_size(at, config->keep_bytes, &at) || !dd_align_size(at, 8, &at))
	{
		return false;
	}
	*total = at;
	return true;
}

size_t sys_log_size(const sys_log_config* config)
{
	size_t once_at;
	size_t line_at;
	size_t ring_at;
	size_t total;
	if (config == NULL || config->max_bytes == 0 || !sys_log_layout(config, &once_at, &line_at, &ring_at, &total))
	{
		return 0;
	}
	return total;
}

dd_status sys_log_init(dd_slice_u8 block, const sys_log_config* config, sys_log** out)
{
	size_t once_at;
	size_t line_at;
	size_t ring_at;
	size_t total;
	sys_log* log;
	if (config == NULL || out == NULL || config->max_bytes == 0 ||
	    !sys_log_layout(config, &once_at, &line_at, &ring_at, &total))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (block.p == NULL || block.len < total || ((uintptr_t)block.p & 7u) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(block.p, 0, total);
	log = (sys_log*)(void*)block.p;
	log->magic = SYS_LOG_MAGIC;
	log->size = total;
	log->config = *config;
	log->lock_ptr = &log->lock;
	if (log->config.line_bytes < SYS_LOG_MIN_LINE)
	{
		log->config.line_bytes = SYS_LOG_MIN_LINE;
	}
	log->once = (uint64_t*)(void*)(block.p + once_at);
	log->line = block.p + line_at;
	log->ring = block.p + ring_at;
	log->first_number = 1;
	log->next_number = 1;
	log->start_ns = sys_monotonic_ns();
	*out = log;
	return DD_OK;
}

dd_status sys_log_create(const sys_log_config* config, const dd_allocator* alloc, sys_log** out)
{
	const size_t size = sys_log_size(config);
	uint8_t* block;
	dd_status status;
	if (size == 0 || out == NULL || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = sys_log_init(dd_slice_u8_make(block, size), config, out);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
	}
	return status;
}

void sys_log_destroy(sys_log* log, const dd_allocator* alloc)
{
	size_t size;
	if (log == NULL)
	{
		return;
	}
	sys_log_close(log);
	sys_mutex_lock_exclusive(&log->lock);
	log->magic = 0;
	size = log->size;
	sys_mutex_unlock_exclusive(&log->lock);
	dd_free(alloc, log, size);
}

void sys_log_set_observer(sys_log* log, sys_log_observer_fn fn, void* ctx)
{
	sys_mutex_lock_exclusive(&log->lock);
	log->observer = fn;
	log->observer_ctx = ctx;
	sys_mutex_unlock_exclusive(&log->lock);
}

dd_string sys_log_path(const sys_log* log)
{
	sys_mutex_lock_shared(log->lock_ptr);
	const dd_string path = dd_string_make(log->path, log->path_len);
	sys_mutex_unlock_shared(log->lock_ptr);
	return path;
}

dd_string sys_log_previous_path(const sys_log* log)
{
	sys_mutex_lock_shared(log->lock_ptr);
	const dd_string path = dd_string_make(log->previous, log->previous_len);
	sys_mutex_unlock_shared(log->lock_ptr);
	return path;
}

bool sys_log_truncated(const sys_log* log)
{
	return sys_atomic_load_u32(&log->truncated) != 0;
}

static bool is_session_summary(dd_string context)
{
	return (context.len >= 4 && memcmp(context.p, "perf", 4) == 0) ||
	       (context.len == 4 && memcmp(context.p, "main", 4) == 0);
}

static uint8_t lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

// Characters that terminate a username following \users\, /users/ or /home/ in logs and crash reports.
static bool is_user_delimiter(uint8_t c)
{
	return c == '\\' || c == '/' || c == '\n' || c == '\r' || c == '\0' || c == ' ' || c == '\t' || c == '"' ||
	       c == '\'' || c == ':' || c == ',' || c == ';' || c == ')' || c == ']' || c == '>' || c == '}' || c == '?' ||
	       c == '&' || c == '|';
}

// Whether src at index at begins with \users\, /users/ or /home/ (ASCII case-insensitive).
static bool match_user_prefix(dd_string src, size_t at, size_t* prefix_len)
{
	static const char* const prefixes[] = {"\\users\\", "/users/", "/home/"};
	static const size_t lengths[] = {7, 7, 6};
	for (size_t u = 0; u < sizeof prefixes / sizeof prefixes[0]; ++u)
	{
		const size_t n = lengths[u];
		if (at + n <= src.len)
		{
			size_t k = 0;
			while (k < n && lower(src.p[at + k]) == (uint8_t)prefixes[u][k])
			{
				++k;
			}
			if (k == n)
			{
				*prefix_len = n;
				return true;
			}
		}
	}
	return false;
}

// The end of the user name at begin, in a path whose separator is separator. A name may hold spaces, and so may the text
// after a path: the words past a space belong to the name when a separator or a closing quote ends them. Text scanned past
// the end holds no separator, so no later prefix scans it again.
static size_t user_name_end(dd_string src, size_t begin, uint8_t separator)
{
	size_t end = begin;
	while (end < src.len && !is_user_delimiter(src.p[end]))
	{
		++end;
	}
	if (end == begin || end == src.len || src.p[end] != ' ')
	{
		return end;
	}
	size_t far = end;
	while (far < src.len && (src.p[far] == ' ' || !is_user_delimiter(src.p[far])))
	{
		++far;
	}
	const bool closed = far < src.len && src.p[far - 1] != ' ' && (src.p[far] == separator || src.p[far] == '"');
	return closed ? far : end;
}

// Single-pass O(N) scrub from src into non-overlapping dst. Returns false if dst could not hold the scrubbed text.
static bool scrub_copy(dd_string src, dd_slice_u8 dst, size_t* out_len)
{
	static const dd_string token = DD_STR("%user%");
	size_t r = 0;
	size_t w = 0;
	while (r < src.len)
	{
		size_t prefix_len = 0;
		if ((src.p[r] == '\\' || src.p[r] == '/') && match_user_prefix(src, r, &prefix_len))
		{
			const size_t begin = r + prefix_len;
			const size_t end = user_name_end(src, begin, src.p[begin - 1]);
			if (end > begin)
			{
				if (dst.len - w < prefix_len + token.len)
				{
					const size_t copy_prefix = prefix_len < dst.len - w ? prefix_len : dst.len - w;
					if (copy_prefix != 0)
					{
						memcpy(dst.p + w, src.p + r, copy_prefix);
						w += copy_prefix;
					}
					*out_len = w;
					return false;
				}
				memcpy(dst.p + w, src.p + r, prefix_len);
				w += prefix_len;
				memcpy(dst.p + w, token.p, token.len);
				w += token.len;
				r = end;
				continue;
			}
		}
		if (w >= dst.len)
		{
			*out_len = w;
			return false;
		}
		dst.p[w++] = src.p[r++];
	}
	*out_len = w;
	return true;
}

dd_status sys_log_scrub_user(dd_string text, dd_slice_u8 storage, dd_string* out)
{
	size_t len = 0;
	if (!scrub_copy(text, storage, &len))
	{
		return DD_TOO_SMALL;
	}
	*out = dd_string_make(storage.p, len);
	return DD_OK;
}

// Writes value's decimal digits at out[at], at least width of them, as far as cap allows; the position after them.
static size_t put_digits(uint8_t* out, size_t cap, size_t at, uint64_t value, size_t width)
{
	uint8_t digits[24];
	size_t n = 0;
	do
	{
		digits[n++] = (uint8_t)('0' + value % 10);
		value /= 10;
	} while (value != 0);
	while (n < width)
	{
		digits[n++] = '0';
	}
	for (size_t i = 0; i < n && at + i < cap; ++i)
	{
		out[at + i] = digits[n - 1 - i];
	}
	return at + n;
}

// The line's text, its context padded to the columns and its message scrubbed, into log->line. The line keeps room for
// its line end, and is cut where it does not fit.
static size_t format_line(sys_log* log, dd_string context, dd_string message)
{
	const size_t cap = log->config.line_bytes - 1;
	uint8_t* out = log->line;
	const uint64_t elapsed_ms = (sys_monotonic_ns() - log->start_ns) / 1000000u;
	size_t n = 0;
	size_t room;
	size_t text_len;
	bool fits;

	n = put_digits(out, cap, n, sys_thread_id() & 0xffffffffu, 8);
	if (n < cap)
	{
		out[n++] = ' ';
	}
	n = put_digits(out, cap, n, elapsed_ms, 8);
	if (n < cap)
	{
		out[n++] = ' ';
	}
	for (size_t i = 0; i < context.len && n < cap; ++i)
	{
		out[n++] = context.p[i];
	}
	for (size_t pad = context.len; pad < SYS_LOG_CONTEXT_COLUMNS && n < cap; ++pad)
	{
		out[n++] = ' ';
	}
	if (n < cap)
	{
		out[n++] = ' ';
	}
	if (n > cap)
	{
		n = cap;
	}

	// The message is scrubbed directly into what remains of log->line in one O(N) pass. A message cut to fit ends
	// with "...", so a reader can tell it was.
	room = cap - n;
	text_len = 0;
	fits = scrub_copy(message, dd_slice_u8_make(out + n, room), &text_len);
	if (!fits)
	{
		const size_t keep = room >= 3 ? room - 3 : 0;
		if (text_len > keep)
		{
			text_len = keep;
		}
		if (room >= 3)
		{
			memcpy(out + n + text_len, "...", 3);
			text_len += 3;
		}
	}
	return n + text_len;
}

// Writes data at a place in the file; the bytes written.
static size_t write_at(sys_file* file, uint64_t at, dd_view_u8 data)
{
	size_t written = 0;
	while (written < data.len)
	{
		size_t done = 0;
		if (sys_file_write_at(file, at + written, ld_view_u8_from(data, written), &done, NULL) != DD_OK || done == 0)
		{
			break;
		}
		written += done;
	}
	return written;
}

static void write_to_file(sys_log* log, dd_view_u8 data)
{
	log->offset += write_at(&log->file, log->offset, data);
}

// Reserves the line's place in the file and copies it to pending, to be written once the lock is let go; a line too long
// for pending is written now. A write that fails after its place was reserved leaves zeros there.
static void write_later(sys_log* log, dd_view_u8 data, sys_log_pending* pending)
{
	if (data.len > sizeof pending->bytes)
	{
		write_to_file(log, data);
		return;
	}
	memcpy(pending->bytes, data.p, data.len);
	pending->len = data.len;
	pending->at = log->offset;
	log->offset += data.len;
	(void)sys_atomic_add_u32(&log->writing, 1);
}

// Copies bytes into the ring at a position, wrapping at its end.
static void ring_put(sys_log* log, size_t at, dd_view_u8 bytes)
{
	const size_t cap = log->config.keep_bytes;
	const size_t first = bytes.len < cap - at ? bytes.len : cap - at;
	if (first != 0)
	{
		memcpy(log->ring + at, bytes.p, first);
	}
	if (bytes.len > first)
	{
		memcpy(log->ring, bytes.p + first, bytes.len - first);
	}
}

// Copies bytes out of the ring from a position, wrapping at its end.
static void ring_get(const sys_log* log, size_t at, dd_slice_u8 bytes)
{
	const size_t cap = log->config.keep_bytes;
	const size_t first = bytes.len < cap - at ? bytes.len : cap - at;
	if (first != 0)
	{
		memcpy(bytes.p, log->ring + at, first);
	}
	if (bytes.len > first)
	{
		memcpy(bytes.p + first, log->ring, bytes.len - first);
	}
}

// The length of the record at a position in the ring.
static size_t ring_record_len(const sys_log* log, size_t at)
{
	uint8_t header[SYS_LOG_RECORD_HEADER];
	ring_get(log, at, dd_slice_of(header, sizeof header));
	return (size_t)((uint32_t)header[0] | (uint32_t)header[1] << 8 | (uint32_t)header[2] << 16 |
	                (uint32_t)header[3] << 24);
}

// The position after the record at a position.
static size_t ring_next(const sys_log* log, size_t at)
{
	return (at + SYS_LOG_RECORD_HEADER + ring_record_len(log, at)) % log->config.keep_bytes;
}

// Keeps a line in the ring, dropping the oldest lines until it fits. A line longer than the ring is cut to it.
static void keep_line(sys_log* log, dd_view_u8 text)
{
	const size_t cap = log->config.keep_bytes;
	uint8_t header[SYS_LOG_RECORD_HEADER];
	size_t len;
	const uint64_t number = log->next_number++;
	if (cap <= SYS_LOG_RECORD_HEADER)
	{
		log->first_number = log->next_number;
		return;
	}
	len = text.len < cap - SYS_LOG_RECORD_HEADER ? text.len : cap - SYS_LOG_RECORD_HEADER;
	if (log->ring_used == 0)
	{
		log->first_number = number;
	}
	while (log->ring_used != 0 && cap - log->ring_used < SYS_LOG_RECORD_HEADER + len)
	{
		const size_t dropped = SYS_LOG_RECORD_HEADER + ring_record_len(log, log->ring_head);
		log->ring_head = (log->ring_head + dropped) % cap;
		log->ring_used -= dropped;
		log->first_number += 1;
	}
	if (log->cache_number != 0 && log->cache_number < log->first_number)
	{
		log->cache_number = 0;
	}
	header[0] = (uint8_t)len;
	header[1] = (uint8_t)(len >> 8);
	header[2] = (uint8_t)(len >> 16);
	header[3] = (uint8_t)(len >> 24);
	ring_put(log, (log->ring_head + log->ring_used) % cap, dd_view_u8_make(header, sizeof header));
	ring_put(log, (log->ring_head + log->ring_used + SYS_LOG_RECORD_HEADER) % cap, dd_view_u8_make(text.p, len));
	log->ring_used += SYS_LOG_RECORD_HEADER + len;
}

// Delivers a line that is formatted (or the marker), its line end included: to the file (through pending), the ring, the
// observer, and the count against the cap.
static void deliver(sys_log* log, sys_log_level level, dd_view_u8 data, sys_log_pending* pending)
{
	if (level != SYS_LOG_TRACE)
	{
		const size_t text = data.len != 0 && data.p[data.len - 1] == '\n' ? data.len - 1 : data.len;
		if (log->open)
		{
			write_later(log, data, pending);
			sys_crash_keep_log(dd_string_of_bytes(data));
		}
		keep_line(log, dd_view_u8_make(data.p, text));
	}
	if (log->observer != NULL)
	{
		log->observer(log->observer_ctx, dd_string_of_bytes(data));
	}
	if (level == SYS_LOG_TRACE)
	{
		return;
	}
	log->counted += data.len;
	if (sys_atomic_load_u32(&log->truncated) == 0 && log->counted >= log->config.max_bytes)
	{
		char marker[160];
		const int n = snprintf(marker, sizeof marker,
		                       "*** log truncated at %" PRIu64 " bytes - only end-of-session summaries follow ***\n",
		                       (uint64_t)log->config.max_bytes);
		size_t marker_len;
		sys_atomic_store_u32(&log->truncated, 1);
		if (n <= 0)
		{
			return;
		}
		marker_len = (size_t)n < sizeof marker ? (size_t)n : sizeof marker - 1;
		if (log->open)
		{
			write_to_file(log, dd_view_u8_make((const uint8_t*)marker, marker_len));
		}
		keep_line(log, dd_view_u8_make((const uint8_t*)marker, marker_len - 1));
		if (log->observer != NULL)
		{
			log->observer(log->observer_ctx, dd_string_make((const uint8_t*)marker, marker_len));
		}
		log->counted += marker_len;
	}
}

// The distinct messages SYS_LOG_ONCE has logged: each message's hash, FNV-1a over context, a bar and the message. False
// when it is already there, or the table is full: a full table drops what is new.
static bool once_new(sys_log* log, dd_string context, dd_string message)
{
	uint64_t hash = UINT64_C(1469598103934665603);
	for (size_t i = 0; i < context.len; ++i)
	{
		hash = (hash ^ context.p[i]) * UINT64_C(1099511628211);
	}
	hash = (hash ^ (uint64_t)'|') * UINT64_C(1099511628211);
	for (size_t i = 0; i < message.len; ++i)
	{
		hash = (hash ^ message.p[i]) * UINT64_C(1099511628211);
	}
	hash |= 1; // zero marks an empty slot

	for (size_t i = 0; i < log->once_count; ++i)
	{
		if (log->once[i] == hash)
		{
			return false;
		}
	}
	if (log->once_count >= log->config.once_capacity)
	{
		return false;
	}
	log->once[log->once_count++] = hash;
	return true;
}

void sys_log_write(sys_log* log, sys_log_level level, dd_string context, dd_string message)
{
	sys_log_pending pending;
	bool once_taken;
	pending.len = 0;
	if (log == NULL || log->magic != SYS_LOG_MAGIC)
	{
		return;
	}
	sys_mutex_lock_exclusive(&log->lock);
	once_taken = level == SYS_LOG_ONCE && (log->config.once_capacity == 0 || !once_new(log, context, message));
	if (!once_taken && (sys_atomic_load_u32(&log->truncated) == 0 || is_session_summary(context)))
	{
		size_t n = format_line(log, context, message);
		if (n < log->config.line_bytes)
		{
			log->line[n++] = '\n';
		}
		deliver(log, level, dd_view_u8_make(log->line, n), &pending);
	}
	sys_mutex_unlock_exclusive(&log->lock);
	if (pending.len != 0)
	{
		(void)write_at(&log->file, pending.at, dd_view_u8_make(pending.bytes, pending.len));
		(void)sys_atomic_add_u32(&log->writing, UINT32_MAX);
	}
}

void sys_log_close(sys_log* log)
{
	if (log == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&log->lock);
	if (log->open)
	{
		// A line whose place is reserved is written outside the lock; the file stays open until it is.
		while (sys_atomic_load_u32(&log->writing) != 0)
		{
			sys_thread_yield();
		}
		sys_file_close(&log->file);
	}
	log->file.native = 0;
	log->open = false;
	sys_mutex_unlock_exclusive(&log->lock);
}

dd_status sys_log_open(sys_log* log, dd_string path, dd_string previous, dd_error* error)
{
	sys_file_info info;
	sys_open_mode mode;
	sys_file file = {0};
	dd_status status;
	if (log == NULL || path.len == 0 || path.len > SYS_LOG_PATH_MAX - 1 || previous.len > SYS_LOG_PATH_MAX - 1)
	{
		return DD_INVALID_ARGUMENT;
	}

	sys_log_close(log);
	sys_mutex_lock_exclusive(&log->lock);

	// What the last run left moves to previous, replacing an older one; a log that cannot move is replaced by the new.
	if (sys_path_info(path, &info, NULL) == DD_OK && previous.len != 0)
	{
		(void)sys_path_replace(path, previous, NULL);
	}

	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_ALWAYS;
	mode.share = SYS_SHARE_ALL;
	mode.attributes = 0;
	mode.sequential = false;
	status = sys_file_open(path, mode, &file, error);
	if (status != DD_OK)
	{
		sys_mutex_unlock_exclusive(&log->lock);
		return status;
	}

	memcpy(log->path, path.p, path.len);
	log->path_len = path.len;
	if (previous.len != 0)
	{
		memcpy(log->previous, previous.p, previous.len);
	}
	log->previous_len = previous.len;
	log->file = file;
	log->open = true;
	log->offset = 0;
	sys_atomic_store_u32(&log->truncated, 0);
	log->counted = 0;
	sys_mutex_unlock_exclusive(&log->lock);
	return DD_OK;
}

dd_status sys_log_open_app(sys_log* log, const sys_app* app, dd_error* error)
{
	uint8_t folder_text[SYS_LOG_PATH_MAX];
	uint8_t path_text[SYS_LOG_PATH_MAX];
	uint8_t previous_text[SYS_LOG_PATH_MAX];
	dd_string folder = {NULL, 0};
	dd_status status = DD_UNSUPPORTED;
	ld_string_buf path;
	ld_string_buf previous;

	if (sys_app_log_in_running_folder())
	{
		status = sys_app_running_folder(dd_slice_of(folder_text, sizeof folder_text), &folder, error);
		if (status == DD_OK && !sys_app_folder_writable(folder))
		{
			status = DD_ACCESS_DENIED;
		}
	}
	if (status != DD_OK)
	{
		status = sys_app_data_folder(app, dd_slice_of(folder_text, sizeof folder_text), &folder, error);
		if (status != DD_OK)
		{
			return status;
		}
	}

	path = ld_string_buf_make(dd_slice_of(path_text, sizeof path_text));
	previous = ld_string_buf_make(dd_slice_of(previous_text, sizeof previous_text));
	ld_string_buf_add(&path, folder);
	ld_string_buf_add(&path, dd_string_cstr("/"));
	ld_string_buf_add(&path, app->stem);
	ld_string_buf_add(&path, dd_string_cstr(".log"));
	ld_string_buf_add(&previous, folder);
	ld_string_buf_add(&previous, dd_string_cstr("/"));
	ld_string_buf_add(&previous, app->stem);
	ld_string_buf_add(&previous, dd_string_cstr(".previous.log"));
	if (path.truncated || previous.truncated)
	{
		return DD_INVALID_ARGUMENT;
	}
	return sys_log_open(log, ld_string_buf_text(&path), ld_string_buf_text(&previous), error);
}

dd_status sys_log_read(sys_log* log, sys_log_cursor* cursor, sys_log_lines lines, dd_slice_u8 storage, size_t* count,
                       uint64_t* missed)
{
	size_t n = 0;
	size_t used = 0;
	size_t at;
	uint64_t number;
	dd_status status = DD_OK;
	*count = 0;
	if (missed != NULL)
	{
		*missed = 0;
	}
	if (log == NULL || log->magic != SYS_LOG_MAGIC || (storage.p == NULL && storage.len != 0))
	{
		return DD_INVALID_ARGUMENT;
	}
	sys_mutex_lock_exclusive(&log->lock);
	if (cursor->next < log->first_number)
	{
		if (cursor->next != 0 && missed != NULL)
		{
			*missed = log->first_number - cursor->next;
		}
		cursor->next = log->first_number;
	}
	if (log->ring_used == 0 || cursor->next >= log->next_number)
	{
		sys_mutex_unlock_exclusive(&log->lock);
		return DD_OK;
	}
	// Start from the cached position when it matches or precedes cursor->next (O(1) for sequential readers).
	if (log->cache_number >= log->first_number && log->cache_number <= cursor->next)
	{
		at = log->cache_at;
		number = log->cache_number;
	}
	else
	{
		at = log->ring_head;
		number = log->first_number;
	}
	while (number < cursor->next && number < log->next_number)
	{
		at = ring_next(log, at);
		++number;
	}
	while (n < lines.len && number < log->next_number)
	{
		const size_t len = ring_record_len(log, at);
		if (len > storage.len - used)
		{
			if (n == 0)
			{
				status = DD_TOO_SMALL;
			}
			break;
		}
		ring_get(log, (at + SYS_LOG_RECORD_HEADER) % log->config.keep_bytes, ld_slice_u8_sub(storage, used, len));
		lines.p[n].number = number;
		lines.p[n].text = dd_string_make(storage.p != NULL ? storage.p + used : NULL, len);
		used += len;
		++n;
		at = ring_next(log, at);
		++number;
	}
	log->cache_number = number;
	log->cache_at = at;
	if (status == DD_OK)
	{
		cursor->next = number > cursor->next ? number : cursor->next;
		*count = n;
	}
	sys_mutex_unlock_exclusive(&log->lock);
	return status;
}
