// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: crash reports (crash.h), apart from the handlers that write them: the application's text, the work in flight
// and the end of the log, kept in static storage where a handler reads them with no lock and no allocation; the writer a
// report is built with; and the reports a later start finds, reads into a packed block, and removes. The handlers are the
// backends' (crash_posix.c, crash_win.c), and the install and the housekeeping are crash_files.c's.

#include "app_internal.h"
#include "crash_internal.h"
#include "libdesktop/sys/log.h"

static const char SYS_CRASH_TITLE[] = "libdesktop crash report 1";

enum
{
	SYS_CRASH_LOG_TAIL = 16 * 1024,
	SYS_CRASH_MAX_READ = 2 * 1024 * 1024,
	SYS_CRASH_WORK_SLOTS = SYS_CRASH_MAX_WORK,
	SYS_CRASH_WORK_ID_BITS = 7,
	SYS_CRASH_WORK_ID_MASK = (1 << SYS_CRASH_WORK_ID_BITS) - 1,
	SYS_CRASH_GENERATION_MASK = (1 << (32 - SYS_CRASH_WORK_ID_BITS)) - 1,
	SYS_CRASH_HEADER_MAX = 1024,
	SYS_CRASH_PATH_MAX = 4096,
	SYS_CRASH_CHECK_TEXT = 256,
	// Work slot phases, in the low two bits of its state; the rest is the generation.
	SYS_CRASH_WORK_FREE = 0,
	SYS_CRASH_WORK_WRITING = 1,
	SYS_CRASH_WORK_LIVE = 2,
	SYS_CRASH_CHECK_EMPTY = 0,
	SYS_CRASH_CHECK_WRITING = 1,
	SYS_CRASH_CHECK_KEPT = 2
};

typedef struct crash_text_slot
{
	uint32_t sequence; // odd while it is being written
	uint32_t length;
	uint8_t text[SYS_CRASH_MAX_TEXT];
} crash_text_slot;

typedef struct crash_work_slot
{
	uint32_t state;
	uint32_t thread;
	uint32_t length;
	uint8_t text[SYS_CRASH_MAX_WORK_TEXT];
} crash_work_slot;

// The broken invariant the first trap named: claimed by compare-and-swap, so a second trap leaves the first's.
typedef struct crash_check
{
	uint32_t state; // SYS_CRASH_CHECK_EMPTY, _WRITING or _KEPT
	int32_t line;
	uint64_t thread;
	size_t what_length;
	size_t file_length;
	uint8_t what[SYS_CRASH_CHECK_TEXT];
	uint8_t file[SYS_CRASH_CHECK_TEXT];
} crash_check;

typedef struct crash_state
{
	uint32_t installed;
	uint32_t reporting;
	uint32_t text_writer; // taken by a writer of the application's text; a handler never takes it
	uint32_t log_writer;  // taken by a writer of the log tail ring; a handler never takes it
	crash_text_slot application_text;
	crash_work_slot work[SYS_CRASH_MAX_WORK];
	uint32_t next_work;
	uintptr_t log_written;
	uint8_t log_ring[SYS_CRASH_LOG_TAIL];
	size_t header_length;
	uint8_t header[SYS_CRASH_HEADER_MAX];
	size_t folder_length;
	uint8_t folder[SYS_CRASH_PATH_MAX];
	size_t stem_length;
	uint8_t stem[256];
	sys_crash_notify_fn notify;
	void* notify_ctx;
	bool writes;
	crash_check check;
} crash_state;

// The one reporter of the process: static, so that a handler needs nothing made before it.
static crash_state crash;

// ---- The application's text and its work -----------------------------------------------------------------------------

void sys_crash_set_text(dd_string text)
{
	if (text.len > SYS_CRASH_MAX_TEXT)
	{
		// Not in the middle of a character: back to the byte that starts the one that does not fit.
		size_t keep = SYS_CRASH_MAX_TEXT;
		while (keep != 0 && (text.p[keep] & 0xC0) == 0x80)
		{
			--keep;
		}
		text.len = keep;
	}

	uint32_t expected = 0;
	while (!sys_atomic_compare_exchange_u32(&crash.text_writer, &expected, 1))
	{
		expected = 0;
		sys_cpu_pause();
	}
	crash_text_slot* slot = &crash.application_text;
	const uint32_t before = sys_atomic_load_u32(&slot->sequence);
	sys_atomic_store_u32(&slot->sequence, before + 1);
	sys_atomic_fence();
	sys_atomic_store_u32(&slot->length, (uint32_t)text.len);
	if (text.len != 0)
	{
		memcpy(slot->text, text.p, text.len);
	}
	sys_atomic_fence();
	sys_atomic_store_u32(&slot->sequence, before + 2);
	sys_atomic_store_u32(&crash.text_writer, 0);
}

