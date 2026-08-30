// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Drives and the devices a cable connects: the drives a machine has, ejecting them, and the phones and cameras
// reached as portable devices.

#pragma once

#include "libdesktop/platform/file.h"

namespace platform
{
	enum class drive_type
	{
		unknown,
		removable,
		fixed,
		remote,
		cdrom,
		device
	};

	struct drive_t
	{
		drive_type type = drive_type::unknown;
		std::string name;
		std::string vol_name;
		std::string file_system;

		core::file_size used;
		core::file_size free;
		core::file_size capacity;
	};

	using drives = std::vector<drive_t>;
	drives scan_drives();

	// Whether eject can work on this platform: true on Windows, false on Linux, where eject is a stand-in that always
	// fails. scan_drives lists removable drives on both, so an application offers its Eject command only while this is
	// true. It answers for the platform and not for a drive, which only eject answers for.
	bool can_eject();
	bool eject(core::folder_path path);

	// A phone or camera that a cable connects as a device rather than as a drive - on Windows a portable device, on
	// Linux a device libmtp finds - speaking MTP or PTP. What it holds is reached through it, by the id it gives each
	// object, not by a path.
	struct portable_device_t
	{
		std::string id;
		std::string name;
		// Why the device cannot be read right now, as an English sentence the application can show - it is locked or
		// asking how to connect, another program such as the file manager holds it, or this account may not use it - and
		// empty when it opened. A device that will not open is listed all the same, since that is the moment to say what
		// to do about it, and it lists no files until it does; the sentence is true of when it was listed.
		std::string unavailable{};
	};

	using portable_devices_t = std::vector<portable_device_t>;
	// The portable devices connected now, less those that are drives as well and so reached by their paths. Each is
	// opened, and one that will not is listed with `unavailable` saying why. None on a platform without portable
	// devices.
	portable_devices_t portable_devices();

	// A file a portable device holds.
	struct portable_file_t
	{
		std::string id;
		// Where the device keeps it, from its storage down, separated by the platform's separator:
		// "Internal shared storage\DCIM\Camera".
		std::string folder;
		std::string name;
		core::file_size size;
		// In the units file_attributes_t carries; 0 where the device does not say. libmtp gives no creation date, so on
		// Linux created is always 0.
		uint64_t modified = 0;
		uint64_t created = 0;
	};

	// The files at any depth under the folders named, looked for at the top of each of the device's storages, case
	// aside: {"DCIM"} lists what a camera took without walking the rest of a phone. Empty when the device has gone, is
	// locked or held by another program, or the platform has none.
	std::vector<portable_file_t> portable_device_files(std::string_view device_id,
	                                                   const std::vector<std::string_view>& top_folders,
	                                                   const core::cancel_token& token);

	struct portable_copy_t
	{
		std::string id;
		core::file_path destination;
		// Stamped on the copy, in file_attributes_t's units; 0 leaves the time of the copy, or takes the other. Linux
		// cannot set a creation time, so it stamps the modified time alone.
		uint64_t modified = 0;
		uint64_t created = 0;
	};

	struct portable_copy_result
	{
		// The copies made, in the order asked for.
		core::file_paths copied;
		// Each file the device would not give up - one kept only in the cloud, or still being written - by its index
		// in what was asked for, with why. The rest are copied regardless.
		std::vector<std::pair<size_t, std::string>> unreadable;
		// Why the copy stopped short, when it did: cancelled, the device gone, or a copy that could not be written.
		file_op_result stopped{file_op_result_code::ok};
	};

	// Copies files a device holds to destinations that must not exist yet, making the folders they need, with the
	// device opened once for them all; what it wrote of a file it did not finish is removed. progress hears how many
	// have been tried after each.
	portable_copy_result copy_from_portable_device(std::string_view device_id,
	                                               const std::vector<portable_copy_t>& files,
	                                               const core::cancel_token& token,
	                                               const std::function<void(size_t tried)>& progress = {});
}
