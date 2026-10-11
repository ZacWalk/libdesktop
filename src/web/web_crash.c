// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sending the crash reports earlier runs left. The reports are sys's (sys/crash.h): they are listed and read
// from the application's data folder, and the run's lines and the decision on each report are made here. The zip of a
// report, its minidump and the crashed run's log, built in an arena and stored or deflated as the application
// compresses it; the message the host is told; the post and what the host's answer does to the report; and the instance
// lock and the log the sending writes.

#include "web_internal.h"

#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// The most a host takes when the destination names no limit: ten mebibytes, and the bounds on the host's response.
enum
{
	WEB_CRASH_DEFAULT_UPLOAD = 10 * 1024 * 1024,
	WEB_CRASH_MAX_HEADER_BYTES = 65536,
	WEB_CRASH_MAX_RESPONSE_BYTES = 65536,
	WEB_CRASH_TOTAL_TIMEOUT_MS = 5 * 60 * 1000
};
// A report's times are whole UTC seconds since 1970, as sys's reporter writes them. A file's times are sys's: 100 ns
// intervals since 1601, which is how the zip and the log's window are compared.
enum
{
	WEB_CRASH_LOG_BEFORE_S = 5,
	WEB_CRASH_LOG_AFTER_S = 25,
};
static const int64_t WEB_CRASH_TICKS_PER_SECOND = INT64_C(10000000);
static const int64_t WEB_CRASH_UNIX_EPOCH_TICKS = INT64_C(116444736000000000);
static const int64_t WEB_CRASH_MIN_UNIX_S = INT64_C(-11644473600);
static const int64_t WEB_CRASH_MAX_UNIX_S = (INT64_MAX - INT64_C(116444736000000000)) / INT64_C(10000000);

// A report as the start reads it: sys's packed report with its strings resolved through its block.
typedef struct web_report
{
	const dd_block* block;
	dd_string path;
	dd_string dump;
	dd_string build_id;
	dd_string thread_name;
	dd_string signal_name;
	dd_string code_name;
	dd_string text;
	dd_string shareable;
	const sys_crash_work_rec* work;
	size_t work_count;
	int64_t started;
	int64_t time;
	uint64_t address;
	uint32_t thread;
	int32_t code;
} web_report;

static void web_report_of(const sys_crash_report* r, web_report* out)
{
	out->block = &r->block;
	out->path = dd_block_string(&r->block, r->path);
	out->dump = dd_block_string(&r->block, r->dump);
	out->build_id = dd_block_string(&r->block, r->build_id);
	out->thread_name = dd_block_string(&r->block, r->thread_name);
	out->signal_name = dd_block_string(&r->block, r->signal_name);
	out->code_name = dd_block_string(&r->block, r->code_name);
	out->text = dd_block_string(&r->block, r->text);
	out->shareable = dd_block_string(&r->block, r->shareable);
	out->work = sys_crash_report_work(&r->block, &out->work_count);
	out->started = r->started;
	out->time = r->time;
	out->address = r->address;
	out->thread = r->thread;
	out->code = r->code;
}

// A report's Unix seconds as the 1601 ticks sys keeps files' times in, clamped to avoid signed overflow.
static int64_t ticks_of(const int64_t unix_seconds)
{
	if (unix_seconds < WEB_CRASH_MIN_UNIX_S)
	{
		return 0;
	}
	if (unix_seconds > WEB_CRASH_MAX_UNIX_S)
	{
		return INT64_MAX;
	}
	return unix_seconds * WEB_CRASH_TICKS_PER_SECOND + WEB_CRASH_UNIX_EPOCH_TICKS;
}

static const uint32_t crc_table[256] = {
	0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u, 0x0EDB8832u,
	0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u, 0x1DB71064u, 0x6AB020F2u,
	0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u, 0x136C9856u, 0x646BA8C0u, 0xFD62F97Au,
	0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u, 0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u,
	0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu, 0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u,
	0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u, 0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u,
	0xCFBA9599u, 0xB8BDA50Fu, 0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u, 0x2F6F7C87u, 0x58684C11u, 0xC1611DABu,
	0xB6662D3Du, 0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
	0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u, 0x6B6B51F4u,
	0x1C6C6162u, 0x856530D8u, 0xF262004Eu, 0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u, 0x65B0D9C6u, 0x12B7E950u,
	0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u, 0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u,
	0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu, 0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u,
	0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u, 0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u, 0x5768B525u,
	0x206F85B3u, 0xB966D409u, 0xCE61E49Fu, 0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u,
	0xB7BD5C3Bu, 0xC0BA6CADu, 0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au, 0xEAD54739u, 0x9DD277AFu, 0x04DB2615u,
	0x73DC1683u, 0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
	0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u, 0xFED41B76u,
	0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu, 0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u, 0xD6D6A3E8u, 0xA1D1937Eu,
	0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu, 0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u,
	0x41047A60u, 0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u, 0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u,
	0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu, 0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u,
	0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du, 0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu,
	0x72076785u, 0x05005713u, 0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u, 0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u,
	0x0BDBDF21u, 0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
	0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u, 0xA00AE278u,
	0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u, 0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu, 0xAED16A4Au, 0xD9D65ADCu,
	0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u, 0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u,
	0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu, 0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u,
	0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du,
};

// ---- Text and time ------------------------------------------------------------------------------------------------

static dd_string or_unknown(const dd_string text)
{
	return text.len != 0 ? text : dd_string_cstr("unknown");
}

// What a path's extension is: from the last dot in its file name, dot included, but empty for a dot-file whose only
// dot begins the name so a hidden file's name is never uploaded as an extension.
static dd_string extension_of(const dd_string path)
{
	const dd_string name = sys_path_file_name(path);
	const dd_string ext = sys_path_extension(name);
	if (ext.len == name.len)
	{
		return ld_string_make(NULL, 0);
	}
	return ext;
}

// Whether a path is absolute in either system's form: a root, a UNC share, or a drive letter and a separator.
static bool is_absolute_path(const dd_string path)
{
	if (path.len == 0)
	{
		return false;
	}
	if (path.p[0] == '/')
	{
		return true;
	}
	if (path.len >= 2 && path.p[0] == '\\' && path.p[1] == '\\')
	{
		return true;
	}
	return path.len >= 3 && ((path.p[0] >= 'a' && path.p[0] <= 'z') || (path.p[0] >= 'A' && path.p[0] <= 'Z')) &&
	       path.p[1] == ':' && (path.p[2] == '\\' || path.p[2] == '/');
}