// The application's text, copied into out, or nothing where a writer was replacing it each time it was read.
static size_t read_text(const dd_slice_u8 out)
{
	for (int attempt = 0; attempt < 4; ++attempt)
	{
		const uint32_t before = sys_atomic_load_u32(&crash.application_text.sequence);
		if ((before & 1) != 0)
		{
			continue;
		}
		const size_t raw_length = sys_atomic_load_u32(&crash.application_text.length);
		const size_t length = raw_length < out.len ? raw_length : out.len;
		if (length != 0)
		{
			memcpy(out.p, crash.application_text.text, length);
		}
		sys_atomic_fence();
		if (sys_atomic_load_u32(&crash.application_text.sequence) == before)
		{
			return length;
		}
	}
	return 0;
}

uint32_t sys_crash_add_work(dd_string text)
{
	if (text.len == 0 || text.len > SYS_CRASH_MAX_WORK_TEXT || !sys_crash_reporting())
	{
		return 0;
	}

	const uint32_t first = sys_atomic_add_u32(&crash.next_work, 1);
	for (size_t n = 0; n != SYS_CRASH_WORK_SLOTS; ++n)
	{
		const size_t index = (first + n) % SYS_CRASH_WORK_SLOTS;
		crash_work_slot* slot = &crash.work[index];
		uint32_t before = sys_atomic_load_u32(&slot->state);
		if ((before & 3) != SYS_CRASH_WORK_FREE)
		{
			continue;
		}
		if (!sys_atomic_compare_exchange_u32(&slot->state, &before, (before & ~3u) | SYS_CRASH_WORK_WRITING))
		{
			continue;
		}

		sys_atomic_store_u32(&slot->thread, (uint32_t)sys_thread_id());
		sys_atomic_store_u32(&slot->length, (uint32_t)text.len);
		memcpy(slot->text, text.p, text.len);
		sys_atomic_store_u32(&slot->state, (before & ~3u) | SYS_CRASH_WORK_LIVE);
		return (((before >> 2) & SYS_CRASH_GENERATION_MASK) << SYS_CRASH_WORK_ID_BITS) | (uint32_t)(index + 1);
	}
	return 0;
}

void sys_crash_remove_work(uint32_t id)
{
	const uint32_t number = id & SYS_CRASH_WORK_ID_MASK;
	if (number == 0 || number > SYS_CRASH_WORK_SLOTS)
	{
		return;
	}

	crash_work_slot* slot = &crash.work[number - 1];
	uint32_t before = sys_atomic_load_u32(&slot->state);
	if ((before & 3) != SYS_CRASH_WORK_LIVE ||
	    ((before >> 2) & SYS_CRASH_GENERATION_MASK) != id >> SYS_CRASH_WORK_ID_BITS)
	{
		return;
	}

	// The next work to take the slot has a generation of its own.
	const uint32_t next = (((before >> 2) + 1) << 2) | SYS_CRASH_WORK_FREE;
	(void)sys_atomic_compare_exchange_u32(&slot->state, &before, next);
}

bool sys_crash_reporting(void)
{
	return sys_atomic_load_u32(&crash.reporting) != 0;
}

void sys_crash_set_reporting(bool on)
{
	sys_atomic_store_u32(&crash.reporting, on ? 1u : 0u);
}

bool sys_crash_installed(void)
{
	return sys_atomic_load_u32(&crash.installed) != 0;
}

void sys_crash_set_installed(bool on)
{
	sys_atomic_store_u32(&crash.installed, on ? 1u : 0u);
}

// ---- The broken invariant a trap names -------------------------------------------------------------------------------

// Copies a C string into room, at most size bytes, with control bytes made spaces so the text stays on its report line.
static size_t check_copy(uint8_t* room, size_t size, const char* text)
{
	size_t length = 0;
	if (text == NULL)
	{
		return 0;
	}
	while (length < size && text[length] != 0)
	{
		const uint8_t c = (uint8_t)text[length];
		room[length] = c < 0x20 || c == 0x7F ? (uint8_t)' ' : c;
		++length;
	}
	return length;
}

