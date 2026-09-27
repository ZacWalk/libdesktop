// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: handing things to the system on POSIX (launch.h). A file, folder or address goes to the desktop's handler by its
// file URL or as it is - xdg-open on Linux, open on macOS - and a program starts with its arguments as they are, no shell
// reading them. A program is started as a child in a session of its own and is not waited for: one that has ended is
// reaped when the next is started.

#include "app_posix.h"
#include "libdesktop/sys/launch.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

// Whether posix_spawn can start the program in another folder: macOS 10.15 and glibc 2.29 name the call.
#if defined(__APPLE__)
#define SYS_APP_POSIX_CHDIR 1
#elif defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 29)
#define SYS_APP_POSIX_CHDIR 1
#endif
#endif

// Whether posix_spawn can close, at the start, every descriptor a child inherits but its three streams: glibc 2.34 names the
// call. macOS does the same with POSIX_SPAWN_CLOEXEC_DEFAULT, where the header has it.
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 34)
#define SYS_APP_POSIX_CLOSE_FROM 1
#endif
#endif

enum
{
	SYS_APP_POSIX_STARTED = 64
};

// The programs started and not yet reaped. Each is asked for by its own id, never with waitpid(-1), which would take the
// exit codes of the children sys_process waits for. Past the table's end the oldest is forgotten.
static sys_mutex started_lock;
static pid_t started_ids[SYS_APP_POSIX_STARTED];
static size_t started_count;

static void reap_started(void)
{
	size_t kept = 0;
	sys_mutex_lock_exclusive(&started_lock);
	for (size_t i = 0; i < started_count; ++i)
	{
		int status = 0;
		if (waitpid(started_ids[i], &status, WNOHANG) == 0)
		{
			started_ids[kept++] = started_ids[i];
		}
	}
	started_count = kept;
	sys_mutex_unlock_exclusive(&started_lock);
}

static void note_started(pid_t program)
{
	sys_mutex_lock_exclusive(&started_lock);
	if (started_count == SYS_APP_POSIX_STARTED)
	{
		memmove(started_ids, started_ids + 1, (SYS_APP_POSIX_STARTED - 1) * sizeof started_ids[0]);
		--started_count;
	}
	started_ids[started_count++] = program;
	sys_mutex_unlock_exclusive(&started_lock);
}

static bool has_nul(dd_string text)
{
	return text.len != 0 && memchr(text.p, 0, text.len) != NULL;
}

// A NUL-terminated copy of text in arena; null when the arena cannot take it.
static char* arena_cstring(dd_arena* arena, dd_string text)
{
	char* copy = dd_arena_alloc_uninit(arena, text.len + 1, 1);
	if (copy == NULL)
	{
		return NULL;
	}
	if (text.len != 0)
	{
		memcpy(copy, text.p, text.len);
	}
	copy[text.len] = 0;
	return copy;
}