static dd_status put_decimal(web_buf* b, uint64_t value)
{
	char digits[24];
	snprintf(digits, sizeof digits, "%" PRIu64, value);
	return web_buf_put_string(b, dd_string_cstr(digits));
}

static dd_status put_hex(web_buf* b, uint64_t value)
{
	static const char hex[] = "0123456789abcdef";
	char digits[20];
	size_t n = 0;
	do
	{
		digits[sizeof digits - 1 - n] = hex[value & 15];
		value >>= 4;
		++n;
	} while (value != 0);
	return web_buf_put_string(b, ld_string_make((const uint8_t*)digits + sizeof digits - n, n));
}

// A calendar reading of an instant in sys's units, from 1601: the proleptic Gregorian date and the time of day.
typedef struct web_calendar
{
	int64_t year;
	int64_t month;
	int64_t day;
	int64_t hour;
	int64_t minute;
	int64_t second;
} web_calendar;

static web_calendar calendar_of(const int64_t instant)
{
	web_calendar c;
	const int64_t clamped = instant < 0 ? 0 : instant;
	const int64_t seconds = clamped / WEB_CRASH_TICKS_PER_SECOND;
	const int64_t days = seconds / 86400 - 134774 + 719468; // from 1601 to 1970, then to civil's epoch
	const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
	const int64_t doe = days - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	c.day = doy - (153 * mp + 2) / 5 + 1;
	c.month = mp < 10 ? mp + 3 : mp - 9;
	c.year = yoe + era * 400 + (c.month <= 2 ? 1 : 0);
	const int64_t of_day = seconds % 86400;
	c.hour = of_day / 3600;
	c.minute = (of_day % 3600) / 60;
	c.second = of_day % 60;
	return c;
}

// The date and time of an instant in the stamp a report is named by: UTC, as the crash reporter writes it.
static dd_status put_stamp(web_buf* b, const int64_t instant)
{
	const web_calendar c = calendar_of(instant);
	char text[32];
	snprintf(text, sizeof text, "%04" PRId64 "%02" PRId64 "%02" PRId64 "-%02" PRId64 "%02" PRId64 "%02" PRId64, c.year,
	         c.month, c.day, c.hour, c.minute, c.second);
	return web_buf_put_string(b, dd_string_cstr(text));
}

// ---- Files --------------------------------------------------------------------------------------------------------

static bool path_exists(const dd_string path)
{
	sys_file_info info;
	dd_error error;
	memset(&error, 0, sizeof error);
	return path.len != 0 && sys_path_info(dd_string_make(path.p, path.len), &info, &error) == DD_OK;
}

// The time a file was last written, in sys's units; SYS_TIME_UNSET where it is not known.
static int64_t path_modified(const dd_string path)
{
	sys_file_info info;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (sys_path_info(dd_string_make(path.p, path.len), &info, &error) != DD_OK)
	{
		return SYS_TIME_UNSET;
	}
	return info.modified;
}

// The whole of a file, read into arena if it fits within max_bytes.
static dd_status read_file(const dd_string path, const size_t max_bytes, dd_arena* arena, dd_view_u8* out)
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

	uint64_t size = 0;
	if (sys_file_size(&file, &size, &error) != DD_OK)
	{
		sys_file_close(&file);
		return DD_IO;
	}
	if (size >= UINT32_MAX || size > max_bytes)
	{
		sys_file_close(&file);
		return DD_LIMIT;
	}

	uint8_t* const bytes = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)size, 1);
	if (bytes == NULL)
	{
		sys_file_close(&file);
		return DD_NO_MEMORY;
	}

	size_t got = 0;
	while (got < size)
	{
		size_t done = 0;
		if (sys_file_read_at(&file, got, dd_slice_u8_make(bytes + got, (size_t)size - got), &done, &error) != DD_OK ||
		    done == 0)
		{
			break;
		}
		got += done;
	}
	sys_file_close(&file);
	if (got != size)
	{
		return DD_IO;
	}

	out->p = bytes;
	out->len = (size_t)size;
	return DD_OK;
}

// ---- Run and fate -------------------------------------------------------------------------------------------------

dd_status web_crash_run_text(const dd_string release, const dd_string build, const bool reports, const dd_slice_u8 out,
                             size_t* len)
{
	LD_CHECK(len != NULL);
	const dd_string reports_line = dd_string_cstr(reports ? "Reports: yes" : "Reports: no");
	const dd_string parts[] = {
		dd_string_cstr("Release: "),
		release,
		dd_string_cstr("\n"),
		build.len != 0 ? dd_string_cstr("Build: ") : dd_string_cstr(""),
		build,
		dd_string_cstr(build.len != 0 ? "\n" : ""),
		reports_line,
	};
	size_t need = 0;
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
	{
		if (!dd_add_size(need, parts[i].len, &need))
		{
			return DD_TOO_LARGE;
		}
	}
	*len = need;
	if (need > out.len)
	{
		return DD_TOO_SMALL;
	}
	size_t at = 0;
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
	{
		if (parts[i].len != 0)
		{
			memcpy(out.p + at, parts[i].p, parts[i].len);
			at += parts[i].len;
		}
	}
	return DD_OK;
}

web_crash_run web_crash_read_run(const dd_string text)
{
	web_crash_run run;
	run.release = ld_string_make(NULL, 0);
	run.build = ld_string_make(NULL, 0);
	run.reports = true;

	size_t at = 0;
	while (at < text.len)
	{
		size_t end = at;
		while (end < text.len && text.p[end] != '\n')
		{
			++end;
		}
		size_t line_end = end;
		if (line_end > at && text.p[line_end - 1] == '\r')
		{
			--line_end;
		}
		const dd_string line = ld_string_make(text.p + at, line_end - at);
		at = end < text.len ? end + 1 : text.len;

		// Stop at the end of the leading Key: Value header block.
		if (line.len == 0)
		{
			break;
		}

		// A key and a value are split at the first ": ".
		size_t colon = 0;
		while (colon + 1 < line.len && !(line.p[colon] == ':' && line.p[colon + 1] == ' '))
		{
			++colon;
		}
		if (colon == 0 || colon + 1 >= line.len)
		{
			break;
		}

		const dd_string key = ld_string_make(line.p, colon);
		const dd_string value = ld_string_make(line.p + colon + 2, line.len - colon - 2);
		if (dd_string_eq(key, dd_string_cstr("Release")))
		{
			run.release = value;
		}
		else if (dd_string_eq(key, dd_string_cstr("Build")))
		{
			run.build = value;
		}
		else if (dd_string_eq(key, dd_string_cstr("Reports")) && dd_string_eq(value, dd_string_cstr("no")))
		{
			run.reports = false;
		}
	}

	return run;
}

