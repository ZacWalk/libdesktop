// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drives a mount table yields - which mounts count, and of what kind - and what the scan of this machine
// reports of them.

#include "mount_table.h"
#include "test.h"

namespace
{
	// A machine with a separate home, WSL's drive mounts, media and a network share among the system's own mounts.
	constexpr std::string_view mount_table =
		R"(22 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw,errors=remount-ro
23 22 8:3 / /home rw,relatime shared:2 - ext4 /dev/sda3 rw
24 22 0:5 / /proc rw,nosuid,nodev,noexec,relatime shared:5 - proc proc rw
25 22 0:6 / /run rw,nosuid,nodev shared:6 - tmpfs tmpfs rw,size=1638408k,mode=755
26 22 0:44 / /mnt/ramdisk rw,relatime - tmpfs tmpfs rw
27 22 0:50 / /var/lib/docker/overlay2/abc/merged rw,relatime - overlay overlay rw,lowerdir=/l
28 22 0:60 / /mnt/nas rw,relatime shared:9 - nfs4 server:/export rw,vers=4.2,proto=tcp
29 22 8:17 / /media/zac/USB\040DISK rw,nosuid,nodev,relatime shared:10 - vfat /dev/sdb1 rw,fmask=0022
30 22 0:73 / /mnt/c rw,noatime - 9p C:\134 rw,aname=drvfs;path=C:\;uid=1000;gid=1000
31 22 0:74 / /mnt/d rw,noatime - drvfs D:\134 rw,uid=1000
32 22 8:1 / /boot/efi rw,relatime shared:11 - vfat /dev/sda1 rw
33 22 7:0 / /snap/core22/1380 ro,nodev,relatime shared:12 - squashfs /dev/loop0 ro
34 22 8:18 / /run/media/zac/BACKUP rw,nosuid,nodev,relatime shared:13 - ext4 /dev/sdc1 rw
35 22 8:19 / /run/media/zac/DISC rw,nosuid,nodev,relatime shared:14 - iso9660 /dev/sr0 ro
36 22 8:2 / /mnt/root rw,relatime shared:1 - ext4 /dev/sda2 rw,errors=remount-ro
37 22 0:80 / /mnt/stacked rw - ext4 /dev/sdd1 rw
38 22 0:81 / /mnt/stacked rw - tmpfs tmpfs rw
39 22 8:33 / /media/other/STICK rw - vfat /dev/sde1 rw
40 22 0:90 / /mnt/fuse rw - fuse.sshfs user@host:/ rw,user_id=1000
41 22 0:91 / /mnt/sandbox rw - fuse.portal portal rw
42 22 0:92 / /mnt/ntfs rw - fuseblk /dev/sdf1 rw
43 22 0:93 / /mnt/odd\040name\134x rw - xfs /dev/sdg1 rw
45 22 0:95 / /mnt/z rw - 9p \134\134server\134share rw,aname=drvfs;path=\\server\share
this line is not a mount
44 22 0:94
)";

	// A WSL 2 distribution's own, which has no drive but its root and the Windows drive mounted under /mnt.
	constexpr std::string_view wsl_mount_table =
		R"(87 97 0:31 / /usr/lib/modules/6.18.58.1-microsoft-standard-WSL2 rw,nosuid,nodev,noatime - overlay none rw,lowerdir=/modules/6.18.58.1-microsoft-standard-WSL2/modules,upperdir=/lib/modules/6.18.58.1-microsoft-standard-WSL2/rw/upper,workdir=/lib/modules/6.18.58.1-microsoft-standard-WSL2/rw/work,uuid=on
