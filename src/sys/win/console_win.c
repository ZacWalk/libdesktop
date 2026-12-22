// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows console - whether a standard stream is one, UTF-8 text on it while the process runs, a line of
// standard input read as UTF-8, and the Ctrl-C and Ctrl-Break interrupt routed to the caller.

#include "sys_win.h"

#include "libdesktop/sys/console.h"

#include <stdlib.h>

static uint32_t g_saved_output_cp = 0;
static uint32_t g_saved_input_cp = 0;
static bool g_replaced = false;
static bool g_restore_registered = false;
static uintptr_t g_interrupt = 0;

static HANDLE sys_win_standard(const sys_stream stream)
{
	switch (stream)
	{
	case SYS_STREAM_IN: return GetStdHandle(STD_INPUT_HANDLE);
	case SYS_STREAM_OUT: return GetStdHandle(STD_OUTPUT_HANDLE);
	case SYS_STREAM_ERR: return GetStdHandle(STD_ERROR_HANDLE);
	}
	return NULL;
}

bool sys_stream_is_terminal(const sys_stream stream)
{
	const HANDLE handle = sys_win_standard(stream);
	DWORD mode = 0;
	return handle != NULL && handle != INVALID_HANDLE_VALUE && GetConsoleMode(handle, &mode) != 0;
}

// Records a status and the words for it in error, which may be null. words is NUL-terminated and is cut to fit.
static dd_status sys_win_stream_fail(dd_error* error, dd_status status, const char* words)
{
	if (error != NULL)
	{
		size_t n = strlen(words);
		if (n > sizeof error->text - 1)
		{
			n = sizeof error->text - 1;
		}
		error->status = status;
		memcpy(error->text, words, n);
		error->text[n] = 0;
	}
	return status;
}

dd_status sys_stream_write(const sys_stream stream, const dd_view_u8 bytes, dd_error* error)
{
	if (stream == SYS_STREAM_IN)
	{
		return sys_win_stream_fail(error, DD_INVALID_ARGUMENT, "standard input is not written");
	}
	if (bytes.len == 0)
	{
		return DD_OK;
	}
	const HANDLE handle = sys_win_standard(stream);
	if (handle == NULL || handle == INVALID_HANDLE_VALUE)
	{
		return sys_win_stream_fail(error, DD_NOT_FOUND, "the process has no such standard stream");
	}

	size_t done = 0;
	while (done < bytes.len)
	{
		const size_t left = bytes.len - done;
		const DWORD take = left > 0x7fffffffu ? 0x7fffffffu : (DWORD)left;
		DWORD put = 0;
		if (!WriteFile(handle, bytes.p + done, take, &put, NULL))
		{
			dd_error se;
			const dd_status status = sys_win_fail(&se, GetLastError());
			return sys_win_stream_fail(error, (dd_status)status, se.text);
		}
		if (put == 0)
		{
			return sys_win_stream_fail(error, DD_IO, "the stream took no bytes");
		}
		done += put;
	}
	return DD_OK;
}

dd_status sys_console_write_text(const sys_stream stream, const dd_string text, dd_error* error)
{
	if (stream == SYS_STREAM_IN)
	{
		return sys_win_stream_fail(error, DD_INVALID_ARGUMENT, "standard input is not written");
	}
	if (text.len == 0)
	{
		return DD_OK;
	}
	const HANDLE handle = sys_win_standard(stream);
	DWORD mode = 0;
	if (handle == NULL || handle == INVALID_HANDLE_VALUE)
	{
		return sys_win_stream_fail(error, DD_NOT_FOUND, "the process has no such standard stream");
	}
	if (GetConsoleMode(handle, &mode) == 0)
	{
		return sys_stream_write(stream, dd_string_bytes(text), error);
	}

	// The text is converted a chunk at a time into stack storage. A chunk ends before a byte that continues a character, so no
	// character is split; UTF-8 never gives more UTF-16 units than bytes, so a chunk of bytes fits the storage.
	enum
	{
		chunk = 2048
	};
	wchar_t wide[chunk];
	size_t done = 0;
	while (done < text.len)
	{
		size_t take = text.len - done < chunk ? text.len - done : chunk;
		if (take < text.len - done)
		{
			while (take > 0 && (text.p[done + take] & 0xC0u) == 0x80u)
			{
				--take;
			}
		}
		if (take == 0)
		{
			take = text.len - done < chunk ? text.len - done : chunk;
		}

		const int units = MultiByteToWideChar(CP_UTF8, 0, (LPCCH)(text.p + done), (int)take, wide, chunk);
		if (units <= 0)
		{
			return sys_win_stream_fail(error, DD_INVALID_ARGUMENT, "the text could not be converted to UTF-16");
		}
		int at = 0;
		while (at < units)
		{
			DWORD put = 0;
			if (!WriteConsoleW(handle, wide + at, (DWORD)(units - at), &put, NULL))
			{
				dd_error se;
				const dd_status status = sys_win_fail(&se, GetLastError());
				return sys_win_stream_fail(error, (dd_status)status, se.text);
			}
			if (put == 0)
			{
				return sys_win_stream_fail(error, DD_IO, "the console took no characters");
			}
			at += (int)put;
		}
		done += take;
	}
	return DD_OK;
}