web_crash_fate web_crash_decide(const web_crash_run* run, const web_crash_policy* policy)
{
	// The run that crashed was not to report: a profile of its own, or a session that was not to reach the network.
	if (!run->reports)
	{
		return WEB_CRASH_REMOVE;
	}

	// Said by this run, not by the user's choice: the settings of such a run are its own and say nothing of them.
	if (!policy->run_may_report)
	{
		return WEB_CRASH_KEEP;
	}

	if (!policy->user_allows)
	{
		return WEB_CRASH_REMOVE;
	}
	return policy->online ? WEB_CRASH_SEND : WEB_CRASH_KEEP;
}

// ---- The zip ------------------------------------------------------------------------------------------------------

typedef struct web_zip_entry
{
	dd_string name;
	uint32_t crc;
	uint32_t compressed;
	uint32_t size;
	uint32_t offset;
	uint16_t method;
	uint16_t time;
	uint16_t date;
} web_zip_entry;

// A zip made in memory, a file at a time, each stored or deflated, whichever is smaller. No file of a crash report
// comes near the 4 GiB a plain zip holds: the host takes far less.
typedef struct web_zip
{
	dd_arena* arena;
	const web_crash_destination* to;
	web_buf bytes;
	web_zip_entry* entries;
	size_t count;
	size_t capacity;
	dd_status status;
} web_zip;

static uint32_t zip_crc32(const dd_view_u8 data)
{
	uint32_t crc = 0xFFFFFFFFu;
	for (size_t i = 0; i < data.len; ++i)
	{
		crc = crc_table[(crc ^ data.p[i]) & 0xFF] ^ (crc >> 8);
	}
	return crc ^ 0xFFFFFFFFu;
}

// A file's time as zip keeps it: local time in two-second steps, from 1980 to 2107.
static void dos_time_and_date(const int64_t modified, uint16_t* time, uint16_t* date)
{
	web_calendar c = {1980, 1, 1, 0, 0, 0};
	if (modified != SYS_TIME_UNSET && modified >= 0)
	{
		int64_t local = modified;
		if (sys_utc_to_local(modified, &local) != DD_OK)
		{
			local = modified;
		}
		if (local >= 0)
		{
			c = calendar_of(local);
		}
	}
	if (c.year < 1980)
	{
		c = (web_calendar){1980, 1, 1, 0, 0, 0};
	}
	if (c.year > 2107)
	{
		c = (web_calendar){2107, 12, 31, 23, 59, 58};
	}
	*time = (uint16_t)((c.hour << 11) | (c.minute << 5) | (c.second / 2));
	*date = (uint16_t)(((c.year - 1980) << 9) | (c.month << 5) | c.day);
}

static dd_status zip_put16(web_buf* b, const uint32_t value)
{
	const uint8_t bytes[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
	return web_buf_put(b, ld_view_u8_make(bytes, 2));
}

static dd_status zip_put32(web_buf* b, const uint32_t value)
{
	if (zip_put16(b, value & 0xFFFF) != DD_OK)
	{
		return b->status;
	}
	return zip_put16(b, value >> 16);
}

static void zip_init(web_zip* z, dd_arena* arena, const web_crash_destination* to)
{
	z->arena = arena;
	z->to = to;
	web_buf_init(&z->bytes, arena);
	z->entries = NULL;
	z->count = 0;
	z->capacity = 0;
	z->status = DD_OK;
}

static dd_status zip_add(web_zip* z, const dd_string name, const dd_view_u8 data, const int64_t modified)
{
	if (z->status != DD_OK)
	{
		return z->status;
	}
	if (name.len == 0 || name.len > UINT16_MAX || z->count >= UINT16_MAX || data.len >= UINT32_MAX ||
	    z->bytes.len >= UINT32_MAX)
	{
		return DD_LIMIT;
	}

	dd_view_u8 stored = data;
	uint16_t method = 0;
	if (z->to->deflate.compress != NULL && data.len != 0)
	{
		dd_view_u8 deflated = {NULL, 0};
		if (z->to->deflate.compress(z->to->deflate.ctx, data, z->arena, &deflated) && deflated.len < data.len)
		{
			stored = deflated;
			method = 8;
		}
	}

	size_t after = 0;
	if (!dd_add_size(z->bytes.len, 30, &after) || !dd_add_size(after, name.len, &after) ||
	    !dd_add_size(after, stored.len, &after) || after >= UINT32_MAX)
	{
		return DD_LIMIT;
	}

	web_zip_entry e;
	memset(&e, 0, sizeof e);
	e.name = dd_arena_string(z->arena, name);
	if (e.name.p == NULL)
	{
		return z->status = DD_NO_MEMORY;
	}
	e.crc = zip_crc32(data);
	e.size = (uint32_t)data.len;
	e.offset = (uint32_t)z->bytes.len;
	e.method = method;
	e.compressed = (uint32_t)stored.len;
	dos_time_and_date(modified, &e.time, &e.date);

	dd_status status = zip_put32(&z->bytes, 0x04034B50);
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, 20);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, 0x0800); // UTF-8 names
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, e.method);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, e.time);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, e.date);
	}
	if (status == DD_OK)
	{
		status = zip_put32(&z->bytes, e.crc);
	}
	if (status == DD_OK)
	{
		status = zip_put32(&z->bytes, e.compressed);
	}
	if (status == DD_OK)
	{
		status = zip_put32(&z->bytes, e.size);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, (uint32_t)name.len);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, 0);
	}
	if (status == DD_OK)
	{
		status = web_buf_put_string(&z->bytes, name);
	}
	if (status == DD_OK)
	{
		status = web_buf_put(&z->bytes, stored);
	}
	if (status != DD_OK)
	{
		return z->status = status;
	}

	if (z->count == z->capacity)
	{
		const size_t capacity = z->capacity == 0 ? 8 : z->capacity * 2;
		web_zip_entry* const grown = (web_zip_entry*)dd_arena_grow(z->arena, z->entries,
		                                                           z->capacity * sizeof(web_zip_entry),
		                                                           capacity * sizeof(web_zip_entry), 8);
		if (grown == NULL)
		{
			return z->status = DD_NO_MEMORY;
		}
		z->entries = grown;
		z->capacity = capacity;
	}
	z->entries[z->count++] = e;
	return DD_OK;
}