void sys_crash_note_check(const char* what, const char* file, int line)
{
	uint32_t expected = SYS_CRASH_CHECK_EMPTY;
	if (!sys_atomic_compare_exchange_u32(&crash.check.state, &expected, SYS_CRASH_CHECK_WRITING))
	{
		return;
	}
	crash.check.thread = sys_thread_id();
	crash.check.line = (int32_t)line;
	crash.check.what_length = check_copy(crash.check.what, sizeof crash.check.what, what);
	crash.check.file_length = check_copy(crash.check.file, sizeof crash.check.file, file);
	sys_atomic_store_u32(&crash.check.state, SYS_CRASH_CHECK_KEPT);
}

void sys_crash_clear_check(void)
{
	sys_atomic_store_u32(&crash.check.state, SYS_CRASH_CHECK_EMPTY);
}

void sys_crash_write_check(sys_crash_writer* w, uint64_t thread)
{
	if (sys_atomic_load_u32(&crash.check.state) != SYS_CRASH_CHECK_KEPT || crash.check.thread != thread)
	{
		return;
	}
	sys_crash_writer_text(w, "\ncheck: ");
	sys_crash_writer_put(w, (dd_view_u8){crash.check.what, crash.check.what_length});
	sys_crash_writer_text(w, " at ");
	sys_crash_writer_put(w, (dd_view_u8){crash.check.file, crash.check.file_length});
	sys_crash_writer_text(w, ":");
	sys_crash_writer_signed(w, crash.check.line);
}

void sys_crash_keep_log(dd_string line)
{
	uint32_t expected = 0;
	while (!sys_atomic_compare_exchange_u32(&crash.log_writer, &expected, 1))
	{
		expected = 0;
		sys_cpu_pause();
	}
	uintptr_t position = sys_atomic_load_uptr(&crash.log_written);
	if (line.len > SYS_CRASH_LOG_TAIL)
	{
		position += line.len - SYS_CRASH_LOG_TAIL;
		line = (dd_string){line.p + (line.len - SYS_CRASH_LOG_TAIL), SYS_CRASH_LOG_TAIL};
	}
	for (size_t i = 0; i != line.len; ++i)
	{
		crash.log_ring[(position + i) % SYS_CRASH_LOG_TAIL] = line.p[i];
	}
	sys_atomic_store_uptr(&crash.log_written, position + line.len);
	sys_atomic_store_u32(&crash.log_writer, 0);
}

// ---- The writer ------------------------------------------------------------------------------------------------------

void sys_crash_writer_init(sys_crash_writer* w, void (*sink)(void* ctx, dd_view_u8 bytes), void* ctx)
{
	w->sink = sink;
	w->ctx = ctx;
	w->used = 0;
	w->last = '\n';
}

static void writer_flush(sys_crash_writer* w)
{
	if (w->used != 0)
	{
		w->sink(w->ctx, (dd_view_u8){w->buffer, w->used});
	}
	w->used = 0;
}

void sys_crash_writer_put(sys_crash_writer* w, const dd_view_u8 bytes)
{
	const uint8_t* p = bytes.p;
	size_t size = bytes.len;
	if (size != 0)
	{
		w->last = p[size - 1];
	}
	while (size != 0)
	{
		if (w->used == sizeof w->buffer)
		{
			writer_flush(w);
		}
		const size_t take = size < sizeof w->buffer - w->used ? size : sizeof w->buffer - w->used;
		memcpy(w->buffer + w->used, p, take);
		w->used += take;
		p += take;
		size -= take;
	}
}

void sys_crash_writer_text(sys_crash_writer* w, const char* text)
{
	sys_crash_writer_put(w, dd_string_bytes(dd_string_cstr(text)));
}

void sys_crash_writer_decimal(sys_crash_writer* w, uint64_t value)
{
	uint8_t digits[20];
	size_t count = 0;
	do
	{
		digits[count++] = (uint8_t)('0' + value % 10);
		value /= 10;
	} while (value != 0);
	while (count != 0)
	{
		--count;
		sys_crash_writer_put(w, (dd_view_u8){&digits[count], 1});
	}
}

void sys_crash_writer_signed(sys_crash_writer* w, int64_t value)
{
	if (value < 0)
	{
		sys_crash_writer_text(w, "-");
	}
	sys_crash_writer_decimal(w, value < 0 ? 0 - (uint64_t)value : (uint64_t)value);
}

void sys_crash_writer_hex(sys_crash_writer* w, uint64_t value, size_t min_digits)
{
	static const uint8_t hex[] = "0123456789abcdef";
	uint8_t digits[16];
	size_t count = 0;
	do
	{
		digits[count++] = hex[value & 15];
		value >>= 4;
	} while (value != 0 || (count < min_digits && count < sizeof digits));
	while (count != 0)
	{
		--count;
		sys_crash_writer_put(w, (dd_view_u8){&digits[count], 1});
	}
}