88 97 8:16 /6.18.58.1-microsoft-standard-WSL2/linux-headers /usr/src/linux-headers-6.18.58.1-microsoft-standard-WSL2 ro,relatime - ext4 /dev/sdb ro
89 97 0:34 / /mnt/wsl rw,relatime shared:1 - tmpfs none rw
90 97 0:36 / /usr/lib/wsl/drivers ro,nosuid,nodev,noatime - 9p drivers ro,aname=drivers;fmask=222;dmask=222,cache=0x5,access=client,msize=65536,trans=fd,rfd=8,wfd=8
97 77 8:48 / / rw,relatime - ext4 /dev/sdd rw,discard,errors=remount-ro,data=ordered
98 97 0:44 / /mnt/wslg rw,relatime shared:2 - tmpfs none rw
99 98 8:48 / /mnt/wslg/distro ro,relatime shared:3 - ext4 /dev/sdd rw,discard,errors=remount-ro,data=ordered
126 97 0:2 /init /init ro - rootfs rootfs rw,size=16406100k,nr_inodes=4101525
127 97 0:6 / /dev rw,nosuid,relatime shared:14 - devtmpfs none rw,size=16406100k,nr_inodes=4101525,mode=755
129 97 0:65 / /proc rw,nosuid,nodev,noexec,noatime shared:16 - proc proc rw
131 97 0:67 / /run rw,nosuid,nodev shared:18 - tmpfs none rw,mode=755
137 128 0:25 / /sys/fs/cgroup rw,nosuid,nodev,noexec,relatime shared:23 - cgroup2 cgroup2 rw,nsdelegate
145 97 0:44 /.X11-unix /tmp/.X11-unix ro,relatime shared:2 - tmpfs none rw
146 97 0:73 / /mnt/c rw,noatime - 9p C:\134 rw,aname=drvfs;path=C:\;uid=1000;gid=1000;symlinkroot=/mnt/,cache=0x5,access=client,msize=65536,trans=fd,rfd=5,wfd=5
)";

	struct expected_drive
	{
		std::string_view name;
		platform::drive_type type;
		std::string_view file_system;
		std::string_view volume;
	};

	void should_list_the_drives_of_a_wsl_distribution()
	{
		const auto drives = platform::linux_detail::parse_mountinfo(wsl_mount_table, "zac");
		assert_equal(2, static_cast<int>(drives.size()), "the root and the Windows drive are the drives");
		if (drives.size() != 2) return;
		assert_equal_strict("/", drives[0].name, "the first drive", "is the root");
		assert_equal_strict("ext4", drives[0].file_system, "the root", "is an ext4 volume");
		assert_equal(true, drives[0].type == platform::drive_type::fixed, "a fixed disk");
		assert_equal_strict("/mnt/c", drives[1].name, "the second drive", "is the Windows drive");
		assert_equal_strict("9p", drives[1].file_system, "mounted over 9p");
		assert_equal(true, drives[1].type == platform::drive_type::fixed, "as a fixed disk");
	}

	void should_list_the_drives_of_a_mount_table()
	{
		using platform::drive_type;
		const auto drives = platform::linux_detail::parse_mountinfo(mount_table, "zac");

		constexpr expected_drive expected[] = {
			{"/", drive_type::fixed, "ext4", ""},
			{"/home", drive_type::fixed, "ext4", ""},
			{"/media/zac/USB DISK", drive_type::removable, "vfat", "USB DISK"},
			{"/mnt/c", drive_type::fixed, "9p", ""},
			{"/mnt/d", drive_type::fixed, "drvfs", ""},
			{"/mnt/fuse", drive_type::remote, "fuse.sshfs", ""},
			{"/mnt/nas", drive_type::remote, "nfs4", ""},
			{"/mnt/ntfs", drive_type::fixed, "fuseblk", ""},
			{"/mnt/odd name\\x", drive_type::fixed, "xfs", ""},
			{"/mnt/z", drive_type::remote, "9p", ""},
			{"/run/media/zac/BACKUP", drive_type::removable, "ext4", "BACKUP"},
			{"/run/media/zac/DISC", drive_type::cdrom, "iso9660", "DISC"},
		};

		assert_equal(std::size(expected), drives.size(), "exactly the user's drives are listed");
		for (size_t i = 0; i < std::min(std::size(expected), drives.size()); ++i)
		{
			assert_equal_strict(expected[i].name, drives[i].name, "the drive", "is named by its mount point");
			assert_equal(true, drives[i].type == expected[i].type, std::format("{} is of its kind", expected[i].name));
			assert_equal_strict(expected[i].file_system, drives[i].file_system, "the drive",
			                    std::format("{} has its file system", expected[i].name));
			assert_equal_strict(expected[i].volume, drives[i].vol_name, "the drive",
			                    std::format("{} has its volume name", expected[i].name));
			assert_equal(false, drives[i].capacity.is_valid(), "and no size has been asked");
		}
	}

	void should_leave_out_what_is_not_the_users_to_browse()
	{
		const auto names = [](const platform::drives& drives)
		{
			std::vector<std::string> result;
			for (const auto& d : drives) result.push_back(d.name);
			return result;
		};

		// The same table for a user with no name, who has no media, and without a separate home.
		const auto anonymous = names(platform::linux_detail::parse_mountinfo(mount_table, ""));
		assert_equal(true, std::ranges::find(anonymous, std::string("/media/zac/USB DISK")) == anonymous.end(),
		             "another user's media is not listed");
		assert_equal(true, std::ranges::find(anonymous, std::string("/run/media/zac/BACKUP")) == anonymous.end(),
		             "nor under the run folder");
		assert_equal(true, std::ranges::find(anonymous, std::string("/mnt/c")) != anonymous.end(),
		             "but what is mounted by hand is");

		const auto lone = names(platform::linux_detail::parse_mountinfo(
			"22 1 8:2 / / rw - ext4 /dev/sda2 rw\n23 22 0:5 / /proc rw - proc proc rw\n", "zac"));
		assert_equal(1, static_cast<int>(lone.size()), "the root of a machine with no other mount stands alone");

		const auto container = names(platform::linux_detail::parse_mountinfo(
			"22 1 0:50 / / rw - overlay overlay rw,lowerdir=/l\n23 22 0:5 / /proc rw - proc proc rw\n", "zac"));
		assert_equal(true, container.empty(), "the overlay a container's root is, is not a drive");

		const auto encrypted = names(platform::linux_detail::parse_mountinfo(
			"22 1 8:2 / / rw - ext4 /dev/sda2 rw\n23 22 0:9 / /home/zac rw - ecryptfs /home/zac/.Private rw\n"
			"24 22 0:10 / /home/zac/Documents rw - ext4 /dev/sdb1 rw\n",
			"zac"));
		assert_equal(2, static_cast<int>(encrypted.size()), "a home of the user's own is a drive");
		assert_equal(true, encrypted.size() == 2 && encrypted[1] == "/home/zac", "and a folder in it is not");

		assert_equal(true, platform::linux_detail::parse_mountinfo("", "zac").empty(), "an empty table lists none");
	}

	void should_list_each_root_of_one_file_system_as_a_drive()
	{
		// A Btrfs machine: / and /home are subvolumes of one device, and /mnt/again is /home mounted a second time.
		constexpr std::string_view btrfs_mounts =
			"22 1 0:30 /@ / rw - btrfs /dev/sda2 rw,subvol=/@\n"
			"23 22 0:30 /@home /home rw - btrfs /dev/sda2 rw,subvol=/@home\n"
			"24 22 0:30 /@home /mnt/again rw - btrfs /dev/sda2 rw,subvol=/@home\n";
		const auto drives = platform::linux_detail::parse_mountinfo(btrfs_mounts, "zac");
		assert_equal(2, static_cast<int>(drives.size()), "a subvolume is a drive, and the same one twice is not");
		assert_equal_strict("/", drives[0].name, "the first drive", "is the root");
		assert_equal_strict("/home", drives[1].name, "the second drive", "is the other subvolume");
	}

	void should_report_the_drives_of_this_machine()
	{
		const auto drives = platform::scan_drives();

		// A container's root may be an overlay and have no drives at all, so the invariants cover whatever is there.
		assert_equal(true,
		             std::ranges::all_of(drives,
		                                 [](const platform::drive_t& d)
		{
			return !d.name.empty() && d.name.front() == '/' && d.type != platform::drive_type::unknown &&
			       !d.file_system.empty() && d.used.to_int64() <= d.capacity.to_int64() &&
			       d.free.to_int64() <= d.capacity.to_int64() &&
			       (d.type != platform::drive_type::remote || !d.capacity.is_valid());
		}),
		             "every drive is a mount point of a kind and file system, and fits in its capacity");

		if (const auto root = std::ranges::find(drives, std::string("/"), &platform::drive_t::name);
		    root != drives.end())
		{
			assert_equal(true, root == drives.begin(), "the root is first");
			assert_equal(true, root->capacity.is_valid() && root->free.is_valid(), "and its size is read");
		}
	}
}

void register_mounts_tests(test_registry& tests)
{
	tests.add("Should list the drives of a mount table", should_list_the_drives_of_a_mount_table);
	tests.add("Should list the drives of a WSL distribution", should_list_the_drives_of_a_wsl_distribution);
	tests.add("Should leave out what is not the user's to browse", should_leave_out_what_is_not_the_users_to_browse);
	tests.add("Should list each root of one file system as a drive",
	          should_list_each_root_of_one_file_system_as_a_drive);
	tests.add("Should report the drives of this machine", should_report_the_drives_of_this_machine);
}