// What the zip would be with nothing more added: the files, and the directory and its end.
static size_t zip_size(const web_zip* z)
{
	size_t size = z->bytes.len + 22;
	for (size_t i = 0; i < z->count; ++i)
	{
		size += 46 + z->entries[i].name.len;
	}
	return size;
}

// Takes the last file added back out.
static void zip_remove_last(web_zip* z)
{
	if (z->count == 0)
	{
		return;
	}
	z->bytes.len = z->entries[z->count - 1].offset;
	--z->count;
}

static dd_status zip_finish(web_zip* z, dd_view_u8* out)
{
	if (z->status != DD_OK)
	{
		return z->status;
	}
	if (z->count > UINT16_MAX || z->bytes.len >= UINT32_MAX)
	{
		return z->status = DD_LIMIT;
	}
	const size_t directory = z->bytes.len;

	for (size_t i = 0; i < z->count; ++i)
	{
		const web_zip_entry* e = &z->entries[i];
		dd_status status = zip_put32(&z->bytes, 0x02014B50);
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, 20);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, 20);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, 0x0800);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, e->method);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, e->time);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, e->date);
		}
		if (status == DD_OK)
		{
			status = zip_put32(&z->bytes, e->crc);
		}
		if (status == DD_OK)
		{
			status = zip_put32(&z->bytes, e->compressed);
		}
		if (status == DD_OK)
		{
			status = zip_put32(&z->bytes, e->size);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, (uint32_t)e->name.len);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, 0);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, 0);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, 0);
		}
		if (status == DD_OK)
		{
			status = zip_put16(&z->bytes, 0);
		}
		if (status == DD_OK)
		{
			status = zip_put32(&z->bytes, 0);
		}
		if (status == DD_OK)
		{
			status = zip_put32(&z->bytes, e->offset);
		}
		if (status == DD_OK)
		{
			status = web_buf_put_string(&z->bytes, e->name);
		}
		if (status != DD_OK)
		{
			return z->status = status;
		}
	}

	const size_t directory_size = z->bytes.len - directory;
	if (directory_size >= UINT32_MAX)
	{
		return z->status = DD_LIMIT;
	}
	dd_status status = zip_put32(&z->bytes, 0x06054B50);
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, 0);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, 0);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, (uint32_t)z->count);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, (uint32_t)z->count);
	}
	if (status == DD_OK)
	{
		status = zip_put32(&z->bytes, (uint32_t)directory_size);
	}
	if (status == DD_OK)
	{
		status = zip_put32(&z->bytes, (uint32_t)directory);
	}
	if (status == DD_OK)
	{
		status = zip_put16(&z->bytes, 0);
	}
	if (status != DD_OK)
	{
		return z->status = status;
	}

	out->p = z->bytes.p;
	out->len = z->bytes.len;
	return DD_OK;
}

// ---- Logging ------------------------------------------------------------------------------------------------------

// Writes the parts of one line to the destination's log, where it has one.
static void note(const web_crash_destination* to, dd_arena* arena, const dd_string* parts, const size_t count)
{
	if (to->log.write == NULL)
	{
		return;
	}
	web_buf b;
	web_buf_init(&b, arena);
	dd_status status = DD_OK;
	for (size_t i = 0; i < count && status == DD_OK; ++i)
	{
		status = web_buf_put_string(&b, parts[i]);
	}
	dd_string line = {NULL, 0};
	if (status == DD_OK && web_buf_finish(&b, &line) == DD_OK)
	{
		to->log.write(to->log.ctx, line);
	}
}

// ---- The message --------------------------------------------------------------------------------------------------

// Splits a piece of work at its first tab: what it is, and the file it has open.
static void split_work(const dd_string text, dd_string* context, dd_string* path)
{
	size_t tab = 0;
	while (tab < text.len && text.p[tab] != '\t')
	{
		++tab;
	}
	*context = ld_string_make(text.p, tab);
	*path = tab < text.len ? ld_string_make(text.p + tab + 1, text.len - tab - 1) : ld_string_make(NULL, 0);
}

// What the host is told of a crash: the run's own lines, then what the report knows of the crash.
static dd_status crash_message(const web_report* report, web_buf* b)
{
	if (report->text.len != 0)
	{
		if (web_buf_put_string(b, report->text) != DD_OK)
		{
			return b->status;
		}
		if (report->text.p[report->text.len - 1] != '\n' && web_buf_put_byte(b, '\n') != DD_OK)
		{
			return b->status;
		}
	}

	if (web_buf_put_string(b, dd_string_cstr("Crash: ")) != DD_OK ||
	    web_buf_put_string(b, or_unknown(report->signal_name)) != DD_OK)
	{
		return b->status;
	}
	if (report->code_name.len != 0 &&
	    (web_buf_put_string(b, dd_string_cstr(" (")) != DD_OK || web_buf_put_string(b, report->code_name) != DD_OK ||
	     web_buf_put_byte(b, ')') != DD_OK))
	{
		return b->status;
	}
	if (report->code > 0 &&
	    (web_buf_put_string(b, dd_string_cstr(" at 0x")) != DD_OK || put_hex(b, report->address) != DD_OK))
	{
		return b->status;
	}
	if (web_buf_put_byte(b, '\n') != DD_OK)
	{
		return b->status;
	}

	if (web_buf_put_string(b, dd_string_cstr("Thread: ")) != DD_OK ||
	    web_buf_put_string(b, report->thread_name.len != 0 ? report->thread_name : dd_string_cstr("unnamed")) !=
	        DD_OK ||
	    web_buf_put_byte(b, '\n') != DD_OK)
	{
		return b->status;
	}

	if (report->started != 0 && report->time >= report->started)
	{
		if (web_buf_put_string(b, dd_string_cstr("Running: ")) != DD_OK ||
		    put_decimal(b, (uint64_t)report->time - (uint64_t)report->started) != DD_OK ||
		    web_buf_put_string(b, dd_string_cstr(" seconds\n")) != DD_OK)
		{
			return b->status;
		}
	}

	if (web_buf_put_string(b, dd_string_cstr("Build id: ")) != DD_OK ||
	    web_buf_put_string(b, report->build_id.len != 0 ? report->build_id : dd_string_cstr("none")) != DD_OK ||
	    web_buf_put_string(b, dd_string_cstr("\nReported: by the start after the crash\n")) != DD_OK)
	{
		return b->status;
	}

	// By type and stage, never by name, for the report is uploaded.
	for (size_t i = 0; i < report->work_count; ++i)
	{
		dd_string context = {NULL, 0};
		dd_string path = {NULL, 0};
		split_work(dd_block_string(report->block, report->work[i].text), &context, &path);
		const dd_string type = is_absolute_path(path) ? extension_of(path) : ld_string_make(NULL, 0);

		if (web_buf_put_string(b, dd_string_cstr("Open file ")) != DD_OK || web_buf_put_string(b, type) != DD_OK ||
		    web_buf_put_string(b, dd_string_cstr(" in ")) != DD_OK || web_buf_put_string(b, context) != DD_OK)
		{
			return b->status;
		}
		if (report->work[i].thread == report->thread &&
		    web_buf_put_string(b, dd_string_cstr(" (faulting thread)")) != DD_OK)
		{
			return b->status;
		}
		if (web_buf_put_byte(b, '\n') != DD_OK)
		{
			return b->status;
		}
	}

	return b->status;
}