void sys_crash_writer_line_end(sys_crash_writer* w)
{
	if (w->last != '\n')
	{
		sys_crash_writer_text(w, "\n");
	}
}

void sys_crash_writer_finish(sys_crash_writer* w)
{
	writer_flush(w);
}

// The sections every report has after its header: the application's text and the work in flight first, so a report cut
// short still has what the next start needs of it, and then the end of the log.
void sys_crash_write_shared(sys_crash_writer* w)
{
	uint8_t text[SYS_CRASH_MAX_TEXT];
	const size_t length = read_text(dd_slice_u8_make(text, sizeof text));
	if (length != 0)
	{
		sys_crash_writer_text(w, "-- text ");
		sys_crash_writer_decimal(w, length);
		sys_crash_writer_text(w, "\n");
		sys_crash_writer_put(w, (dd_view_u8){text, length});
		sys_crash_writer_text(w, "\n");
	}

	for (size_t i = 0; i != SYS_CRASH_WORK_SLOTS; ++i)
	{
		crash_work_slot* slot = &crash.work[i];
		const uint32_t before = sys_atomic_load_u32(&slot->state);
		if ((before & 3) != SYS_CRASH_WORK_LIVE)
		{
			continue;
		}

		const uint32_t thread = sys_atomic_load_u32(&slot->thread);
		const size_t raw_length = sys_atomic_load_u32(&slot->length);
		const size_t work_length = raw_length < SYS_CRASH_MAX_WORK_TEXT ? raw_length : SYS_CRASH_MAX_WORK_TEXT;
		uint8_t work[SYS_CRASH_MAX_WORK_TEXT];
		memcpy(work, slot->text, work_length);
		sys_atomic_fence();
		if (sys_atomic_load_u32(&slot->state) != before || work_length == 0)
		{
			continue;
		}

		sys_crash_writer_line_end(w);
		sys_crash_writer_text(w, "-- work ");
		sys_crash_writer_decimal(w, thread);
		sys_crash_writer_text(w, " ");
		sys_crash_writer_decimal(w, work_length);
		sys_crash_writer_text(w, "\n");
		sys_crash_writer_put(w, (dd_view_u8){work, work_length});
		sys_crash_writer_text(w, "\n");
	}

	sys_crash_writer_line_end(w);
	sys_crash_writer_text(w, "-- log\n");
	const uintptr_t end = sys_atomic_load_uptr(&crash.log_written);
	const uintptr_t begin = end > SYS_CRASH_LOG_TAIL ? end - SYS_CRASH_LOG_TAIL : 0;
	bool skipping = begin != 0;
	for (uintptr_t at = begin; at < end; ++at)
	{
		const uint8_t c = crash.log_ring[at % SYS_CRASH_LOG_TAIL];
		if (skipping)
		{
			skipping = c != '\n';
			continue;
		}
		sys_crash_writer_put(w, (dd_view_u8){&c, 1});
	}
	sys_crash_writer_line_end(w);
}

// ---- The state a handler reads ---------------------------------------------------------------------------------------

// Copies text into the state's room for it, cut to fit; its length.
static size_t state_copy(uint8_t* room, const size_t size, const dd_string text)
{
	const size_t length = text.len < size ? text.len : size;
	if (length != 0)
	{
		memcpy(room, text.p, length);
	}
	return length;
}

void sys_crash_state_set(dd_string header, dd_string folder, dd_string stem, sys_crash_notify_fn notify,
                         void* notify_ctx, bool writes)
{
	crash.header_length = state_copy(crash.header, sizeof crash.header, header);
	crash.folder_length = state_copy(crash.folder, sizeof crash.folder, folder);
	crash.stem_length = state_copy(crash.stem, sizeof crash.stem, stem);
	crash.notify = notify;
	crash.notify_ctx = notify_ctx;
	crash.writes = writes;
}

dd_string sys_crash_state_header(void)
{
	return dd_string_make(crash.header, crash.header_length);
}

dd_string sys_crash_state_folder(void)
{
	return dd_string_make(crash.folder, crash.folder_length);
}

dd_string sys_crash_state_stem(void)
{
	return dd_string_make(crash.stem, crash.stem_length);
}

bool sys_crash_state_writes(void)
{
	return crash.writes;
}

void sys_crash_notify_application(const sys_crash_info* info)
{
	if (crash.notify != NULL)
	{
		crash.notify(crash.notify_ctx, info);
	}
}

// ---- Reading a report ------------------------------------------------------------------------------------------------

