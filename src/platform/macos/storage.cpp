// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Whether the storage behind a folder seeks for free on macOS, queried from IOKit's block storage device
// characteristics for the volume's BSD disk name.

#include "libdesktop/platform.h"
#include "libdesktop/platform/storage.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <cstring>
#include <string>
#include <string_view>

namespace
{
	bool is_ssd_bsd_name(const char* const bsd_name)
	{
		if (!bsd_name || !*bsd_name) return false;

		mach_port_t port = MACH_PORT_NULL;
#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 120000
		port = kIOMainPortDefault;
#else
		port = kIOMasterPortDefault;
#endif

		CFMutableDictionaryRef matching = ::IOBSDNameMatching(port, 0, bsd_name);
		if (!matching) return false;

		io_service_t service = ::IOServiceGetMatchingService(port, matching);
		if (service == IO_OBJECT_NULL) return false;

		bool solid_state = false;
		CFTypeRef characteristics = ::IORegistryEntrySearchCFProperty(service, kIOServicePlane,
		                                                              CFSTR(kIOPropertyDeviceCharacteristicsKey),
		                                                              kCFAllocatorDefault,
		                                                              kIORegistryIterateRecursively |
		                                                                  kIORegistryIterateParents);
		::IOObjectRelease(service);

		if (characteristics)
		{
			if (::CFGetTypeID(characteristics) == ::CFDictionaryGetTypeID())
			{
				const auto* const dict = static_cast<CFDictionaryRef>(characteristics);
				const auto* const medium = ::CFDictionaryGetValue(dict, CFSTR(kIOPropertyMediumTypeKey));
				if (medium && ::CFGetTypeID(medium) == ::CFStringGetTypeID())
				{
					solid_state = ::CFStringCompare(static_cast<CFStringRef>(medium),
					                                CFSTR(kIOPropertyMediumTypeSolidStateKey), 0) == kCFCompareEqualTo;
				}
			}
			::CFRelease(characteristics);
		}

		return solid_state;
	}
}

bool platform::storage_probe::seek_free(const core::folder_path folder)
{
	if (!folder.is_qualified()) return false;
	const auto fs_path = to_file_system_path(folder);
	struct stat st{};
	if (::stat(fs_path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;

	const auto [at, added] = _volumes.try_emplace(std::to_string(st.st_dev), false);
	if (added)
	{
		struct statfs mnt{};
		if (::statfs(fs_path.c_str(), &mnt) != 0 || (mnt.f_flags & MNT_LOCAL) == 0) return false;
		std::string_view dev(mnt.f_mntfromname);
		if (dev.starts_with("/dev/")) dev.remove_prefix(5);
		// Strip trailing APFS snapshot suffix if present (e.g. "disk3s1s1" still resolves in IOBSDNameMatching).
		const std::string bsd(dev);
		at->second = is_ssd_bsd_name(bsd.c_str());
	}
	return at->second;
}