// ---- Posting ------------------------------------------------------------------------------------------------------

// The crashed run's log, when it is the previous log and the crash lies within a little of its last write. Only the
// destination's previous log is ever sent, so a log of some other run is never sent in its place.
static bool log_of_crashed_run(const web_report* report, const web_crash_destination* to)
{
	if (to->previous_log.len == 0 || report->started == 0 || report->time == 0)
	{
		return false;
	}
	if (!path_exists(to->previous_log))
	{
		return false;
	}

	const int64_t modified = path_modified(to->previous_log);
	if (modified == SYS_TIME_UNSET)
	{
		return false;
	}
	if (report->started < WEB_CRASH_MIN_UNIX_S + WEB_CRASH_LOG_BEFORE_S || report->started > WEB_CRASH_MAX_UNIX_S ||
	    report->time < WEB_CRASH_MIN_UNIX_S || report->time > WEB_CRASH_MAX_UNIX_S - WEB_CRASH_LOG_AFTER_S)
	{
		return false;
	}
	const int64_t before = ticks_of(report->started - WEB_CRASH_LOG_BEFORE_S);
	const int64_t after = ticks_of(report->time + WEB_CRASH_LOG_AFTER_S);
	return modified >= before && modified <= after;
}

// Appends text for a ZIP entry file name, replacing path separators, control bytes and ".." sequences with '_'.
static dd_status put_sanitized_segment(web_buf* b, const dd_string text)
{
	uint8_t prev = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		uint8_t c = text.p[i];
		if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':' || (c == '.' && prev == '.'))
		{
			c = '_';
		}
		if (web_buf_put_byte(b, c) != DD_OK)
		{
			return b->status;
		}
		prev = c;
	}
	return DD_OK;
}

// The report's entry name in the zip: the product, the release and build, and when the crash was reported.
static dd_status entry_name(const web_report* report, const web_crash_run* run, const web_crash_destination* to,
                            dd_arena* arena, dd_string* out)
{
	web_buf b;
	web_buf_init(&b, arena);
	if (put_sanitized_segment(&b, to->product) != DD_OK || web_buf_put_byte(&b, '-') != DD_OK ||
	    put_sanitized_segment(&b, or_unknown(run->release)) != DD_OK)
	{
		return b.status;
	}
	if (run->build.len != 0 && (web_buf_put_byte(&b, '-') != DD_OK || put_sanitized_segment(&b, run->build) != DD_OK))
	{
		return b.status;
	}
	if (web_buf_put_byte(&b, '-') != DD_OK || put_stamp(&b, ticks_of(report->time)) != DD_OK)
	{
		return b.status;
	}
	return web_buf_finish(&b, out);
}

static dd_string with_suffix(dd_arena* arena, const dd_string stem, const char* suffix, dd_status* status)
{
	web_buf b;
	web_buf_init(&b, arena);
	dd_string out = ld_string_make(NULL, 0);
	if (web_buf_put_string(&b, stem) != DD_OK || web_buf_put_string(&b, dd_string_cstr(suffix)) != DD_OK ||
	    web_buf_finish(&b, &out) != DD_OK)
	{
		*status = b.status;
		return ld_string_make(NULL, 0);
	}
	return out;
}

// The system's version, as the form's version field has it: the destination's, or else sys's own, which is Windows'
// major.minor with Windows 11 as 11.0.
static dd_string os_of(const web_crash_destination* to, dd_arena* arena)
{
	if (to->os.len != 0)
	{
		return to->os;
	}
	uint8_t* const storage = (uint8_t*)dd_arena_alloc_uninit(arena, 64, 1);
	dd_string version = {NULL, 0};
	if (storage != NULL && sys_os_version(ld_slice_u8_make(storage, 64), &version) == DD_OK)
	{
		return version;
	}
	return dd_string_cstr("unknown");
}

// Posts one report: the report as a person reads it, the minidump beside it where Windows wrote one, and the crashed
// run's log. *status is the status the host gave, or 0 where nothing reached it.
static dd_status discard_body(void* ctx, const dd_view_u8 bytes)
{
	(void)ctx;
	(void)bytes;
	return DD_OK;
}