typedef struct crash_work_draft
{
	uint32_t thread;
	dd_string text;
} crash_work_draft;

typedef struct crash_draft
{
	dd_string application, executable, build_id, thread_name, signal_name, code_name, text, shareable;
	uint64_t address;
	int64_t started, time;
	uint32_t process, thread, complete;
	int32_t signal, code;
	const crash_work_draft* work;
	size_t work_count;
	dd_string path;
	dd_string dump;
} crash_draft;

_Static_assert(sizeof(sys_crash_report) == 152, "a report's struct is 152 bytes");
_Static_assert(sizeof(sys_crash_work_rec) == 12, "a report's work record is 12 bytes");

static void layout_report(dd_packer* p, const void* data)
{
	const crash_draft* d = (const crash_draft*)data;
	const dd_ref root = dd_pack_space(p, sizeof(sys_crash_report), _Alignof(sys_crash_report));
	const dd_ref application = dd_pack_string(p, d->application);
	const dd_ref executable = dd_pack_string(p, d->executable);
	const dd_ref build_id = dd_pack_string(p, d->build_id);
	const dd_ref thread_name = dd_pack_string(p, d->thread_name);
	const dd_ref signal_name = dd_pack_string(p, d->signal_name);
	const dd_ref code_name = dd_pack_string(p, d->code_name);
	const dd_ref text = dd_pack_string(p, d->text);
	const dd_ref shareable = dd_pack_string(p, d->shareable);
	const dd_ref path = dd_pack_string(p, d->path);
	const dd_ref dump = dd_pack_string(p, d->dump);
	const dd_span work = dd_pack_array(p, d->work_count, sizeof(sys_crash_work_rec), _Alignof(sys_crash_work_rec));
	sys_crash_work_rec* records = (sys_crash_work_rec*)dd_packer_records(p, work);
	sys_crash_report* r;
	for (size_t i = 0; i < d->work_count; ++i)
	{
		// Packed in both passes, so the measured size is the written one; only the writing pass has records to fill.
		const dd_ref work_text = dd_pack_string(p, d->work[i].text);
		if (records != NULL)
		{
			records[i].text = work_text;
			records[i].thread = d->work[i].thread;
		}
	}
	r = (sys_crash_report*)dd_packer_at(p, root);
	if (r == NULL)
	{
		return;
	}
	r->address = d->address;
	r->started = d->started;
	r->time = d->time;
	r->path = path;
	r->dump = dump;
	r->application = application;
	r->executable = executable;
	r->build_id = build_id;
	r->thread_name = thread_name;
	r->signal_name = signal_name;
	r->code_name = code_name;
	r->text = text;
	r->shareable = shareable;
	r->work = work;
	r->process = d->process;
	r->thread = d->thread;
	r->signal = d->signal;
	r->code = d->code;
	r->complete = d->complete;
	r->zero = 0;
}

const sys_crash_report* sys_crash_report_of(const dd_block* block)
{
	return (const sys_crash_report*)sys_block_root(block, SYS_CRASH_MAGIC, SYS_CRASH_VERSION, sizeof(sys_crash_report));
}

const sys_crash_work_rec* sys_crash_report_work(const dd_block* block, size_t* count)
{
	const sys_crash_report* report = sys_crash_report_of(block);
	*count = 0;
	if (report == NULL)
	{
		return NULL;
	}
	return (const sys_crash_work_rec*)dd_block_array(block, report->work, sizeof(sys_crash_work_rec),
	                                                 _Alignof(sys_crash_work_rec), count);
}

static bool starts(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && memcmp(text.p, prefix, n) == 0;
}

static bool equals(dd_string text, const char* other)
{
	return dd_string_eq(text, dd_string_cstr(other));
}

// A decimal number, or hex digits (base 16), as the whole of text; false otherwise.
static bool parse_int(dd_string text, int base, int64_t* out)
{
	if (text.len == 0 || text.len > 20)
	{
		return false;
	}
	size_t i = 0;
	bool negative = false;
	if (base == 10 && text.p[0] == '-')
	{
		negative = true;
		i = 1;
	}
	if (i >= text.len)
	{
		return false;
	}
	uint64_t value = 0;
	const uint64_t ubase = (uint64_t)base;
	for (; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		int digit = -1;
		if (c >= '0' && c <= '9')
		{
			digit = c - '0';
		}
		else if (base == 16 && c >= 'a' && c <= 'f')
		{
			digit = c - 'a' + 10;
		}
		else if (base == 16 && c >= 'A' && c <= 'F')
		{
			digit = c - 'A' + 10;
		}
		if (digit < 0 || value > (UINT64_MAX - (uint64_t)digit) / ubase)
		{
			return false;
		}
		value = value * ubase + (uint64_t)digit;
	}
	if (negative)
	{
		if (value > UINT64_C(0x8000000000000000))
		{
			return false;
		}
		*out = (int64_t)(UINT64_C(0) - value);
	}
	else
	{
		*out = (int64_t)value;
	}
	return true;
}

