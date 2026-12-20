// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a verified download: a file fetched from a publisher's host and held to what the publisher says of it - the
// SHA-256 it serves beside the file, or on Windows the file's Authenticode signature - before it is put in place. Also
// here: the application's updates folder, where downloads are kept. C17 that also compiles as C++.

#ifndef LIBDESKTOP_WEB_DOWNLOAD_H
#define LIBDESKTOP_WEB_DOWNLOAD_H

#include "libdesktop/base.h"
#include "libdesktop/sys/app.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/web/client.h"

#ifdef __cplusplus
extern "C"
{
#endif

// What a download is made of. The host is where the file is served from, as web_host_config names it: https on the
// standard port unless plain_http or port say otherwise.
typedef struct web_download
{
	web_host_config host;
	// The file's name on the host, which the host serves at its root. A name sys_name_is_valid takes.
	dd_string file_name;
	// Windows: the name the file's Authenticode signer must have - the certificate's simple display name, or a name it
	// ends with after a space. Empty fails verification there. The other systems do not read it.
	dd_string expected_signer;
	// The folder the file is put in, made if it is missing. Empty takes the application's updates folder, from app.
	dd_string folder;
	// The application the updates folder is named for. Read only when folder is empty.
	const sys_app* app;
	// Where the reasons a download fails are written, one line each. Zeroed writes nothing.
	web_log log;
	// Null: the download cannot be cancelled. Once requested, the download stops wherever it waits, leaves nothing
	// behind, and answers DD_OK with an empty path; sys_cancel_requested says that it was cancelled.
	const sys_cancel* cancel;
} web_download;

// The application's updates folder, made if it is missing: the cache folder the platform keeps for the application,
// with an updates folder in it. On Windows that is %LOCALAPPDATA%\<name>\updates; on Linux it is $XDG_CACHE_HOME or
// ~/.cache, then <stem>/updates; on macOS ~/Library/Caches, then <stem>/updates. The path is found in scratch, which
// the call restores before it returns, and written to the start of out, *folder its view: DD_TOO_SMALL, writing
// nothing, when out is shorter.
dd_status web_updates_folder(const sys_app* app, dd_arena* scratch, dd_slice_u8 out, dd_string* folder,
                             dd_error* error);

// Downloads the file, holds it to what its publisher says and puts it in place only then; the path it is put at is
// written to the start of out, *path its view. On Windows the file's Authenticode signature must name expected_signer.
// Elsewhere the file must be the SHA-256 its publisher serves beside it as <file_name>.sha256 in sha256sum's format,
// and that digest is asked for before the file is. The file is staged beside its destination and renamed over any file
// that is there only once it verifies, so a failed download removes what it wrote and leaves a file of that name as it
// was. The paths, the host and the transfers' drafts are made in scratch, which the call restores before it returns;
// the file's bytes go straight to the file. An out too short for the path is DD_TOO_SMALL before anything is fetched. A
// failure answers its status with error saying why, and an empty path. A cancelled download answers DD_OK with an empty
// path.
dd_status web_download_and_verify(const web_download* download, dd_arena* scratch, dd_slice_u8 out, dd_string* path,
                                  dd_error* error);

// Streams the file at path and compares it to a 64-digit hexadecimal SHA-256. DD_MALFORMED on a mismatch,
// DD_INVALID_ARGUMENT for bad digest text, and DD_IO if the file cannot be read.
dd_status web_file_verify_sha256(dd_string path, dd_string expected, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