static dd_status post_report(const web_report* report, const web_crash_run* run, const web_crash_destination* to,
                             web_host** host_slot, dd_arena* arena, int32_t* status)
{
	*status = 0;
	const size_t max_upload = to->max_upload_bytes != 0 ? to->max_upload_bytes : WEB_CRASH_DEFAULT_UPLOAD;

	dd_string entry = {NULL, 0};
	dd_status built = entry_name(report, run, to, arena, &entry);
	if (built != DD_OK)
	{
		return built;
	}

	web_zip zip;
	zip_init(&zip, arena, to);
	dd_status file_status = DD_OK;
	const dd_string report_name = with_suffix(arena, entry, ".crash.txt", &file_status);
	if (file_status != DD_OK)
	{
		return file_status;
	}
	const dd_status added_report = zip_add(&zip, report_name, dd_string_bytes(report->shareable),
	                                       ticks_of(report->time));
	if (added_report != DD_OK)
	{
		return added_report;
	}

	// The crashed run's own log goes with it, bounded by the upload cap before reading. The run before it is kept
	// nowhere once this one has started: this run's log has taken the name, and the crashed run's is its previous.
	if (log_of_crashed_run(report, to))
	{
		const size_t current = zip_size(&zip);
		const size_t max_read = to->deflate.compress != NULL ? max_upload
		                                                     : (current < max_upload ? max_upload - current : 0);
		dd_view_u8 log = {NULL, 0};
		const dd_status read = read_file(to->previous_log, max_read, arena, &log);
		if (read == DD_NO_MEMORY)
		{
			return read;
		}
		if (read == DD_LIMIT)
		{
			const dd_string line[] = {
				dd_string_cstr("the log of the crashed run is too large to send, so it is left out")};
			note(to, arena, line, 1);
		}
		else if (read == DD_OK)
		{
			const dd_string log_name = with_suffix(arena, to->app_stem, ".log", &file_status);
			if (file_status != DD_OK)
			{
				return file_status;
			}
			const dd_status added_log = zip_add(&zip, log_name, log, path_modified(to->previous_log));
			if (added_log == DD_NO_MEMORY)
			{
				return added_log;
			}
			if (added_log == DD_LIMIT || (added_log == DD_OK && zip_size(&zip) > max_upload))
			{
				if (added_log == DD_OK)
				{
					zip_remove_last(&zip);
				}
				const dd_string line[] = {
					dd_string_cstr("the log of the crashed run is too large to send, so it is left out")};
				note(to, arena, line, 1);
			}
		}
	}
	else
	{
		const dd_string line[] = {dd_string_cstr("the log of the crashed run is gone, so it is not sent")};
		note(to, arena, line, 1);
	}

	// The process's memory, which places the crash where the report's addresses alone do not: last, so a host that
	// takes less still gets the rest.
	if (report->dump.len != 0 && path_exists(report->dump))
	{
		const size_t current = zip_size(&zip);
		const size_t max_read = to->deflate.compress != NULL ? max_upload
		                                                     : (current < max_upload ? max_upload - current : 0);
		dd_view_u8 dump = {NULL, 0};
		const dd_status read = read_file(report->dump, max_read, arena, &dump);
		if (read == DD_NO_MEMORY)
		{
			return read;
		}
		if (read == DD_LIMIT)
		{
			const dd_string line[] = {
				dd_string_cstr("the minidump is too large to send, so the report goes without it")};
			note(to, arena, line, 1);
		}
		else if (read == DD_OK)
		{
			const dd_string dump_name = with_suffix(arena, entry, ".dmp", &file_status);
			if (file_status != DD_OK)
			{
				return file_status;
			}
			const dd_status added_dump = zip_add(&zip, dump_name, dump, path_modified(report->dump));
			if (added_dump == DD_NO_MEMORY)
			{
				return added_dump;
			}
			if (added_dump == DD_LIMIT || (added_dump == DD_OK && zip_size(&zip) > max_upload))
			{
				if (added_dump == DD_OK)
				{
					zip_remove_last(&zip);
				}
				const dd_string line[] = {
					dd_string_cstr("the minidump is too large to send, so the report goes without it")};
				note(to, arena, line, 1);
			}
		}
	}

	dd_view_u8 zipped = {NULL, 0};
	const dd_status finished = zip_finish(&zip, &zipped);
	if (finished != DD_OK)
	{
		return finished;
	}

	web_buf message;
	web_buf_init(&message, arena);
	dd_string message_text = {NULL, 0};
	dd_status text_status = crash_message(report, &message);
	if (text_status == DD_OK)
	{
		text_status = web_buf_finish(&message, &message_text);
	}
	if (text_status != DD_OK)
	{
		return text_status;
	}

	web_buf subject;
	web_buf_init(&subject, arena);
	dd_string subject_text = {NULL, 0};
	text_status = web_buf_put_string(&subject, to->product);
	if (text_status == DD_OK)
	{
		text_status = web_buf_put_string(&subject, dd_string_cstr(" CRASH report"));
	}
	if (text_status == DD_OK)
	{
		text_status = web_buf_finish(&subject, &subject_text);
	}
	if (text_status != DD_OK)
	{
		return text_status;
	}

	const dd_string release_field = to->release_field.len != 0 ? to->release_field : dd_string_cstr("release");
	web_param fields[] = {
		{dd_string_cstr("message"), message_text}, {dd_string_cstr("version"), os_of(to, arena)},
		{release_field, or_unknown(run->release)}, {dd_string_cstr("build"), or_unknown(run->build)},
		{dd_string_cstr("subject"), subject_text}, {dd_string_cstr("submit"), dd_string_cstr("Send Report")},
	};

	web_form form;
	memset(&form, 0, sizeof form);
	form.fields = web_params(fields, sizeof fields / sizeof fields[0]);
	form.file_field = dd_string_cstr("ff");
	form.file_name = dd_string_cstr("crash.zip");
	form.file = zipped;

	web_form_body body;
	size_t body_len = 0;
	dd_status encoded = web_form_encode(&form, dd_slice_u8_make(NULL, 0), &body, &body_len);
	if (encoded == DD_TOO_SMALL)
	{
		const dd_slice_u8 room = dd_arena_bytes(arena, body_len);
		encoded = room.p != NULL ? web_form_encode(&form, room, &body, &body_len) : DD_NO_MEMORY;
	}
	if (encoded != DD_OK)
	{
		return encoded;
	}

	web_param content_type = {dd_string_cstr("Content-Type"), body.content_type};
	web_request request;
	memset(&request, 0, sizeof request);
	request.verb = WEB_POST;
	request.path = dd_string_cstr("/crash");
	request.headers = web_params(&content_type, 1);
	request.body = body.body;
	request.max_header_bytes = WEB_CRASH_MAX_HEADER_BYTES;
	request.max_response_bytes = WEB_CRASH_MAX_RESPONSE_BYTES;
	request.total_timeout_ms = WEB_CRASH_TOTAL_TIMEOUT_MS;
	request.cancel = to->cancel;
	request
		.no_redirects = true; // a report goes to its own host alone, and a redirected POST may arrive without its body

	if (to->transport.post != NULL)
	{
		*status = to->transport.post(to->transport.ctx, &request);
		return DD_OK;
	}

	dd_error error;
	memset(&error, 0, sizeof error);
	if (*host_slot == NULL)
	{
		web_host_config config;
		memset(&config, 0, sizeof config);
		config.name = to->host;
		config.port = to->port;
		config.plain_http = to->plain_http;

		const dd_status created = web_host_create(&config, to->alloc, host_slot, &error);
		if (created == DD_NO_MEMORY)
		{
			return DD_NO_MEMORY;
		}
		if (created != DD_OK)
		{
			return DD_OK;
		}
	}

	// The body of the host's answer is not wanted: only its status is.
	web_sink discard;
	discard.ctx = NULL;
	discard.write = discard_body;
	discard.finish = NULL;
	request.sink = discard;
	dd_pack pack = dd_pack_alloc(to->alloc);
	const web_response* response = NULL;
	if (web_send(*host_slot, &request, arena, &pack, &response, &error) == DD_OK)
	{
		*status = response->status;
		if (pack.allocated)
		{
			dd_block_free(&response->block, to->alloc);
		}
	}
	return DD_OK;
}