// The line at *at, without its line end; *at moves past it. False at the end of the text.
static bool next_line(dd_string text, size_t* at, dd_string* line)
{
	if (*at >= text.len)
	{
		return false;
	}
	size_t end = *at;
	while (end < text.len && text.p[end] != '\n')
	{
		++end;
	}
	*line = (dd_string){text.p + *at, end - *at};
	*at = end < text.len ? end + 1 : text.len;
	return true;
}

// Splits text at its first sep: the head, and the rest after it, with has_rest saying whether there was one.
static void split_first(dd_string text, uint8_t sep, dd_string* head, dd_string* rest, bool* has_rest)
{
	size_t i = 0;
	while (i < text.len && text.p[i] != sep)
	{
		++i;
	}
	*head = (dd_string){text.p, i};
	*has_rest = i < text.len;
	const size_t from = *has_rest ? i + 1 : text.len;
	*rest = (dd_string){text.p + from, text.len - from};
}

// Reads a report into a draft: its header lines, then its text and work, each as long as its header says.
static bool parse_report(dd_string text, crash_draft* d, crash_work_draft* work, size_t work_cap, size_t* work_count)
{
	size_t at = 0;
	dd_string line;
	if (!next_line(text, &at, &line) || !equals(line, SYS_CRASH_TITLE))
	{
		return false;
	}

	while (at < text.len && !starts((dd_string){text.p + at, text.len - at}, "-- "))
	{
		if (!next_line(text, &at, &line))
		{
			break;
		}
		size_t colon = 0;
		while (colon + 1 < line.len && !(line.p[colon] == ':' && line.p[colon + 1] == ' '))
		{
			++colon;
		}
		if (colon + 1 >= line.len)
		{
			continue;
		}

		const dd_string key = {line.p, colon};
		const dd_string value = {line.p + colon + 2, line.len - colon - 2};
		dd_string first;
		dd_string rest;
		bool has_rest = false;
		split_first(value, ' ', &first, &rest, &has_rest);
		int64_t number = 0;

		if (equals(key, "application"))
		{
			d->application = value;
		}
		else if (equals(key, "executable"))
		{
			d->executable = value;
		}
		else if (equals(key, "build-id"))
		{
			d->build_id = equals(value, "none") ? (dd_string){NULL, 0} : value;
		}
		else if (equals(key, "process"))
		{
			d->process = parse_int(value, 10, &number) ? (uint32_t)number : 0;
		}
		else if (equals(key, "started"))
		{
			d->started = parse_int(value, 10, &number) ? number : 0;
		}
		else if (equals(key, "time"))
		{
			d->time = parse_int(value, 10, &number) ? number : 0;
		}
		else if (equals(key, "thread"))
		{
			d->thread = parse_int(value, 10, &number) ? (uint32_t)number : 0;
		}
		else if (equals(key, "thread-name"))
		{
			d->thread_name = value;
		}
		else if (equals(key, "code") || equals(key, "signal"))
		{
			// A Windows code is written in hex after 0x; a POSIX signal in decimal.
			int64_t code = 0;
			const bool ok = starts(first, "0x") ? parse_int((dd_string){first.p + 2, first.len - 2}, 16, &code)
			                                    : parse_int(first, 10, &code);
			const dd_string name = has_rest ? rest : (dd_string){NULL, 0};
			if (equals(key, "code"))
			{
				d->code = ok ? (int32_t)code : 0;
				d->code_name = name;
			}
			else
			{
				d->signal = ok ? (int32_t)code : 0;
				d->signal_name = name;
			}
		}
		else if (equals(key, "address") && starts(value, "0x"))
		{
			if (parse_int((dd_string){value.p + 2, value.len - 2}, 16, &number))
			{
				d->address = (uint64_t)number;
			}
		}
	}

	while (at < text.len)
	{
		const size_t header_at = at;
		if (!next_line(text, &at, &line))
		{
			break;
		}
		if (!starts(line, "-- "))
		{
			at = header_at;
			break;
		}

		dd_string name;
		dd_string arguments;
		bool has_arguments = false;
		split_first((dd_string){line.p + 3, line.len - 3}, ' ', &name, &arguments, &has_arguments);
		const bool is_text = equals(name, "text");
		const bool is_work = equals(name, "work");
		if (!is_text && !is_work)
		{
			at = header_at;
			break;
		}

		uint32_t thread = 0;
		int64_t length = 0;
		if (is_work)
		{
			dd_string thread_text;
			dd_string length_text;
			bool more = false;
			split_first(arguments, ' ', &thread_text, &length_text, &more);
			if (!more || !parse_int(thread_text, 10, &length) || length < 0)
			{
				break;
			}
			thread = (uint32_t)length;
			if (!parse_int(length_text, 10, &length))
			{
				break;
			}
		}
		else if (has_arguments && !parse_int(arguments, 10, &length))
		{
			length = 0;
		}
		if (length < 0 || (uint64_t)length > text.len - at)
		{
			break;
		}

		const dd_string content = {text.p + at, (size_t)length};
		at = (size_t)length + 1 <= text.len - at ? at + (size_t)length + 1 : text.len;
		if (is_text)
		{
			d->text = content;
		}
		else if (*work_count < work_cap)
		{
			work[(*work_count)++] = (crash_work_draft){thread, content};
		}
	}

	d->work = work;
	d->work_count = *work_count;
	d->complete = text.len >= 8 && dd_string_eq((dd_string){text.p + text.len - 8, 8}, dd_string_cstr("\n-- end\n"));
	return true;
}