static bool is_ascii_letter(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_ascii_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

// The desktop's handler for files and addresses, as an argument vector holds it.
static char* opener_name(void)
{
#if defined(__APPLE__)
	static char name[] = "open";
#else
	static char name[] = "xdg-open";
#endif
	return name;
}

#if defined(POSIX_SPAWN_SETSID)

// The file actions and attributes of a detached start: its streams on the null device, its folder, no descriptor but its
// streams where the system can close the rest, a new session, and the signals reset to their defaults with an empty mask,
// which an application that ignores SIGPIPE would otherwise pass on. Returns the errno of the first call that fails, or 0.
static int configure_spawn(posix_spawn_file_actions_t* actions, posix_spawnattr_t* attributes, const char* folder)
{
	int code = posix_spawn_file_actions_addopen(actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
	if (code == 0)
	{
		code = posix_spawn_file_actions_addopen(actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	}
	if (code == 0)
	{
		code = posix_spawn_file_actions_addopen(actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
	}
#if defined(SYS_APP_POSIX_CLOSE_FROM)
	if (code == 0)
	{
		code = posix_spawn_file_actions_addclosefrom_np(actions, 3);
	}
#endif
#if defined(SYS_APP_POSIX_CHDIR)
	if (code == 0 && folder != NULL)
	{
		code = posix_spawn_file_actions_addchdir_np(actions, folder);
	}
#else
	(void)folder;
#endif

	sigset_t none;
	sigset_t all;
	(void)sigemptyset(&none);
	(void)sigfillset(&all);
	if (code == 0)
	{
		code = posix_spawnattr_setsigmask(attributes, &none);
	}
	if (code == 0)
	{
		code = posix_spawnattr_setsigdefault(attributes, &all);
	}
	int flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID;
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
	flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
	if (code == 0)
	{
		code = posix_spawnattr_setflags(attributes, (short)flags);
	}
	return code;
}

// Starts argv detached in folder (null for the caller's) directly via posix_spawnp with POSIX_SPAWN_SETSID, avoiding
// fork() in a multithreaded process.
static dd_status start_argv(char* const argv[], const char* folder, dd_error* error)
{
	posix_spawn_file_actions_t actions;
	posix_spawnattr_t attributes;
	int code = posix_spawn_file_actions_init(&actions);
	if (code != 0)
	{
		return app_posix_fail(code, error);
	}
	code = posix_spawnattr_init(&attributes);
	if (code != 0)
	{
		(void)posix_spawn_file_actions_destroy(&actions);
		return app_posix_fail(code, error);
	}
	code = configure_spawn(&actions, &attributes, folder);
	if (code == 0)
	{
		pid_t program = 0;
		code = posix_spawnp(&program, argv[0], &actions, &attributes, argv, sys_posix_environ());
		if (code == 0)
		{
			note_started(program);
		}
	}
	(void)posix_spawnattr_destroy(&attributes);
	(void)posix_spawn_file_actions_destroy(&actions);
	return code != 0 ? app_posix_fail(code, error) : DD_OK;
}

#else

// Resolves name against PATH before fork(), so the child only invokes async-signal-safe execve().
static bool resolve_program_path(const char* name, char* out, size_t cap)
{
	const size_t name_len = strlen(name);
	if (name_len == 0)
	{
		return false;
	}
	if (strchr(name, '/') != NULL)
	{
		if (name_len >= cap)
		{
			return false;
		}
		memcpy(out, name, name_len + 1);
		return true;
	}
	const char* path_env = getenv("PATH");
	if (path_env == NULL || path_env[0] == '\0')
	{
		path_env = "/bin:/usr/bin";
	}
	const char* cursor = path_env;
	for (;;)
	{
		const char* sep = strchr(cursor, ':');
		const size_t dir_len = sep != NULL ? (size_t)(sep - cursor) : strlen(cursor);
		const size_t need = (dir_len != 0 ? dir_len : 1) + 1 + name_len + 1;
		if (need <= cap)
		{
			size_t pos = 0;
			if (dir_len == 0)
			{
				out[pos++] = '.';
			}
			else
			{
				memcpy(out, cursor, dir_len);
				pos = dir_len;
			}
			if (out[pos - 1] != '/')
			{
				out[pos++] = '/';
			}
			memcpy(out + pos, name, name_len + 1);
			struct stat st;
			if (stat(out, &st) == 0 && S_ISREG(st.st_mode) && access(out, X_OK) == 0)
			{
				return true;
			}
		}
		if (sep == NULL)
		{
			return false;
		}
		cursor = sep + 1;
	}
}

// Fallback when POSIX_SPAWN_SETSID is unavailable: resolve the executable before fork() and call only
// async-signal-safe primitives (setsid, chdir, open, dup2, sigprocmask, sigaction, execve, _exit) in the child.
static dd_status start_argv(char* const argv[], const char* folder, dd_error* error)
{
	char exec_path[SYS_APP_POSIX_PATH_MAX];
	if (!resolve_program_path(argv[0], exec_path, sizeof exec_path))
	{
		return app_posix_fail(ENOENT, error);
	}
	char* const* envp = sys_posix_environ();
	int fds[2];
	if (app_posix_pipe(fds) != 0)
	{
		return app_posix_fail(errno, error);
	}

	const pid_t child = fork();
	if (child < 0)
	{
		const int code = errno;
		(void)close(fds[0]);
		(void)close(fds[1]);
		return app_posix_fail(code, error);
	}
	if (child == 0)
	{
		(void)close(fds[0]);
		(void)setsid();
		if (folder != NULL && chdir(folder) != 0)
		{
			const int code = errno;
			(void)write(fds[1], &code, sizeof code);
			_exit(1);
		}
		const int devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0)
		{
			(void)dup2(devnull, STDIN_FILENO);
			(void)dup2(devnull, STDOUT_FILENO);
			(void)dup2(devnull, STDERR_FILENO);
			if (devnull > STDERR_FILENO)
			{
				(void)close(devnull);
			}
		}
		sigset_t none;
		(void)sigemptyset(&none);
		(void)sigprocmask(SIG_SETMASK, &none, NULL);
		struct sigaction dfl;
		memset(&dfl, 0, sizeof dfl);
		dfl.sa_handler = SIG_DFL;
		(void)sigaction(SIGPIPE, &dfl, NULL);

		(void)execve(exec_path, argv, envp);
		const int code = errno;
		(void)write(fds[1], &code, sizeof code);
		_exit(1);
	}

	(void)close(fds[1]);
	int code = 0;
	ssize_t got = 0;
	do
	{
		got = read(fds[0], &code, sizeof code);
	} while (got < 0 && errno == EINTR);
	(void)close(fds[0]);

	if (got == (ssize_t)sizeof code)
	{
		int status = 0;
		while (waitpid(child, &status, 0) < 0 && errno == EINTR)
		{
		}
		return app_posix_fail(code, error);
	}
	note_started(child);
	return DD_OK;
}

#endif

dd_status app_posix_start(dd_string program, dd_view_string args, dd_string working_dir, dd_arena* scratch,
                          dd_error* error)
{
	dd_arena_mark mark;
	dd_status status = DD_OK;
	char** argv;
	const char* folder = NULL;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	if (program.len == 0 || has_nul(program) || has_nul(working_dir))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the program or its folder cannot be started"));
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 0; i < args.len; ++i)
	{
		if (!has_nul(args.p[i]))
		{
			continue;
		}
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("an argument holds a NUL, which no program can take"));
		return DD_INVALID_ARGUMENT;
	}
#if defined(POSIX_SPAWN_SETSID) && !defined(SYS_APP_POSIX_CHDIR)
	if (working_dir.len != 0)
	{
		(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("this C library cannot start a program in a folder"));
		return DD_UNSUPPORTED;
	}
#endif

	reap_started();

	// Everything the start passes is made here, before the fork, as C strings in scratch.
	mark = dd_arena_save(scratch);
	argv = (char**)dd_arena_array(scratch, args.len + 2, sizeof(char*), _Alignof(char*));
	if (argv == NULL)
	{
		status = DD_NO_MEMORY;
	}
	if (status == DD_OK)
	{
		argv[0] = arena_cstring(scratch, program);
		status = argv[0] != NULL ? DD_OK : DD_NO_MEMORY;
		for (size_t i = 0; status == DD_OK && i < args.len; ++i)
		{
			argv[i + 1] = arena_cstring(scratch, args.p[i]);
			if (argv[i + 1] == NULL)
			{
				status = DD_NO_MEMORY;
			}
		}
		argv[args.len + 1] = NULL;
	}
	if (status == DD_OK && working_dir.len != 0)
	{
		folder = arena_cstring(scratch, working_dir);
		if (folder == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	if (status == DD_NO_MEMORY)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the program's arguments do not fit in scratch"));
	}
	if (status == DD_OK)
	{
		status = start_argv(argv, folder, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// Hands target, a NUL-terminated file URL or address, to the desktop's handler (xdg-open, open) as its one argument, so a
// name that begins with a dash is not read as one of its options.
static dd_status start_opener(char* target, dd_error* error)
{
	char* argv[3];
	argv[0] = opener_name();
	argv[1] = target;
	argv[2] = NULL;
	return start_argv(argv, NULL, error);
}

// Writes a file URL for an absolute path, with every byte that is not unreserved in RFC 3986 or a separator percent-encoded,
// so a name with a space, a hash or a percent sign reaches the handler as it is.
static dd_status file_url(dd_string absolute, dd_slice_u8 storage, dd_string* url)
{
	static const char hex[] = "0123456789ABCDEF";
	ld_string_buf out = ld_string_buf_make(storage);
	ld_string_buf_add(&out, dd_string_cstr("file://"));
	for (size_t i = 0; i < absolute.len; ++i)
	{
		const uint8_t c = absolute.p[i];
		const bool plain = is_ascii_letter(c) || is_ascii_digit(c) || c == '-' || c == '.' || c == '_' || c == '~' ||
		                   c == '/';
		if (plain)
		{
			ld_string_buf_add(&out, ld_string_make(&absolute.p[i], 1));
			continue;
		}
		const uint8_t escaped[3] = {'%', (uint8_t)hex[c >> 4], (uint8_t)hex[c & 15]};
		ld_string_buf_add(&out, ld_string_make(escaped, sizeof escaped));
	}
	if (out.truncated)
	{
		return DD_TOO_SMALL;
	}
	*url = ld_string_buf_text(&out);
	return DD_OK;
}

dd_status app_posix_open_file(dd_string path, dd_error* error)
{
	uint8_t absolute_text[SYS_APP_POSIX_PATH_MAX];
	dd_string absolute = {NULL, 0};
	dd_status status = app_posix_absolute(path, (dd_slice_u8){absolute_text, sizeof absolute_text}, &absolute, error);
	if (status != DD_OK)
	{
		return status;
	}

	// The URL takes up to three bytes for each of the path's: a path whose URL is longer than this is refused, which keeps
	// the frame within its bound beside the absolute path.
	uint8_t url_text[SYS_APP_POSIX_PATH_MAX * 2 + 16];
	dd_string url = {NULL, 0};
	status = file_url(absolute, (dd_slice_u8){url_text, sizeof url_text - 1}, &url);
	if (status != DD_OK)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the path is too long to open"));
		return DD_INVALID_ARGUMENT;
	}
	url_text[url.len] = 0;
	return start_opener((char*)url_text, error);
}

dd_status sys_open_path(dd_string path, dd_error* error)
{
	if (path.len == 0 || has_nul(path))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the path cannot be opened"));
		return DD_INVALID_ARGUMENT;
	}

	// The item must be there, since the handler would otherwise open nothing and say nothing of it.
	uint8_t text[SYS_APP_POSIX_PATH_MAX];
	const char* c = NULL;
	const dd_status status = app_posix_cstring(path, (dd_slice_u8){text, sizeof text}, &c);
	if (status != DD_OK)
	{
		(void)dd_fail(error, status, dd_string_cstr("the path is too long to open"));
		return status;
	}
	struct stat info;
	if (stat(c, &info) != 0)
	{
		return app_posix_fail(errno, error);
	}
	return app_posix_open_file(path, error);
}

dd_status sys_open_url(dd_string url, dd_error* error)
{
	// An address opens with a scheme of two letters or more, so that a path is not taken for one: a letter, then letters,
	// digits, '+', '-' or '.', up to a colon.
	size_t colon = 0;
	while (colon < url.len && url.p[colon] != ':')
	{
		++colon;
	}
	bool scheme = colon >= 2 && colon < url.len && is_ascii_letter(url.p[0]);
	for (size_t i = 1; scheme && i < colon; ++i)
	{
		const uint8_t c = url.p[i];
		scheme = is_ascii_letter(c) || is_ascii_digit(c) || c == '+' || c == '-' || c == '.';
	}
	if (!scheme || has_nul(url))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the address has no scheme"));
		return DD_INVALID_ARGUMENT;
	}

	// The address is copied with its terminator; one too long for the handler's command line is refused.
	char target[SYS_APP_POSIX_PATH_MAX * 3 + 16];
	if (url.len >= sizeof target)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the address is too long to open"));
		return DD_INVALID_ARGUMENT;
	}
	memcpy(target, url.p, url.len);
	target[url.len] = 0;
	return start_opener(target, error);
}

dd_status sys_reveal_path(dd_string path, dd_error* error)
{
	if (path.len == 0 || has_nul(path))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the path cannot be revealed"));
		return DD_INVALID_ARGUMENT;
	}
	return app_posix_reveal(path, error);
}

dd_status sys_launch(dd_string program, dd_view_string args, dd_string working_dir, dd_arena* scratch, dd_error* error)
{
	return app_posix_start(program, args, working_dir, scratch, error);
}

dd_status sys_launch_command_line(dd_string program, dd_string tail, dd_string working_dir, dd_arena* scratch,
                                  dd_error* error)
{
	dd_view_string args = {NULL, 0};
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_status status = sys_split_command_args(tail, scratch, &args);
	if (status == DD_OK)
	{
		status = app_posix_start(program, args, working_dir, scratch, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

sys_host sys_launch_system_host(void)
{
#if defined(__APPLE__)
	return SYS_HOST_MACOS;
#else
	return SYS_HOST_LINUX;
#endif
}