// ---- Dealing with the reports -------------------------------------------------------------------------------------

// Removes a report and the minidump beside it, through sys, which knows the names its reports are given.
static void remove_report(const web_report* report, const web_crash_destination* to)
{
	(void)sys_crash_remove(report->path, to->app_stem);
}

// Sorts the indexes of reports newest first. Reports with the same time keep the order they were given in.
static void sort_newest_first(size_t* order, const web_report* reports, const size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		order[i] = i;
	}
	for (size_t i = 1; i < count; ++i)
	{
		const size_t item = order[i];
		size_t j = i;
		while (j > 0 && reports[order[j - 1]].time < reports[item].time)
		{
			order[j] = order[j - 1];
			--j;
		}
		order[j] = item;
	}
}

static dd_status deal_with(const web_report* report, const web_crash_policy* policy, const web_crash_destination* to,
                           web_host** host_slot, dd_arena* arena, bool* host_unavailable, size_t* sent)
{
	const dd_string name = sys_path_file_name(report->path);

	if (!path_exists(report->path))
	{
		const dd_string line[] = {dd_string_cstr("crash report "), name,
		                          dd_string_cstr(" has been dealt with already")};
		note(to, arena, line, 3);
		return DD_OK;
	}

	const web_crash_run run = web_crash_read_run(report->text);
	switch (web_crash_decide(&run, policy))
	{
	case WEB_CRASH_KEEP:
	{
		const dd_string line[] = {dd_string_cstr("crash report "), name,
		                          dd_string_cstr(" is kept for a run that can send it")};
		note(to, arena, line, 3);
		return DD_OK;
	}
	case WEB_CRASH_REMOVE:
	{
		const dd_string reason = run.reports ? dd_string_cstr("the user has turned crash reports off")
		                                     : dd_string_cstr("the run reported none");
		const dd_string line[] = {dd_string_cstr("crash report "), name, dd_string_cstr(" is not sent: "), reason};
		note(to, arena, line, 4);
		remove_report(report, to);
		return DD_OK;
	}
	case WEB_CRASH_SEND: break;
	}

	if (*host_unavailable || sys_cancel_requested(to->cancel))
	{
		const dd_string line[] = {dd_string_cstr("crash report "), name, dd_string_cstr(" is kept for the next start")};
		note(to, arena, line, 3);
		return DD_OK;
	}

	int32_t status = 0;
	const dd_status posted = post_report(report, &run, to, host_slot, arena, &status);
	if (posted != DD_OK)
	{
		return posted;
	}

	// A host that answered has had its say, and a request it refused is no better the next time. One that timed the
	// request out (408) or asked for fewer (429) would take it later, and so would one that was not reached at all. A
	// redirect, which is not followed, is not the host's answer to the report.
	const bool later = status == 408 || status == 429 || (status >= 300 && status < 400);
	char number[16];
	snprintf(number, sizeof number, "%" PRId32, status);
	if (status >= 200 && status < 500 && !later)
	{
		const bool accepted = status < 300;
		const dd_string line[] = {dd_string_cstr("crash report "), name,
		                          dd_string_cstr(accepted ? " was sent (" : " was refused ("), dd_string_cstr(number),
		                          dd_string_cstr(")")};
		note(to, arena, line, 5);
		remove_report(report, to);
		if (accepted)
		{
			++*sent;
		}
	}
	else
	{
		const dd_string line[] = {dd_string_cstr("crash report "), name, dd_string_cstr(" was not taken ("),
		                          dd_string_cstr(number), dd_string_cstr("), so it is kept")};
		note(to, arena, line, 5);
		*host_unavailable = true;
	}
	return DD_OK;
}

// The path of the file named name in folder, made in arena: the folder, a separator where it has none, and the name.
static dd_string path_in_folder(const dd_string folder, const dd_string name, dd_arena* arena)
{
	web_buf b;
	web_buf_init(&b, arena);
	if (web_buf_put_string(&b, folder) != DD_OK)
	{
		return ld_string_make(NULL, 0);
	}
	const bool separated = folder.len == 0 || folder.p[folder.len - 1] == '/' || folder.p[folder.len - 1] == '\\';
	if (!separated && web_buf_put_byte(&b, '/') != DD_OK)
	{
		return ld_string_make(NULL, 0);
	}
	if (web_buf_put_string(&b, name) != DD_OK)
	{
		return ld_string_make(NULL, 0);
	}
	dd_string out = ld_string_make(NULL, 0);
	if (web_buf_finish(&b, &out) != DD_OK)
	{
		return ld_string_make(NULL, 0);
	}
	return out;
}