// A line of the maps with the path of a file that is not a program or a library replaced by "(file)": the file a decoder
// had mapped is the user's. Written into out, which holds the line and the marker.
static size_t without_media_paths(dd_string line, dd_string executable, const dd_slice_u8 out)
{
	size_t at = 0;
	for (int field = 0; field < 5; ++field)
	{
		while (at < line.len && line.p[at] != ' ')
		{
			++at;
		}
		while (at < line.len && line.p[at] == ' ')
		{
			++at;
		}
	}
	const dd_string path = {line.p + at, line.len - at};
	bool keep = path.len == 0 || path.p[0] != '/' || dd_string_eq(path, executable);

	if (!keep)
	{
		size_t slash = path.len;
		while (slash != 0 && path.p[slash - 1] != '/')
		{
			--slash;
		}
		const dd_string name = {path.p + slash, path.len - slash};
		for (size_t i = 0; !keep && i + 3 <= name.len; ++i)
		{
			if (name.p[i] != '.' || name.p[i + 1] != 's' || name.p[i + 2] != 'o')
			{
				continue;
			}
			keep = i + 3 == name.len || name.p[i + 3] == '.';
			break;
		}
	}

	const dd_string marker = dd_string_cstr("(file)");
	if (keep)
	{
		ld_slice_u8_copy(out, dd_string_bytes(line));
		return line.len;
	}
	ld_slice_u8_copy(out, (dd_view_u8){line.p, at});
	ld_slice_u8_copy(ld_slice_u8_sub(out, at, out.len - at), dd_string_bytes(marker));
	return at + marker.len;
}

// The rest of out from at on.
static dd_slice_u8 slice_from(const dd_slice_u8 out, const size_t at)
{
	return ld_slice_u8_sub(out, at, out.len - at);
}

// The report for sharing omits work paths and the local log tail. In maps keep only programs and libraries.
// Written into out, which must hold twice the text. Returns the length.
static size_t shareable_text(dd_string text, dd_string executable, const dd_slice_u8 out)
{
	size_t n = 0;
	size_t at = 0;
	bool in_maps = false;
	bool in_log = false;
	while (at < text.len)
	{
		const size_t start = at;
		size_t end = at;
		while (end < text.len && text.p[end] != '\n')
		{
			++end;
		}
		const bool has_newline = end < text.len;
		const dd_string line = {text.p + at, end - at};
		const size_t next = has_newline ? end + 1 : end;

		if (equals(line, "-- log"))
		{
			in_log = true;
		}
		if (in_log)
		{
			// Linux can append process status and mappings after the log.
			if (!equals(line, "-- status") && !equals(line, "-- maps") && !(equals(line, "-- end") && next == text.len))
			{
				at = next;
				continue;
			}
			in_log = false;
		}

		if (starts(line, "-- text ") || starts(line, "-- work "))
		{
			// The content is as long as the header says, whatever it holds.
			size_t space = line.len;
			while (space != 0 && line.p[space - 1] != ' ')
			{
				--space;
			}
			int64_t length = 0;
			if (!parse_int((dd_string){line.p + space, line.len - space}, 10, &length) || length < 0)
			{
				length = 0;
			}
			const size_t content_end = (uint64_t)length < text.len - next ? next + (size_t)length + 1 : text.len;
			if (starts(line, "-- text "))
			{
				ld_slice_u8_copy(slice_from(out, n), (dd_view_u8){text.p + start, content_end - start});
				n += content_end - start;
			}
			at = content_end;
			in_maps = false;
			continue;
		}

		if (starts(line, "-- "))
		{
			in_maps = equals(line, "-- maps");
		}
		if (in_maps && !starts(line, "-- "))
		{
			n += without_media_paths(line, executable, slice_from(out, n));
		}
		else
		{
			ld_slice_u8_copy(slice_from(out, n), dd_string_bytes(line));
			n += line.len;
		}
		if (has_newline)
		{
			LD_CHECK(n < out.len);
			out.p[n++] = '\n';
		}
		at = next;
	}
	return n;
}

