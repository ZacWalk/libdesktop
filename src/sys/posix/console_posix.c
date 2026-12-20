// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the POSIX console - whether a standard stream is a terminal, a line of standard input read as UTF-8 (POSIX
// terminals are UTF-8 already, so nothing changes for them), and SIGINT routed to the caller's interrupt routine.

#include "sys_posix.h"

#include "libdesktop/sys/console.h"

#include <signal.h>
#include <stdint.h>
#include <unistd.h>

static uintptr_t g_interrupt = 0;

static int sys_posix_descriptor(const sys_stream stream)
{
	switch (stream)
	{
	case SYS_STREAM_IN: return 0;
	case SYS_STREAM_OUT: return 1;
	case SYS_STREAM_ERR: return 2;
	}
	return -1;
}

bool sys_stream_is_terminal(const sys_stream stream)
{
	const int descriptor = sys_posix_descriptor(stream);
	return descriptor >= 0 && isatty(descriptor) == 1;
}

// Records a status and the words for it in error, which may be null. words is NUL-terminated and is cut to fit.
static dd_status sys_posix_stream_fail(dd_error* error, dd_status status, const char* words)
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
		return sys_posix_stream_fail(error, DD_INVALID_ARGUMENT, "standard input is not written");
	}
	if (bytes.len == 0)
	{
		return DD_OK;
	}
	const int descriptor = sys_posix_descriptor(stream);
	const size_t largest = (size_t)INT32_MAX;

	size_t done = 0;
	while (done < bytes.len)
	{
		const size_t left = bytes.len - done;
		const ssize_t put = write(descriptor, bytes.p + done, left > largest ? largest : left);
		if (put < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			if (errno == EBADF)
			{
				return sys_posix_stream_fail(error, DD_NOT_FOUND, "the process has no such standard stream");
			}
			dd_error se;
			const dd_status status = sys_posix_fail(&se, errno);
			return sys_posix_stream_fail(error, (dd_status)status, se.text);
		}
		if (put == 0)
		{
			return sys_posix_stream_fail(error, DD_IO, "the stream took no bytes");
		}
		done += (size_t)put;
	}
	return DD_OK;
}

dd_status sys_console_write_text(const sys_stream stream, const dd_string text, dd_error* error)
{
	return sys_stream_write(stream, dd_string_bytes(text), error);
}

dd_status sys_console_use_utf8(dd_error* error)
{
	(void)error;
	return DD_OK;
}

void sys_console_restore(void)
{
}

dd_status sys_console_read_line(const dd_slice_u8 storage, dd_string* line, bool* got, dd_error* error)
{
	*got = false;
	// One byte at a time, so that nothing past the line is taken from the input.
	size_t length = 0;
	bool any = false;
	for (;;)
	{
		uint8_t byte = 0;
		const ssize_t read_bytes = read(0, &byte, 1);
		if (read_bytes < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			return sys_posix_fail(error, errno);
		}
		if (read_bytes == 0)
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

static void sys_posix_interrupt(const int signal_number)
{
	const sys_interrupt_fn fn = (sys_interrupt_fn)sys_atomic_load_uptr(&g_interrupt);
	if (fn != NULL && fn())
	{
		return;
	}
	// The routine declined: the process ends as it would have without one.
	struct sigaction fallback;
	memset(&fallback, 0, sizeof fallback);
	fallback.sa_handler = SIG_DFL;
	sigemptyset(&fallback.sa_mask);
	(void)sigaction(signal_number, &fallback, NULL);
	(void)raise(signal_number);
}

dd_status sys_interrupt_handler(const sys_interrupt_fn fn, dd_error* error)
{
	(void)sys_atomic_exchange_uptr(&g_interrupt, (uintptr_t)fn);
	struct sigaction action;
	memset(&action, 0, sizeof action);
	action.sa_handler = fn == NULL ? SIG_DFL : sys_posix_interrupt;
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGINT, &action, NULL) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}