dd_status web_crash_read_pending(const dd_string folder, const dd_string stem, dd_arena* scratch,
                                 const dd_allocator* alloc, web_crash_reports* out, dd_error* error)
{
	if (out == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no list for the crash reports");
	}
	memset(out, 0, sizeof *out);
	out->alloc = alloc;
	if (scratch == NULL || alloc == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no scratch or allocator for the crash reports");
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_string names = {NULL, 0};
	dd_status status = sys_crash_pending(folder, stem, scratch, &names);
	if (status != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return web_fail(error, status, "the crash reports could not be listed");
	}

	// The names come oldest first: the newest are read, as many as the list holds.
	const size_t first = names.len > WEB_CRASH_MAX_REPORTS ? names.len - WEB_CRASH_MAX_REPORTS : 0;
	for (size_t i = first; i < names.len && status == DD_OK; ++i)
	{
		const dd_arena_mark each = dd_arena_save(scratch);
		const dd_string path = path_in_folder(folder, names.p[i], scratch);
		if (path.p == NULL)
		{
			status = web_fail(error, DD_NO_MEMORY, "no memory for a crash report's path");
			break;
		}

		dd_pack pack = dd_pack_alloc(alloc);
		const dd_block* block = NULL;
		dd_error read_error;
		memset(&read_error, 0, sizeof read_error);
		const dd_status read = sys_crash_read(path, scratch, &pack, &block, &read_error);
		if (read == DD_OK)
		{
			out->p[out->len++] = sys_crash_report_of(block);
		}
		else if (read == DD_NO_MEMORY)
		{
			status = web_fail(error, DD_NO_MEMORY, "no memory for a crash report");
		}
		else if (read == DD_MALFORMED || read == DD_TRUNCATED)
		{
			(void)sys_crash_remove(path, stem);
		}
		dd_arena_restore(scratch, each);
	}
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		web_crash_reports_free(out);
	}
	return status;
}

void web_crash_reports_free(web_crash_reports* reports)
{
	if (reports == NULL)
	{
		return;
	}
	for (size_t i = 0; i < reports->len; ++i)
	{
		if (reports->p[i] != NULL)
		{
			dd_block_free(&reports->p[i]->block, reports->alloc);
		}
		reports->p[i] = NULL;
	}
	reports->len = 0;
}

// Sends the reports, the newest first. One instance deals with them at a time: where another holds the lock sys takes
// for `<stem>.crash-reports`, these are left to it. Where the lock cannot be had for another reason they are dealt with
// all the same.
dd_status web_crash_send(const web_crash_reports* reports, const web_crash_policy* policy,
                         const web_crash_destination* to, size_t* sent, dd_error* error)
{
	if (sent != NULL)
	{
		*sent = 0;
	}
	if (policy == NULL || to == NULL || reports == NULL || to->alloc == NULL || reports->len > WEB_CRASH_MAX_REPORTS)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no crash policy, destination, allocator or valid reports");
	}
	for (size_t i = 0; i < reports->len; ++i)
	{
		if (reports->p[i] == NULL)
		{
			return web_fail(error, DD_INVALID_ARGUMENT, "a crash report is missing");
		}
	}
	if (reports->len == 0)
	{
		return DD_OK;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, to->alloc, 0);
	dd_status status = DD_OK;
	size_t done = 0;

	sys_instance_lock lock;
	memset(&lock, 0, sizeof lock);
	bool already_running = false;
	dd_error lock_error;
	memset(&lock_error, 0, sizeof lock_error);
	static const char suffix[] = ".crash-reports";
	uint8_t name[SYS_INSTANCE_NAME_MAX];
	if (to->app_stem.len > sizeof name - (sizeof suffix - 1))
	{
		dd_arena_free(&arena);
		return web_fail(error, DD_INVALID_ARGUMENT, "the crash reports' lock name is too long");
	}
	// Only the lock needs a portable name. Discovery and removal use the original file stem.
	for (size_t i = 0; i < to->app_stem.len; ++i)
	{
		name[i] = to->app_stem.p[i] == ' ' ? '_' : to->app_stem.p[i];
	}
	memcpy(name + to->app_stem.len, suffix, sizeof suffix - 1);
	const dd_string lock_name = dd_string_make(name, to->app_stem.len + sizeof suffix - 1);
	const dd_status held = sys_instance_lock_acquire(lock_name, &lock, &already_running, &lock_error);
	if (held == DD_INVALID_ARGUMENT)
	{
		const dd_string line[] = {
			dd_string_cstr("the application's name names no lock for the crash reports, so none are sent")};
		note(to, &arena, line, 1);
		dd_arena_free(&arena);
		return web_fail(error, DD_INVALID_ARGUMENT, "the application's stem names no crash reports' lock");
	}
	if (held == DD_OK && already_running)
	{
		const dd_string line[] = {
			dd_string_cstr("another instance is dealing with the crash reports, so they are left to it")};
		note(to, &arena, line, 1);
		dd_arena_free(&arena);
		return DD_OK;
	}
	const bool locked = held == DD_OK;

	web_report* const resolved = (web_report*)dd_arena_array(&arena, reports->len, sizeof(web_report),
	                                                         _Alignof(web_report));
	size_t* const order = (size_t*)dd_arena_array(&arena, reports->len, sizeof(size_t), _Alignof(size_t));
	if (resolved == NULL || order == NULL)
	{
		status = web_fail(error, DD_NO_MEMORY, "no memory to order the reports");
	}
	else
	{
		for (size_t i = 0; i < reports->len; ++i)
		{
			web_report_of(reports->p[i], &resolved[i]);
		}
		sort_newest_first(order, resolved, reports->len);

		// Once the host has not taken one, those still to go wait for the next start: a host that cannot be reached, or
		// asks for fewer, would answer them no differently, and each would wait out the network's timeouts first.
		web_host* host = NULL;
		bool host_unavailable = false;
		for (size_t i = 0; i < reports->len && status == DD_OK; ++i)
		{
			const dd_arena_mark mark = dd_arena_save(&arena);
			status = deal_with(&resolved[order[i]], policy, to, &host, &arena, &host_unavailable, &done);
			dd_arena_restore(&arena, mark);
		}
		if (host != NULL)
		{
			web_host_destroy(host, to->alloc);
		}
		if (status != DD_OK)
		{
			web_fail(error, status, "a report could not be sent");
		}
	}

	if (locked)
	{
		sys_instance_unlock(&lock);
	}
	dd_arena_free(&arena);
	if (sent != NULL)
	{
		*sent = done;
	}
	return status;
}