// The minidump beside the report at path: its name with .dmp for .txt, in scratch, and empty where there is none.
static dd_status crash_dump_beside(dd_string path, dd_arena* scratch, dd_string* dump)
{
	dd_slice_u8 dump_text;
	ld_string_buf dump_path;
	sys_file_info info;
	*dump = dd_string_make(NULL, 0);
	if (path.len <= 4 || memcmp(path.p + path.len - 4, ".txt", 4) != 0)
	{
		return DD_OK;
	}
	dump_text = dd_arena_bytes(scratch, path.len + 1);
	if (dump_text.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	dump_path = ld_string_buf_make(dump_text);
	ld_string_buf_add(&dump_path, ld_string_make(path.p, path.len - 4));
	ld_string_buf_add(&dump_path, dd_string_cstr(".dmp"));
	if (sys_path_info(ld_string_buf_text(&dump_path), &info, NULL) == DD_OK && info.kind == SYS_KIND_FILE)
	{
		*dump = ld_string_buf_text(&dump_path);
	}
	return DD_OK;
}

// Reads the report at path into d, in scratch: its fields, its work, the minidump beside it and its shareable text.
static dd_status crash_read_draft(dd_string path, dd_arena* scratch, crash_draft* d, dd_error* error)
{
	dd_slice_u8 bytes = {NULL, 0};
	crash_work_draft* work;
	size_t work_count = 0;
	dd_string text;
	uint8_t* shared;
	uint8_t* scrubbed;
	size_t shared_cap;
	size_t scrubbed_cap;
	size_t length;
	dd_string scrub = {NULL, 0};
	dd_status status = sys_app_read_file(path, SYS_CRASH_MAX_READ, scratch, &bytes, error);
	if (status != DD_OK)
	{
		return status;
	}
	text = dd_string_make(bytes.p, bytes.len);
	memset(d, 0, sizeof *d);
	d->path = path;
	work = (crash_work_draft*)dd_arena_array(scratch, SYS_CRASH_WORK_SLOTS, sizeof *work, 8);
	if (work == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (!parse_report(text, d, work, SYS_CRASH_WORK_SLOTS, &work_count))
	{
		return dd_fail(error, DD_MALFORMED, dd_string_cstr("the file is not a crash report"));
	}
	status = crash_dump_beside(path, scratch, &d->dump);
	if (status != DD_OK)
	{
		return status;
	}
	// The shareable text is written in one buffer and then scrubbed of the account name into another.
	shared_cap = text.len * 2 + 64;
	scrubbed_cap = text.len * 4 + 128;
	shared = (uint8_t*)dd_arena_alloc_uninit(scratch, shared_cap, 1);
	scrubbed = (uint8_t*)dd_arena_alloc_uninit(scratch, scrubbed_cap, 1);
	if (shared == NULL || scrubbed == NULL)
	{
		return DD_NO_MEMORY;
	}
	length = shareable_text(text, d->executable, dd_slice_u8_make(shared, shared_cap));
	status = sys_log_scrub_user(dd_string_make(shared, length), dd_slice_u8_make(scrubbed, scrubbed_cap), &scrub);
	if (status != DD_OK)
	{
		return status;
	}
	d->shareable = scrub;
	d->work = work;
	d->work_count = work_count;
	return DD_OK;
}

dd_status sys_crash_read(dd_string path, dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error)
{
	crash_draft d;
	dd_arena_mark mark;
	dd_status status;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = crash_read_draft(path, scratch, &d, error);
	if (status == DD_OK)
	{
		// The report's strings are copied into the packed block, so the scratch can go before the block is returned.
		status = sys_pack_result(layout_report, &d, SYS_CRASH_MAGIC, SYS_CRASH_VERSION, pack, out, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}
