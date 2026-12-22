// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's folders on POSIX (app.h): its data folder under the system's root, and whether its log is kept
// beside the program. The roots are the seams in seams_linux.c and seams_macos.c; the path helpers here are shared by the
// POSIX files.

#include "app_posix.h"

dd_status sys_app_platform_data(const sys_app* app, dd_slice_u8 storage, dd_string* folder, dd_error* error)
{
	if (app->stem.len == 0 || memchr(app->stem.p, '/', app->stem.len) != NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the application has no name a folder can take"));
		return DD_INVALID_ARGUMENT;
	}

	// The root is written to a buffer of its own, since the folder is built in storage from it.
	uint8_t root_text[SYS_APP_POSIX_PATH_MAX];
	dd_string root = {NULL, 0};
	const dd_status status = app_posix_data_root((dd_slice_u8){root_text, sizeof root_text}, &root, error);
	if (status != DD_OK)
	{
		return status;
	}

	ld_string_buf path = ld_string_buf_make(storage);
	ld_string_buf_add(&path, root);
	ld_string_buf_add(&path, dd_string_cstr("/"));
	ld_string_buf_add(&path, app->stem);
	if (path.truncated)
	{
		return DD_TOO_SMALL;
	}
	*folder = ld_string_buf_text(&path);
	return DD_OK;
}

bool sys_app_log_in_running_folder(void)
{
#if defined(__APPLE__)
	return false;
#else
	return true;
#endif
}

static const sys_program_rules sys_app_posix_rules = {':', '/', false, false};

const sys_program_rules* sys_program_system_rules(void)
{
	return &sys_app_posix_rules;
}

bool sys_program_is_file(dd_string path)
{
	uint8_t storage[SYS_APP_POSIX_PATH_MAX];
	const char* c = NULL;
	if (app_posix_cstring(path, (dd_slice_u8){storage, sizeof storage}, &c) != DD_OK)
	{
		return false;
	}
	struct stat info;
	return stat(c, &info) == 0 && S_ISREG(info.st_mode) && access(c, X_OK) == 0;
}

dd_status app_posix_cstring(dd_string text, dd_slice_u8 storage, const char** out)
{
	if (text.len != 0 && memchr(text.p, 0, text.len) != NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (storage.len < text.len + 1)
	{
		return DD_TOO_SMALL;
	}
	if (text.len != 0)
	{
		memcpy(storage.p, text.p, text.len);
	}
	storage.p[text.len] = 0;
	*out = (const char*)storage.p;
	return DD_OK;
}

dd_status app_posix_absolute(dd_string path, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	if (path.len != 0 && path.p[0] == '/')
	{
		return sys_put_text(storage, path, out);
	}

	char cwd[SYS_APP_POSIX_PATH_MAX];
	if (getcwd(cwd, sizeof cwd) == NULL)
	{
		return app_posix_fail(errno, error);
	}

	ld_string_buf absolute = ld_string_buf_make(storage);
	ld_string_buf_add(&absolute, dd_string_cstr(cwd));
	if (path.len != 0)
	{
		// The current folder is "/" at the root, which already ends in a separator.
		if (cwd[1] != 0)
		{
			ld_string_buf_add(&absolute, dd_string_cstr("/"));
		}
		ld_string_buf_add(&absolute, path);
	}
	if (absolute.truncated)
	{
		return DD_TOO_SMALL;
	}
	*out = ld_string_buf_text(&absolute);
	return DD_OK;
}

dd_status app_posix_home_join(dd_slice_u8 storage, dd_string suffix, dd_string* out, dd_error* error)
{
	uint8_t home_text[SYS_APP_POSIX_PATH_MAX];
	dd_string home = {NULL, 0};
	const dd_status status = sys_folder_path(SYS_FOLDER_HOME, (dd_slice_u8){home_text, sizeof home_text}, &home, error);
	if (status != DD_OK)
	{
		return status;
	}

	ld_string_buf joined = ld_string_buf_make(storage);
	ld_string_buf_add(&joined, ld_string_make(home.p, home.len));
	ld_string_buf_add(&joined, dd_string_cstr("/"));
	ld_string_buf_add(&joined, suffix);
	if (joined.truncated)
	{
		return DD_TOO_SMALL;
	}
	*out = ld_string_buf_text(&joined);
	return DD_OK;
}

bool app_posix_owned_private(const char* path)
{
	struct stat info;
	return lstat(path, &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == geteuid() && (info.st_mode & 077) == 0;
}

int app_posix_pipe(int fds[2])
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