void sys_console_restore(void)
{
	if (!g_replaced)
	{
		return;
	}
	if (g_saved_output_cp != 0)
	{
		(void)SetConsoleOutputCP((uint32_t)g_saved_output_cp);
	}
	if (g_saved_input_cp != 0)
	{
		(void)SetConsoleCP((uint32_t)g_saved_input_cp);
	}
	g_replaced = false;
}

dd_status sys_console_use_utf8(dd_error* error)
{
	if (!g_replaced)
	{
		g_saved_output_cp = GetConsoleOutputCP();
		g_saved_input_cp = GetConsoleCP();
	}
	// Without a console both code pages read as zero, and there is nothing to change.
	if (g_saved_output_cp == 0 && g_saved_input_cp == 0)
	{
		return DD_OK;
	}

	if (!SetConsoleOutputCP(CP_UTF8))
	{
		return sys_win_fail(error, GetLastError());
	}
	if (!SetConsoleCP(CP_UTF8))
	{
		const uint32_t code = GetLastError();
		if (g_saved_output_cp != 0)
		{
			(void)SetConsoleOutputCP((uint32_t)g_saved_output_cp);
		}
		if (g_replaced && g_saved_input_cp != 0)
		{
			(void)SetConsoleCP((uint32_t)g_saved_input_cp);
		}
		g_replaced = false;
		return sys_win_fail(error, code);
	}
	g_replaced = true;
	if (!g_restore_registered && atexit(sys_console_restore) == 0)
	{
		g_restore_registered = true;
	}
	return DD_OK;
}

// Appends units, converted to UTF-8, to the line of *length bytes in storage, keeping a byte for its terminator.
// DD_TOO_SMALL, with nothing written, when they do not fit.
static dd_status sys_win_console_put(const wchar_t* units, const size_t count, dd_slice_u8 storage, size_t* length)
{
	const int needed = WideCharToMultiByte(CP_UTF8, 0, units, (int)count, NULL, 0, NULL, NULL);
	if (needed <= 0)
	{
		return DD_IO;
	}
	if ((size_t)needed >= storage.len - *length)
	{
		return DD_TOO_SMALL;
	}
	if (WideCharToMultiByte(CP_UTF8, 0, units, (int)count, (LPSTR)(storage.p + *length), needed, NULL, NULL) != needed)
	{
		return DD_IO;
	}
	*length += (size_t)needed;
	return DD_OK;
}

// What a console line holds back while it is read: carriage returns, which are dropped when the line ends after them,
// and a high surrogate whose low half may come in the next chunk.
typedef struct sys_win_console_held
{
	size_t returns;
	wchar_t high;
} sys_win_console_held;

