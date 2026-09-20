// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: POSIX child processes - a program started with posix_spawnp, its standard streams inherited, piped or sent to
// the null device through the child's ends of the pipes, and the wait for and kill of the process.

#include "sys_posix.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/process.h"

#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

// Whether posix_spawn can start the child in another folder.
#if defined(__APPLE__)
#define SYS_POSIX_SPAWN_CHDIR 1
#elif defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 29)
#define SYS_POSIX_SPAWN_CHDIR 1
#endif
#endif

// Whether posix_spawn can close, at the start, every descriptor a child inherits but its three streams.
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 34)
#define SYS_POSIX_CLOSE_FROM 1
#endif
#endif

// The most reads one wait takes, a process to watch among them taking one of the 64 places.
enum
{
	SYS_POSIX_MAX_WAIT = 64
};

// How often a wait that watches a process looks at it, in milliseconds.
enum
{
	SYS_POSIX_WATCH_SLICE_MS = 20
};

// The most one pipe transfer moves, so a length always fits the system's signed size type.
enum
{
	SYS_POSIX_PIPE_CHUNK = 0x10000000
};

// A UTF-8 text as a NUL-terminated C string in scratch memory. A text holding a NUL is invalid.
static dd_status sys_posix_arena_cstr(dd_arena* arena, const dd_string text, char** out)
{
	*out = NULL;
	if (text.len != 0 && memchr(text.p, 0, text.len) != NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	char* copy = dd_arena_array(arena, text.len + 1, 1, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (text.len != 0)
	{
		memcpy(copy, text.p, text.len);
	}
	copy[text.len] = 0;
	*out = copy;
	return DD_OK;
}

// A pipe whose ends are both closed on exec, so that no other child inherits them.
static int sys_posix_pipe(int fds[2])
{
#if defined(__linux__)
	return pipe2(fds, O_CLOEXEC);
#else
	if (pipe(fds) != 0)
	{
		return -1;
	}
	(void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	return 0;
#endif
}

dd_status sys_process_spawn(const sys_process_options options, dd_arena* scratch, sys_process* out, dd_error* error)
{
	if (options.argv.p == NULL || options.argv.len == 0)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (options.raw_arguments.len != 0)
	{
		(void)dd_fail(error, DD_UNSUPPORTED, dd_string_make(NULL, 0));
		return DD_UNSUPPORTED;
	}

	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	dd_arena* arena = scratch;
	const dd_arena_mark mark = dd_arena_save(arena);

	dd_status status = DD_OK;
	const size_t argc = options.argv.len;
	char** argv = dd_arena_array(arena, argc + 1, sizeof(char*), _Alignof(char*));
	if (argv == NULL)
	{
		status = DD_NO_MEMORY;
	}
	for (size_t i = 0; status == DD_OK && i < argc; ++i)
	{
		status = sys_posix_arena_cstr(arena, options.argv.p[i], &argv[i]);
	}
	if (status == DD_OK)
	{
		argv[argc] = NULL;
	}

	// The child inherits this process's environment unless it is given its own.
	char** envp = sys_posix_environ();
	if (status == DD_OK && options.environment.len != 0)
	{
		const size_t count = options.environment.len;
		envp = dd_arena_array(arena, count + 1, sizeof(char*), _Alignof(char*));
		if (envp == NULL)
		{
			status = DD_NO_MEMORY;
		}
		for (size_t i = 0; status == DD_OK && i < count; ++i)
		{
			status = sys_posix_arena_cstr(arena, options.environment.p[i], &envp[i]);
		}
		if (status == DD_OK)
		{
			envp[count] = NULL;
		}
	}

	sys_posix_path cwd;
	if (status == DD_OK && options.working_dir.len != 0)
	{
		status = sys_posix_path_make(options.working_dir, &cwd, error);
	}

	// The child's end of each stream it is given, and our own end of each pipe.
	int child[3] = {-1, -1, -1};
	int parent[3] = {-1, -1, -1};
	const sys_stdio modes[3] = {options.in, options.out, options.err};
	posix_spawn_file_actions_t actions;
	bool actions_made = false;
	if (status == DD_OK && posix_spawn_file_actions_init(&actions) == 0)
	{
		actions_made = true;
	}
	else if (status == DD_OK)
	{
		status = DD_NO_MEMORY;
	}
	posix_spawnattr_t attributes;
	bool attributes_made = false;
	if (status == DD_OK && posix_spawnattr_init(&attributes) == 0)
	{
		attributes_made = true;
	}
	else if (status == DD_OK)
	{
		status = DD_NO_MEMORY;
	}
	if (status == DD_OK)
	{
		// The child gets none of our descriptors but the ones it is given, where the system can close the rest; a tree's
		// program leads a process group of its own, which sys_process_kill ends whole.
		int32_t flags = 0;
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
		flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
		if (options.kill_tree)
		{
			flags |= POSIX_SPAWN_SETPGROUP;
		}
		if (posix_spawnattr_setflags(&attributes, (short)flags) != 0 ||
		    (options.kill_tree && posix_spawnattr_setpgroup(&attributes, 0) != 0))
		{
			status = DD_NO_MEMORY;
		}
	}

	for (size_t i = 0; status == DD_OK && i < 3; ++i)
	{
		switch (modes[i])
		{
		case SYS_STDIO_INHERIT: break;
		case SYS_STDIO_PIPE:
		{
			int fds[2];
			if (sys_posix_pipe(fds) != 0)
			{
				status = sys_posix_fail(error, errno);
				break;
			}
			// The child reads standard input and writes the other two, so the pipe's ends are opposite.
			child[i] = i == 0 ? fds[0] : fds[1];
			parent[i] = i == 0 ? fds[1] : fds[0];
#if defined(__APPLE__)
			// Darwin sends SIGPIPE to the process, not necessarily the thread blocking it.
			if (i == 0 && fcntl(parent[i], F_SETNOSIGPIPE, 1) == -1)
			{
				status = sys_posix_fail(error, errno);
			}
#endif
			break;
		}
		case SYS_STDIO_NULL:
			child[i] = open("/dev/null", (i == 0 ? O_RDONLY : O_WRONLY) | O_CLOEXEC);
			if (child[i] < 0)
			{
				status = sys_posix_fail(error, errno);
			}
			break;
		}
	}

	for (size_t i = 0; status == DD_OK && i < 3; ++i)
	{
		if (child[i] >= 0 && posix_spawn_file_actions_adddup2(&actions, child[i], (int)i) != 0)
		{
			status = DD_NO_MEMORY;
		}
	}
	if (status == DD_OK && options.working_dir.len != 0)
	{
#if defined(SYS_POSIX_SPAWN_CHDIR)
		if (posix_spawn_file_actions_addchdir_np(&actions, cwd.text) != 0)
		{
			status = DD_NO_MEMORY;
		}
#else
		(void)dd_fail(error, DD_UNSUPPORTED, dd_string_make(NULL, 0));
		status = DD_UNSUPPORTED;
#endif
	}

	pid_t pid = 0;
#if defined(SYS_POSIX_CLOSE_FROM)
	// After the streams are in place, so that the descriptors they were copied from are closed with the rest.
	if (status == DD_OK && actions_made && posix_spawn_file_actions_addclosefrom_np(&actions, 3) != 0)
	{
		status = DD_NO_MEMORY;
	}
#endif
	if (status == DD_OK)
	{
		const int code = posix_spawnp(&pid, argv[0], actions_made ? &actions : NULL,
		                              attributes_made ? &attributes : NULL, argv, envp);
		if (code != 0)
		{
			status = sys_posix_fail(error, code);
		}
	}

	if (attributes_made)
	{
		(void)posix_spawnattr_destroy(&attributes);
	}
	if (actions_made)
	{
		(void)posix_spawn_file_actions_destroy(&actions);
	}
	// The child has its own copies of its ends now, so ours are released whether or not it started.
	for (size_t i = 0; i < 3; ++i)
	{
		if (child[i] >= 0)
		{
			(void)close(child[i]);
		}
	}

	if (status == DD_OK)
	{
		memset(out, 0, sizeof *out);
		out->id = (uint32_t)pid;
		out->tree = options.kill_tree;
		if (modes[0] == SYS_STDIO_PIPE)
		{
			out->in.native = (uintptr_t)parent[0] + 1;
		}
		if (modes[1] == SYS_STDIO_PIPE)
		{
			out->out.native = (uintptr_t)parent[1] + 1;
		}
		if (modes[2] == SYS_STDIO_PIPE)
		{
			out->err.native = (uintptr_t)parent[2] + 1;
		}
	}
	else
	{
		for (size_t i = 0; i < 3; ++i)
		{
			if (parent[i] >= 0)
			{
				(void)close(parent[i]);
			}
		}
	}

	dd_arena_restore(arena, mark);
	return status;
}

// Records how a process ended, as sys_process_wait defines it: a process killed by a signal reports 128 plus the signal.
static void sys_posix_record(sys_process* process, int status)
{
	process->finished = true;
	process->signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
	if (WIFEXITED(status))
	{
		process->exit_code = (uint32_t)WEXITSTATUS(status);
	}
	else if (WIFSIGNALED(status))
	{
		process->exit_code = 128u + (uint32_t)process->signal;
	}
	else
	{
		process->exit_code = 0;
	}
}

// Looks at a process without waiting for it: when it has ended, it is recorded as ended. *ended says whether it has.
static dd_status sys_posix_poll_exit(sys_process* process, bool* ended, dd_error* error)
{
	int status = 0;
	pid_t got;
	do
	{
		got = waitpid((pid_t)process->id, &status, WNOHANG);
	} while (got < 0 && errno == EINTR);
	*ended = got == (pid_t)process->id;
	if (got < 0)
	{
		return sys_posix_fail(error, errno);
	}
	if (*ended)
	{
		sys_posix_record(process, status);
	}
	return DD_OK;
}

dd_status sys_process_wait(sys_process* process, const uint32_t timeout_ms, uint32_t* exit_code, dd_error* error)
{
	if (!process->finished)
	{
		if (process->id == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		const pid_t pid = (pid_t)process->id;
		int status = 0;
		if (timeout_ms == SYS_WAIT_INFINITE)
		{
			pid_t got;
			do
			{
				got = waitpid(pid, &status, 0);
			} while (got < 0 && errno == EINTR);
			if (got < 0)
			{
				return sys_posix_fail(error, errno);
			}
		}
		else
		{
			const uint64_t until = sys_monotonic_ns() + (uint64_t)timeout_ms * 1000000u;
			int64_t pause_ns = INT64_C(50000);
			for (;;)
			{
				const pid_t got = waitpid(pid, &status, WNOHANG);
				if (got == pid)
				{
					break;
				}
				if (got < 0 && errno != EINTR)
				{
					return sys_posix_fail(error, errno);
				}
				if (sys_monotonic_ns() >= until)
				{
					return DD_TIMEOUT;
				}
				struct timespec pause;
				pause.tv_sec = 0;
				pause.tv_nsec = pause_ns;
				(void)nanosleep(&pause, NULL);
				if (pause_ns < INT64_C(5000000))
				{
					pause_ns *= 2;
				}
			}
		}
		sys_posix_record(process, status);
	}
	if (exit_code != NULL)
	{
		*exit_code = process->exit_code;
	}
	return DD_OK;
}

dd_status sys_process_kill(sys_process* process, dd_error* error)
{
	if (process->finished || process->id == 0)
	{
		return DD_OK;
	}
	// A tree is signalled as a whole, through its process group, whose id is the leader's.
	const pid_t target = process->tree ? -(pid_t)process->id : (pid_t)process->id;
	// A process that has just ended refuses the signal (ESRCH); that is the outcome asked for.
	if (kill(target, SIGKILL) != 0 && errno != ESRCH)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

void sys_process_close(sys_process* process)
{
	sys_file_close(&process->in);
	sys_file_close(&process->out);
	sys_file_close(&process->err);
	memset(process, 0, sizeof *process);
}

dd_status sys_pipe_read(const sys_file* pipe, dd_slice_u8 out, size_t* done, dd_error* error)
{
	*done = 0;
	if (pipe->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (out.len == 0)
	{
		return DD_OK;
	}
	const size_t want = out.len > SYS_POSIX_PIPE_CHUNK ? SYS_POSIX_PIPE_CHUNK : out.len;
	ssize_t got;
	do
	{
		got = read((int)(pipe->native - 1), out.p, want);
	} while (got < 0 && errno == EINTR);
	if (got < 0)
	{
		return sys_posix_fail(error, errno);
	}
	*done = (size_t)got;
	return DD_OK;
}

// Holds SIGPIPE back on this thread, so a write to a pipe nobody reads fails with EPIPE instead of ending the process;
// whether it was held.
static bool sys_posix_hold_sigpipe(sigset_t* previous)
{
	sigset_t pipe_only;
	sigemptyset(&pipe_only);
	sigaddset(&pipe_only, SIGPIPE);
	return pthread_sigmask(SIG_BLOCK, &pipe_only, previous) == 0;
}

// Undoes sys_posix_hold_sigpipe. A write that met a closed reader left SIGPIPE pending for this thread; it is taken here,
// not delivered.
static void sys_posix_release_sigpipe(const bool held, const sigset_t* previous)
{
	if (held)
	{
		sigset_t pipe_only;
		sigset_t pending;
		int taken = 0;
		sigemptyset(&pipe_only);
		sigaddset(&pipe_only, SIGPIPE);
		if (sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1)
		{
			(void)sigwait(&pipe_only, &taken);
		}
		(void)pthread_sigmask(SIG_SETMASK, previous, NULL);
	}
}

// Writes all of data, with SIGPIPE held back on this thread: a pipe nobody reads fails the write with EPIPE, which the
// caller hears as an error.
static dd_status sys_posix_write_all(const int fd, const uint8_t* data, const size_t len, size_t* done, dd_error* error)
{
	sigset_t previous;
	const bool held = sys_posix_hold_sigpipe(&previous);

	dd_status status = DD_OK;
	size_t total = 0;
	while (total < len)
	{
		const size_t want = (len - total) > SYS_POSIX_PIPE_CHUNK ? SYS_POSIX_PIPE_CHUNK : len - total;
		const ssize_t put = write(fd, data + total, want);
		if (put < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			status = sys_posix_fail(error, errno);
			break;
		}
		if (put == 0)
		{
			status = DD_IO;
			break;
		}
		total += (size_t)put;
	}
	*done = total;
	sys_posix_release_sigpipe(held, &previous);
	return status;
}

dd_status sys_pipe_write(const sys_file* pipe, dd_view_u8 data, size_t* done, dd_error* error)
{
	*done = 0;
	if (pipe->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	return sys_posix_write_all((int)(pipe->native - 1), data.p, data.len, done, error);
}

// The pipe is made non-blocking, so a reader that never reads holds the writer only for one poll before *stop is looked
// at again: closing a descriptor from another thread would not end a write already waiting on it.
void sys_pipe_feed(const sys_file* pipe, dd_view_u8 data, const uint32_t* stop)
{
	if (pipe->native == 0)
	{
		return;
	}
	const int fd = (int)(pipe->native - 1);
	const int flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0)
	{
		return;
	}
	sigset_t previous;
	const bool held = sys_posix_hold_sigpipe(&previous);
	size_t total = 0;
	while (total < data.len && sys_atomic_load_u32(stop) == 0)
	{
		const size_t want = (data.len - total) > SYS_POSIX_PIPE_CHUNK ? SYS_POSIX_PIPE_CHUNK : data.len - total;
		const ssize_t put = write(fd, data.p + total, want);
		if (put > 0)
		{
			total += (size_t)put;
			continue;
		}
		if (put < 0 && errno == EINTR)
		{
			continue;
		}
		if (put < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		{
			struct pollfd one;
			one.fd = fd;
			one.events = POLLOUT;
			one.revents = 0;
			(void)poll(&one, 1, SYS_POSIX_WATCH_SLICE_MS);
			continue;
		}
		break;
	}
	sys_posix_release_sigpipe(held, &previous);
}

void sys_pipe_feed_wake(const sys_thread* writer)
{
	// The writer polls and looks at its stop between polls, so there is nothing to wake.
	(void)writer;
}

static int sys_posix_read_fd(const sys_read* reader)
{
	return (int)(reader->pipe.native - 1);
}

// Reads what the pipe holds now into the read's buffer, retrying an interrupted call. Negative when nothing was read, with
// errno set.
static ssize_t sys_posix_read_now(sys_read* reader)
{
	const size_t want = reader->buffer.len > SYS_POSIX_PIPE_CHUNK ? SYS_POSIX_PIPE_CHUNK : reader->buffer.len;
	ssize_t got;
	do
	{
		got = read(sys_posix_read_fd(reader), reader->buffer.p, want);
	} while (got < 0 && errno == EINTR);
	return got;
}

dd_status sys_read_init(sys_read* reader, const sys_file* pipe, dd_slice_u8 buffer, dd_error* error)
{
	memset(reader, 0, sizeof *reader);
	if (pipe->native == 0 || buffer.p == NULL || buffer.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const int fd = (int)(pipe->native - 1);
	const int flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	reader->pipe = *pipe;
	reader->buffer = buffer;
	return DD_OK;
}

void sys_read_destroy(sys_read* reader)
{
	memset(reader, 0, sizeof *reader);
}

dd_status sys_read_start(sys_read* reader, dd_error* error)
{
	reader->done = 0;
	reader->pending = false;
	if (reader->pipe.native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const ssize_t got = sys_posix_read_now(reader);
	if (got >= 0)
	{
		reader->done = (size_t)got;
		return DD_OK;
	}
	if (errno == EAGAIN || errno == EWOULDBLOCK)
	{
		reader->pending = true;
		return DD_OK;
	}
	return sys_posix_fail(error, errno);
}

int sys_posix_poll_ms(const uint64_t left)
{
	return left > INT_MAX ? INT_MAX : (int)left;
}

dd_status sys_read_wait(sys_read_list list, sys_process* watched, uint32_t timeout_ms, size_t* index, dd_error* error)
{
	sys_read* const* reads = list.p;
	const size_t count = list.len;
	*index = count;
	const bool watching = watched != NULL && !watched->finished && watched->id != 0;
	if (count + (watching ? 1 : 0) > SYS_POSIX_MAX_WAIT)
	{
		return DD_LIMIT;
	}

	struct pollfd fds[SYS_POSIX_MAX_WAIT];
	size_t slots[SYS_POSIX_MAX_WAIT];
	nfds_t waiting = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (!reads[i]->pending)
		{
			continue;
		}
		fds[waiting].fd = sys_posix_read_fd(reads[i]);
		fds[waiting].events = POLLIN;
		fds[waiting].revents = 0;
		slots[waiting++] = i;
	}
	if (waiting == 0 && !watching)
	{
		return DD_INVALID_ARGUMENT;
	}

	// A watched process has no descriptor to poll, so the wait is in slices, each of which looks at it.
	const bool forever = timeout_ms == SYS_WAIT_INFINITE;
	const uint64_t until = sys_monotonic_ns() + (uint64_t)timeout_ms * 1000000u;
	for (;;)
	{
		int slice = -1;
		if (!forever)
		{
			const uint64_t now = sys_monotonic_ns();
			const uint64_t left = now < until ? (until - now + 999999u) / 1000000u : 0;
			slice = watching && left > SYS_POSIX_WATCH_SLICE_MS ? SYS_POSIX_WATCH_SLICE_MS : sys_posix_poll_ms(left);
		}
		else if (watching)
		{
			slice = SYS_POSIX_WATCH_SLICE_MS;
		}
		if (poll(fds, waiting, slice) < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			return sys_posix_fail(error, errno);
		}
		// A ready read is reported before a process that has ended, as the Windows wait does.
		for (nfds_t k = 0; k < waiting; ++k)
		{
			if (fds[k].revents == 0)
			{
				continue;
			}
			*index = slots[k];
			return DD_OK;
		}
		if (watching)
		{
			bool ended = false;
			const dd_status status = sys_posix_poll_exit(watched, &ended, error);
			if (status != DD_OK)
			{
				return status;
			}
			if (ended)
			{
				*index = count;
				return DD_OK;
			}
		}
		if (!forever && sys_monotonic_ns() >= until)
		{
			return DD_TIMEOUT;
		}
	}
}

dd_status sys_read_finish(sys_read* reader, dd_error* error)
{
	if (!reader->pending)
	{
		return DD_OK;
	}
	const ssize_t got = sys_posix_read_now(reader);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
	{
		return DD_TIMEOUT;
	}
	reader->pending = false;
	reader->done = 0;
	if (got < 0)
	{
		return sys_posix_fail(error, errno);
	}
	reader->done = (size_t)got;
	return DD_OK;
}

dd_status sys_read_cancel(sys_read* reader, dd_error* error)
{
	// Nothing is in flight in the system: a pending read is only a read the pipe had nothing for.
	(void)error;
	if (reader->pending)
	{
		reader->pending = false;
		reader->done = 0;
	}
	return DD_OK;
}
