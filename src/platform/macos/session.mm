// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS screen-lock query via CoreGraphics CGSessionCopyCurrentDictionary.

#include "libdesktop/platform.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

bool platform::is_screen_locked()
{
	@autoreleasepool
	{
		CFDictionaryRef session = ::CGSessionCopyCurrentDictionary();
		if (!session) return false;
		NSDictionary* dict = CFBridgingRelease(session);
		NSNumber* locked = dict[@"CGSSessionScreenIsLocked"];
		return locked != nil && [locked boolValue];
	}
}
