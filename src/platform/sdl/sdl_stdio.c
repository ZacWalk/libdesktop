// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the agent's pipes over POSIX. The process's standard input and output are claimed for the protocol: the
// client's lines come through a pipe the platform's reader thread blocks on - fed by a helper of this file's that polls
// the real standard input, so that releasing the claim can end a read that is waiting - and the protocol is written to
// a duplicate of the real standard output, while whatever else prints goes to standard error. It is fenced: it calls
// the system.

/* Under -std=c17 the headers hide what POSIX 2008 and the systems add - F_DUPFD_CLOEXEC, O_CLOEXEC - unless asked, as
   sys's do. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if !defined(_GNU_SOURCE) && !defined(_DARWIN_C_SOURCE) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "sdl_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum
{
	/* What the helper moves at a time: a write of this many bytes to a pipe that polls writable never blocks, on any
	   system (POSIX guarantees 512). */
	STDIO_CHUNK = 512
};

typedef struct stdio_state
{
	bool claimed;
	int input;       /* a duplicate of the real standard input, read by the helper; -1 for a tool that reads nothing */
	int pipe_read;   /* what the platform's reader gets: closed by the platform once it has the claim's end */
	int pipe_write;  /* the helper's end, closed by the helper when the input ends */
	int cancel_read; /* the helper polls it: a byte written to cancel_write ends it */
	int cancel_write;
	int saved_output; /* the real standard output, put back at release */
	/* The descriptor of /dev/null, for a standard error the process had none of: closed at release; -1 for none. */
	int error_fd;
	bool helper_started;
	sys_thread helper;
} stdio_state;

static stdio_state agent_stdio;

static void close_fd(int* fd)
{
	if (*fd >= 0)
	{
		(void)close(*fd);
	}
	*fd = -1;
}

static bool is_open(int fd)
{
	return fcntl(fd, F_GETFD) >= 0;
}

/* A duplicate of fd that no exec keeps and that is not one of the standard three, so that closing a standard one never
   closes it. */
static int duplicate(int fd)
{
	return fcntl(fd, F_DUPFD_CLOEXEC, 3);
}

