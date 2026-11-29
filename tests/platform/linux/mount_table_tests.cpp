// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The mount table the Linux backend shares: how /proc/self/mountinfo is read, which mount a path is on, what a
// mount is, and that the drive list and is_network_location, which ask it different things, answer alike.

#include "mount_table.h"
#include "test.h"

#include <sys/sysmacros.h>

using namespace std::literals;
using namespace platform::linux_detail;

namespace
{
	// The WSL line is a real one; the others stand for what each kind of mount looks like.
	constexpr auto sample_mountinfo =
		R"(36 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw,errors=remount-ro
37 36 8:3 / /home rw,relatime shared:2 master:1 - ext4 /dev/sda3 rw
38 36 0:73 / /mnt/c rw,noatime - 9p C:\134 rw,aname=drvfs;path=C:\;uid=1000;gid=1000;symlinkroot=/mnt/,cache=0x5,access=client,msize=65536,trans=fd,rfd=5,wfd=5
39 36 0:51 / /mnt/d rw,noatime - drvfs D: rw,uid=1000,gid=1000
40 36 0:52 / /srv/nfs rw,relatime shared:5 - nfs4 server:/export rw,vers=4.2,addr=10.0.0.2
41 36 0:53 / /mnt/my\040phone rw,nosuid,nodev,relatime - fuse.sshfs me@host:/ rw,user_id=1000,group_id=1000
42 36 0:54 / /mnt/share rw,relatime - cifs //server/share rw,vers=3.1.1
43 36 0:55 / /media/usb rw,nosuid,nodev,relatime - vfat /dev/sdb1 rw,fmask=0022
44 36 0:56 / /mnt/e rw,noatime - 9p \134\134server\134share rw,aname=drvfs;path=\\server\share
45 36 0:6 / /dev rw,nosuid,relatime shared:14 - devtmpfs none rw,size=16406100k,nr_inodes=4101525,mode=755
46 36 0:57 / /tmp rw,nosuid,nodev - tmpfs tmpfs rw,size=8388608k
)"sv;

	// One mount of each kind the drive list and is_network_location could judge differently, all at places a drive may
	// be, so that the list leaves out only what is never a drive.
	constexpr auto agreement_mountinfo =
		R"(22 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw,errors=remount-ro