// Takes one unit of a console line into storage, writing what was held back before it once it is known to stay.
static dd_status sys_win_console_unit(const wchar_t unit, sys_win_console_held* held, dd_slice_u8 storage,
                                      size_t* length)
{
	dd_status status = DD_OK;
	if (held->high != 0)
	{
		const wchar_t pair[2] = {held->high, unit};
		const bool low = unit >= 0xDC00 && unit <= 0xDFFF;
		held->high = 0;
		// A pair is converted whole; a high surrogate alone becomes U+FFFD, as it would in the whole line.
		status = sys_win_console_put(pair, low ? 2 : 1, storage, length);
		if (low || status != DD_OK)
		{
			return status;
		}
	}
	if (unit == L'\r')
	{
		++held->returns;
		return DD_OK;
	}
	for (; held->returns > 0 && status == DD_OK; --held->returns)
	{
		status = sys_win_console_put(L"\r", 1, storage, length);
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (unit >= 0xD800 && unit <= 0xDBFF)
	{
		held->high = unit;
		return DD_OK;
	}
	return sys_win_console_put(&unit, 1, storage, length);
}

// A console line arrives as UTF-16 as it is typed, so it is converted into storage as it comes, a piece at a time, and
// needs no buffer of its own. A line too long for storage is read to its end and lost.
static dd_status sys_win_console_line(const HANDLE input, dd_slice_u8 storage, dd_string* line, bool* got,
                                      dd_error* error)
{
	sys_win_console_held held = {0, 0};
	size_t length = 0;
	dd_status status = DD_OK;
	bool any = false;
	bool ended = false;
	while (!ended)
	{
		wchar_t chunk[256];
		DWORD read = 0;
		if (!ReadConsoleW(input, chunk, (uint32_t)(sizeof chunk / sizeof chunk[0]), &read, NULL))
		{
			return sys_win_fail(error, GetLastError());
		}
		const uint32_t read_count = read;
		if (read_count == 0)
		{
			break;
		}
		any = true;
		for (uint32_t i = 0; i < read_count && !ended; ++i)
		{
			if (chunk[i] == L'\n')
			{
				ended = true;
			}
			else if (chunk[i] == 0x1a && length == 0 && held.returns == 0 && held.high == 0 && status == DD_OK)
			{
				// Ctrl-Z at the start of a line is the console's end of input.
				*got = false;
				return DD_OK;
			}
			else if (status == DD_OK)
			{
				status = sys_win_console_unit(chunk[i], &held, storage, &length);
				if (status != DD_OK && status != DD_TOO_SMALL)
				{
					return status;
				}
			}
		}
	}
	if (!any)
	{
		*got = false;
		return DD_OK;
	}
	if (status == DD_OK && held.high != 0)
	{
		status = sys_win_console_put(&held.high, 1, storage, &length);
	}
	if (status == DD_OK && length >= storage.len)
	{
		status = DD_TOO_SMALL;
	}
	if (status != DD_OK)
	{
		return status;
	}
	storage.p[length] = 0;
	line->p = storage.p;
	line->len = length;
	*got = true;
	return DD_OK;
}

// Redirected input is already UTF-8, so its bytes are copied up to a newline.
static dd_status sys_win_byte_line(const HANDLE input, dd_slice_u8 storage, dd_string* line, bool* got, dd_error* error)
{
	size_t length = 0;
	bool any = false;
	for (;;)
	{
		uint8_t byte = 0;
		DWORD read = 0;
		if (!ReadFile(input, &byte, 1, &read, NULL))
		{
			const uint32_t code = GetLastError();
			if (code == ERROR_BROKEN_PIPE || code == ERROR_HANDLE_EOF)
			{
				break;
			}
			return sys_win_fail(error, code);
		}
		const uint32_t read_count = read;
		if (read_count == 0)
		{
			break;
		}
		any = true;
		if (byte == '\n')
		{
			break;
		}
		if (length + 1 >= storage.len)
		{
			return DD_TOO_SMALL;
		}
		storage.p[length++] = byte;
	}
	if (!any)
	{
		*got = false;
		return DD_OK;
	}
	if (length > 0 && storage.p[length - 1] == '\r')
	{
		--length;
	}
	storage.p[length] = 0;
	line->p = storage.p;
	line->len = length;
	*got = true;
	return DD_OK;
}

dd_status sys_console_read_line(dd_slice_u8 storage, dd_string* line, bool* got, dd_error* error)
{
	*got = false;
	const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
	if (input == NULL || input == INVALID_HANDLE_VALUE)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_make(NULL, 0));
		return DD_NOT_FOUND;
	}
	DWORD mode = 0;
	if (GetConsoleMode(input, &mode))
	{
		return sys_win_console_line(input, storage, line, got, error);
	}
	return sys_win_byte_line(input, storage, line, got, error);
}

static BOOL WINAPI sys_win_console_handler(const DWORD control)
{
	const uint32_t event = control;
	if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
	{
		return FALSE;
	}
	const sys_interrupt_fn fn = (sys_interrupt_fn)sys_atomic_load_uptr(&g_interrupt);
	return fn != NULL && fn() ? TRUE : FALSE;
}

dd_status sys_interrupt_handler(const sys_interrupt_fn fn, dd_error* error)
{
	(void)sys_atomic_exchange_uptr(&g_interrupt, (uintptr_t)fn);
	// Removing the handler first keeps a second registration from stacking a duplicate.
	(void)SetConsoleCtrlHandler(sys_win_console_handler, FALSE);
	if (fn == NULL)
	{
		return DD_OK;
	}
	if (!SetConsoleCtrlHandler(sys_win_console_handler, TRUE))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}
