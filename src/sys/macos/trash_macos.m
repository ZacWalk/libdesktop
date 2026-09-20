// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Trash on macOS, which items move to with NSFileManager. Apple's C function for the same
// (FSMoveObjectToTrashSync) is deprecated with no replacement named, so this one fenced file is Objective-C, and the
// rest of sys's macOS backend is C. An item on a local volume can be trashed; one on a network volume cannot.

#include "sys_posix.h"

#include "../files/files_internal.h"

#import <Foundation/Foundation.h>

#include <stdbool.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>

dd_string sys_native_trash_name(void)
{
	return dd_string_cstr("Trash");
}

// The Trash works in no scratch on macOS: NSFileManager finds the Trash.
bool sys_native_trash_can(dd_string path, dd_arena* scratch)
{
	sys_posix_path buf;
	struct statfs fs;
	(void)scratch;
	if (sys_posix_path_make(path, &buf, NULL) != DD_OK || statfs(buf.text, &fs) != 0)
	{
		return false;
	}
	return (fs.f_flags & MNT_LOCAL) != 0;
}

dd_status sys_native_trash_move(dd_string path, dd_arena* scratch, dd_error* error)
{
	sys_posix_path buf;
	struct stat st;
	dd_status status = sys_posix_path_make(path, &buf, error);
	(void)scratch;
	if (status != DD_OK)
	{
		return status;
	}
	if (stat(buf.text, &st) != 0 && lstat(buf.text, &st) != 0)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The item to send to the Trash is not there."));
		return DD_NOT_FOUND;
	}
	@autoreleasepool
	{
		NSString* text = [NSString stringWithUTF8String:buf.text];
		if (text == nil)
		{
			(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("The path is not valid UTF-8."));
			return DD_INVALID_ARGUMENT;
		}
		NSError* failure = nil;
		NSURL* url = [NSURL fileURLWithPath:text];
		if (![[NSFileManager defaultManager] trashItemAtURL:url resultingItemURL:nil error:&failure])
		{
			const char* words = failure != nil ? [[failure localizedDescription] UTF8String] : "The Trash refused the item.";
			if (words == NULL)
			{
				words = "The Trash refused the item.";
			}
			if (failure != nil && [[failure domain] isEqualToString:NSCocoaErrorDomain] &&
			    [failure code] == NSFileNoSuchFileError)
			{
				status = DD_NOT_FOUND;
			}
			else if (failure != nil && [[failure domain] isEqualToString:NSCocoaErrorDomain] &&
			         [failure code] == NSFileWriteNoPermissionError)
			{
				status = DD_ACCESS_DENIED;
			}
			else
			{
				status = DD_IO;
			}
			(void)dd_fail(error, status, ld_string_make((const uint8_t*)words, strlen(words)));
		}
	}
	return status;
}