23 22 0:44 / /mnt/ramdisk rw,relatime - tmpfs tmpfs rw
24 22 0:60 / /mnt/nas rw,relatime shared:9 - nfs4 nas:/export rw,vers=4.2,proto=tcp
25 22 0:61 / /mnt/ssh rw,nosuid,nodev,relatime - fuse.sshfs me@host:/ rw,user_id=1000,group_id=1000
26 22 0:62 / /mnt/My\040Vault rw,nosuid,nodev,relatime - fuse.gocryptfs /home/me/.vault rw,user_id=1000,group_id=1000
27 22 0:63 / /mnt/pool rw,relatime - fuse.mergerfs /disk1:/disk2 rw,user_id=0,group_id=0,allow_other
28 22 0:73 / /mnt/win-c rw,noatime - 9p C:\134 rw,aname=drvfs;path=C:\;uid=1000;gid=1000,trans=fd,rfd=5,wfd=5
29 22 0:74 / /mnt/win-d rw,noatime - drvfs D:\134 rw,uid=1000,gid=1000
30 22 0:95 / /mnt/win-share rw,noatime - 9p \134\134server\134share rw,aname=drvfs;path=\\server\share
31 22 0:96 / /mnt/win-unc rw,noatime - drvfs \134\134server\134share rw,uid=1000,gid=1000
)"sv;

	void should_read_the_mount_table()
	{
		const auto table = parse_mount_table(sample_mountinfo);
		assert_equal(11, static_cast<int>(table.mounts.size()), "every mount is read");

		const auto& drive = table.mounts[2];
		assert_equal_strict("/mnt/c", drive.mount_point, "the mount point");
		assert_equal_strict("/", drive.root, "the root within the file system");
		assert_equal_strict("9p", drive.fs_type, "the file system type");
		assert_equal_strict("C:\\", drive.source, "an escaped backslash in the source");
		assert_equal(true, drive.options.find("aname=drvfs") != std::string::npos,
		             "the file system's options are kept");
		assert_equal(true, drive.device == makedev(0, 73), "the device");

		assert_equal_strict("ext4", table.mounts[1].fs_type, "optional fields do not move the type");
		assert_equal_strict("/dev/sda3", table.mounts[1].source, "or the source");
		assert_equal_strict("/mnt/my phone", table.mounts[5].mount_point, "an octal escape in a mount point");

		const auto subvolume = parse_mount_table(
			"50 36 0:60 /@home/my\\040docs /home/me/docs rw - btrfs /dev/sda3 rw,subvol=/@home\n");
		assert_equal(1, static_cast<int>(subvolume.mounts.size()), "a mount of part of a file system is read");
		assert_equal_strict("/@home/my docs", subvolume.mounts[0].root, "with the root it starts at, unescaped");

		const auto escapes = parse_mount_table(
			R"(51 36 0:61 / /mnt/a\040b\134c\011d\012e\477f\04 rw - ext4 /dev/sdb1 rw)"
			"\n");
		assert_equal(1, static_cast<int>(escapes.mounts.size()), "a line is read to its end");
		assert_equal_strict("/mnt/a b\\c\td\ne\\477f\\04", escapes.mounts[0].mount_point,
		                    "the kernel's four escapes are undone and what is no byte's escape stays as written");

		const auto mount_of = [&table](const std::string_view path)
		{
			const auto* const mount = table.find(path);
			return mount != nullptr ? mount->mount_point : "none"s;
		};
		assert_equal_strict("/mnt/c", mount_of("/mnt/c/Users/me/a.jpg"), "the mount a file is on");
		assert_equal_strict("/mnt/c", mount_of("/mnt/c"), "a mount point is on its own mount");
		assert_equal_strict("/", mount_of("/mnt/cc/a.jpg"), "whole components are matched, not prefixes");
		assert_equal_strict("/home", mount_of("/home/me/a.jpg"), "the longest mount point wins");
		assert_equal_strict("/mnt/my phone", mount_of("/mnt/my phone/DCIM"), "a space in the mount point");
		assert_equal_strict("/", mount_of("/"), "the root");

		const auto covered = parse_mount_table("1 0 0:1 / /data rw - ext4 /dev/sda1 rw\n"
		                                       "2 0 0:2 / /data rw - xfs /dev/sda2 rw\n");
		assert_equal_strict("xfs", covered.find("/data/a")->fs_type, "of two at one mount point the later covers");

		const auto damaged = parse_mount_table(
			"garbage\n\n36 1 8:2 / / rw - ext4\n37 1 8:3 / /ok rw - ext4 /dev/sda3 rw\n");
		assert_equal(1, static_cast<int>(damaged.mounts.size()), "a line that is not a whole mount is skipped");
	}

	void should_tell_network_mounts_windows_drives_and_memory_from_local_ones()
	{
		const auto table = parse_mount_table(sample_mountinfo);
		const auto kind_of = [&table](const std::string_view path)
		{
			const auto& mount = *table.find(path);
			return is_network_mount(mount)   ? "network"s
			       : is_windows_drive(mount) ? "drive"s
			       : is_virtual_mount(mount) ? "virtual"s
			                                 : "local"s;
		};

		assert_equal_strict("local", kind_of("/home/me"), "ext4");
		assert_equal_strict("local", kind_of("/media/usb/a"), "vfat");
		assert_equal_strict("drive", kind_of("/mnt/c/Users"), "a WSL2 drive: 9p with aname=drvfs");
		assert_equal_strict("drive", kind_of("/mnt/d/x"), "a WSL1 drive: drvfs");
		assert_equal_strict("network", kind_of("/srv/nfs/photos"), "nfs4");
		assert_equal_strict("network", kind_of("/mnt/my phone/DCIM"), "fuse.sshfs");
		assert_equal_strict("network", kind_of("/mnt/share/a"), "cifs");
		assert_equal_strict("network", kind_of("/mnt/e/a"), "a drive mounted from a UNC path");
		assert_equal_strict("virtual", kind_of("/tmp/a"), "tmpfs");
		assert_equal_strict("virtual", kind_of("/dev/shm"), "devtmpfs");

		for (const auto type : {"nfs", "nfs4", "cifs", "smb3", "smbfs", "ncpfs", "afs", "ceph", "glusterfs", "lustre",
		                        "beegfs", "panfs", "davfs", "autofs"})
		{
			assert_equal(true, is_network_mount({.mount_point = "/m", .fs_type = type}), "a network file system", type);
		}

		// A FUSE file system is a network's only where its client is a known remote one.
		for (const auto type : {"sshfs", "fuse.sshfs", "fuse.rclone", "fuse.s3fs", "fuse.gcsfuse", "fuse.glusterfs",
		                        "fuse.gvfsd-fuse", "fuse.mountpoint-s3"})
		{
			assert_equal(true, is_network_mount({.mount_point = "/m", .fs_type = type}), "a remote FUSE client", type);
		}

		for (const auto type : {"ext4", "btrfs", "xfs", "tmpfs", "overlay", "vfat", "exfat", "fuseblk", "fuse",
		                        "fuse.ntfs-3g", "fuse.gocryptfs", "fuse.mergerfs", "fuse.portal", "fuse.nvim.appimage"})
		{
			assert_equal(false, is_network_mount({.mount_point = "/m", .fs_type = type}), "a local file system", type);
		}

		for (const auto type : {"tmpfs",   "ramfs",  "devtmpfs", "rootfs",     "hugetlbfs", "proc",        "sysfs",
		                        "devpts",  "cgroup", "cgroup2",  "securityfs", "debugfs",   "tracefs",     "configfs",
		                        "fusectl", "mqueue", "pstore",   "bpf",        "efivarfs",  "binfmt_misc", "cpuset"})
		{
			assert_equal(true, is_virtual_mount({.mount_point = "/m", .fs_type = type}), "a memory or kernel one",
			             type);
		}

		for (const auto type : {"ext4", "btrfs", "xfs", "vfat", "exfat", "overlay", "squashfs", "fuseblk", "nfs4", "9p",
		                        "fuse.sshfs", "zfs", "f2fs"})
		{
			assert_equal(false, is_virtual_mount({.mount_point = "/m", .fs_type = type}), "one of storage", type);
		}

		assert_equal(false, is_windows_drive({.mount_point = "/srv/share", .fs_type = "9p", .source = "share"}),
		             "a 9p share that is no WSL drive");
		assert_equal(true, is_windows_drive({.mount_point = "/mnt/z", .fs_type = "9p", .source = "x"}),
		             "WSL puts a drive at /mnt/<letter>");
	}

	void should_answer_the_drive_list_and_is_network_location_alike_for_every_mount()
	{
		test_mountinfo = std::string(agreement_mountinfo);
		const core::scope_exit restore([] { test_mountinfo.reset(); });

		struct expectation
		{
			std::string_view mount_point;
			bool is_drive;
			bool is_network;
		};

		// In the order of the table: the file system of each is in the comment.
		constexpr expectation expected[] = {
			{"/", true, false},             // ext4
			{"/mnt/ramdisk", false, false}, // tmpfs, which is never a drive
			{"/mnt/nas", true, true},       // nfs4
			{"/mnt/ssh", true, true},       // fuse.sshfs
			{"/mnt/My Vault", true, false}, // fuse.gocryptfs, a local FUSE file system
			{"/mnt/pool", true, false},     // fuse.mergerfs
			{"/mnt/win-c", true, false},    // a Windows drive over 9p
			{"/mnt/win-d", true, false},    // a Windows drive over drvfs
			{"/mnt/win-share", true, true}, // a UNC share over 9p
			{"/mnt/win-unc", true, true},   // a UNC share over drvfs
		};

		const auto table = parse_mount_table(agreement_mountinfo);
		assert_equal(std::size(expected), table.mounts.size(), "every line of the table has an expectation");

		const auto drives = platform::scan_drives();

		for (size_t i = 0; i < std::min(std::size(expected), table.mounts.size()); ++i)
		{
			const auto& mount_point = table.mounts[i].mount_point;
			assert_equal_strict(expected[i].mount_point, mount_point, "the line", "is the mount that was expected");

			const auto drive = std::ranges::find(drives, mount_point, &platform::drive_t::name);
			const auto listed = drive != drives.end();
			const auto remote = listed && drive->type == platform::drive_type::remote;
			assert_equal(expected[i].is_drive, listed, mount_point, "is a drive only where it is one");
			assert_equal(expected[i].is_network, remote, mount_point, "is a remote drive only where it is a network");

			assert_equal(remote, platform::is_network_location(core::folder_path(mount_point)), mount_point,
			             "is a network location where the drive list calls it remote");
			assert_equal(remote, platform::is_network_location(core::folder_path(mount_point + "/photos")), mount_point,
			             "has the folders in it as network locations as it is");
		}
	}
}

void register_mount_table_tests(test_registry& tests)
{
	tests.add("Should read the mount table"s, should_read_the_mount_table);
	tests.add("Should tell network mounts, Windows drives and memory from local ones"s,
	          should_tell_network_mounts_windows_drives_and_memory_from_local_ones);
	tests.add("Should answer the drive list and is_network_location alike for every mount"s,
	          should_answer_the_drive_list_and_is_network_location_alike_for_every_mount);
}