static void helper_main(void* ctx)
{
	(void)ctx;
	stdio_state* s = &agent_stdio;
	uint8_t chunk[STDIO_CHUNK];
	for (;;)
	{
		struct pollfd wait[2];
		wait[0].fd = s->input;
		wait[0].events = POLLIN;
		wait[0].revents = 0;
		wait[1].fd = s->cancel_read;
		wait[1].events = POLLIN;
		wait[1].revents = 0;
		if (poll(wait, 2, -1) < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			break;
		}
		if (wait[1].revents != 0)
		{
			break;
		}
		if (wait[0].revents == 0)
		{
			continue;
		}
		const ssize_t got = read(s->input, chunk, sizeof chunk);
		if (got < 0)
		{
			if (errno == EINTR || errno == EAGAIN)
			{
				continue;
			}
			break;
		}
		if (got == 0)
		{
			break;
		}
		/* The pipe takes it whole once it polls writable; a reader that has gone, or a release, ends the helper. */
		bool ended = false;
		size_t put = 0;
		while (put < (size_t)got && !ended)
		{
			struct pollfd room[2];
			room[0].fd = s->pipe_write;
			room[0].events = POLLOUT;
			room[0].revents = 0;
			room[1].fd = s->cancel_read;
			room[1].events = POLLIN;
			room[1].revents = 0;
			if (poll(room, 2, -1) < 0)
			{
				if (errno == EINTR)
				{
					continue;
				}
				ended = true;
				break;
			}
			if (room[1].revents != 0 || (room[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
			{
				ended = true;
				break;
			}
			const ssize_t wrote = write(s->pipe_write, chunk + put, (size_t)got - put);
			if (wrote < 0)
			{
				if (errno == EINTR || errno == EAGAIN)
				{
					continue;
				}
				ended = true;
				break;
			}
			put += (size_t)wrote;
		}
		if (ended)
		{
			break;
		}
	}
	/* The reader sees the end of its input. */
	close_fd(&s->pipe_write);
}

static void abandon(stdio_state* s, int out_dup)
{
	close_fd(&s->input);
	close_fd(&s->pipe_read);
	close_fd(&s->pipe_write);
	close_fd(&s->cancel_read);
	close_fd(&s->cancel_write);
	close_fd(&out_dup);
}

dd_status pf_native_stdio_claim(sys_file* in, sys_file* out)
{
	stdio_state* s = &agent_stdio;
	if (s->claimed)
	{
		return DD_EXISTS;
	}
	memset(s, 0, sizeof *s);
	s->input = s->pipe_read = s->pipe_write = s->cancel_read = s->cancel_write = -1;
	s->saved_output = -1;
	s->error_fd = -1;

	/* Without an input - a tool called once, which only writes - nothing is read, and a process with none is no worse
	   for it. */
	const bool reads = in != NULL;
	if ((reads && !is_open(STDIN_FILENO)) || !is_open(STDOUT_FILENO))
	{
		return DD_IO;
	}
	int out_dup = duplicate(STDOUT_FILENO);
	if (out_dup < 0)
	{
		return DD_IO;
	}
	if (reads)
	{
		int pipe_ends[2];
		int cancel_ends[2];
		s->input = duplicate(STDIN_FILENO);
		if (s->input < 0 || pipe(pipe_ends) != 0)
		{
			abandon(s, out_dup);
			return DD_IO;
		}
		s->pipe_read = pipe_ends[0];
		s->pipe_write = pipe_ends[1];
		(void)fcntl(s->pipe_read, F_SETFD, FD_CLOEXEC);
		(void)fcntl(s->pipe_write, F_SETFD, FD_CLOEXEC);
		if (pipe(cancel_ends) != 0)
		{
			abandon(s, out_dup);
			return DD_IO;
		}
		s->cancel_read = cancel_ends[0];
		s->cancel_write = cancel_ends[1];
		(void)fcntl(s->cancel_read, F_SETFD, FD_CLOEXEC);
		(void)fcntl(s->cancel_write, F_SETFD, FD_CLOEXEC);
		if (sys_thread_start(&s->helper, helper_main, NULL, NULL) != DD_OK)
		{
			abandon(s, out_dup);
			return DD_IO;
		}
		s->helper_started = true;
	}

	/* Only the protocol reaches the client's end of standard output: what else writes there - the C runtime's stream,
	   and the descriptor - goes to standard error from now on, or nowhere where there is none. */
	if (!is_open(STDERR_FILENO))
	{
		const int none = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (none >= 0)
		{
			s->error_fd = none;
			/* open gave the lowest descriptor there was: standard error's own where it had nothing below it to give. */
			if (none != STDERR_FILENO)
			{
				const int placed = dup2(none, STDERR_FILENO);
				if (placed >= 0)
				{
					(void)close(none);
					s->error_fd = placed;
				}
			}
		}
	}
	(void)fflush(stdout);
	s->saved_output = duplicate(STDOUT_FILENO);
	(void)dup2(STDERR_FILENO, STDOUT_FILENO);
	(void)setvbuf(stdout, NULL, _IONBF, 0);

	s->claimed = true;
	if (in != NULL)
	{
		in->native = (uintptr_t)s->pipe_read + 1;
	}
	out->native = (uintptr_t)out_dup + 1;
	return DD_OK;
}

void pf_native_stdio_release(void)
{
	stdio_state* s = &agent_stdio;
	if (!s->claimed)
	{
		return;
	}
	/* A read that is waiting ends: the helper is told to, and closes the end the platform's reader is blocked on. */
	if (s->helper_started)
	{
		const uint8_t byte = 1;
		(void)!write(s->cancel_write, &byte, 1);
		sys_thread_join(&s->helper);
	}
	close_fd(&s->input);
	close_fd(&s->cancel_read);
	close_fd(&s->cancel_write);
	/* The pipe's read end is the platform's now, which closes it with the claim's other end. */
	close_fd(&s->pipe_write);
	/* Standard output is the process's again. */
	(void)fflush(stdout);
	if (s->saved_output >= 0)
	{
		(void)dup2(s->saved_output, STDOUT_FILENO);
		close_fd(&s->saved_output);
	}
	close_fd(&s->error_fd);
	memset(s, 0, sizeof *s);
	s->input = s->pipe_read = s->pipe_write = s->cancel_read = s->cancel_write = -1;
	s->saved_output = -1;
	s->error_fd = -1;
}
