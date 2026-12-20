// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the mount table on Linux, held to an earlier implementation's answers for the same /proc/self/mountinfo
// text: the fields it reads, the octal escapes it decodes, the mounts it names networks, memory and Windows drives, and
// which mount a path is on; and the Trash's and the storage's rules on mount tables of their own. Golden cases: the
// lines are the kernel's own format. The freedesktop Trash a test moves into is under $XDG_DATA_HOME, set to a folder
// of the run's own. Fenced: CMake builds it on Linux alone.

// setenv is declared only for a program that asks for POSIX, before any system header.
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "files_tests.h"

#include "files_linux.h"
#include "mount_table.h"

#include <stdlib.h>

bool files_trash_prepare(dd_test* t)
{
	st_path p;
	const dd_string data = st_path_in(t, &p, "xdg-data");
	if (data.len == 0)
	{
		return false;
	}
	// The freedesktop Trash is under $XDG_DATA_HOME: the run's own folder, so the test has a Trash whatever HOME is.
	return DD_EXPECT(t, setenv("XDG_DATA_HOME", (const char*)p.text, 1) == 0);
}

bool files_trash_take(dd_test* t, dd_string item, const char* leaf)
{
	char files_name[160];
	char info_name[180];
	uint8_t info_text[1024];
	st_path data_path;
	st_path trash_path;
	st_path kept_path;
	st_path info_path;
	dd_string trash;
	dd_string kept;
	dd_string info;
	dd_view_u8 text;
	bool named = false;
	(void)item;
	(void)snprintf(files_name, sizeof files_name, "files/%s", leaf);
	(void)snprintf(info_name, sizeof info_name, "info/%s.trashinfo", leaf);
	trash = st_join(t, &trash_path, st_path_in(t, &data_path, "xdg-data"), "Trash");
	kept = st_join(t, &kept_path, trash, files_name);
	info = st_join(t, &info_path, trash, info_name);
	if (!DD_EXPECT(t, files_exists(kept)))
	{
		return false;
	}
	text = st_read_whole(t, info, dd_slice_u8_make(info_text, sizeof info_text));
	DD_EXPECT(t, text.len >= 12 && memcmp(text.p, "[Trash Info]", 12) == 0);
	for (size_t i = 0; i + strlen(leaf) <= text.len && !named; ++i)
	{
		named = memcmp(text.p + i, leaf, strlen(leaf)) == 0;
	}
	DD_EXPECT(t, named);
	(void)sys_path_delete(kept, NULL);
	(void)sys_path_delete(info, NULL);
	return true;
}

// The kernel's format: id, parent, device, root, mount point, options, optional fields, a dash, then the file system, its
// source and its super options. The lines cover a root, a removable medium with a space in its name, a network share, a
// FUSE mount of a remote client, a Windows drive under WSL, memory, and a line that is not a mount.
static const char mount_fixture[] =
	"1 0 8:1 / / rw,relatime shared:1 - ext4 /dev/sda1 rw\n"
	"36 35 98:0 /mnt1 /mnt/parent rw,noatime master:1 - ext3 /dev/root rw,errors=continue\n"
	"40 36 0:33 / /tmp rw,nosuid shared:20 - tmpfs tmpfs rw,size=1024k\n"
	"41 36 8:17 / /media/alice/My\\040Disk rw,nosuid shared:21 - vfat /dev/sdb1 rw\n"
	"42 36 0:35 / /mnt/share rw,relatime - nfs4 server:/export rw,vers=4.2\n"
	"43 36 0:36 / /home/alice/remote rw,relatime - fuse.sshfs user@host:/ rw,user_id=1000\n"
	"44 36 0:37 / /mnt/c rw,noatime - 9p C:\\134 rw,dirsync,aname=drvfs;path=C:\\134\n"
	"this line has no dash and is not a mount\n";

static const sys_mount* mount_named(sys_mounts mounts, const char* point)
{
	for (size_t i = 0; i < mounts.len; ++i)
	{
		if (dd_string_eq(mounts.p[i].mount_point, dd_string_cstr(point)))
		{
			return &mounts.p[i];
		}
	}
	return NULL;
}

static void mount_fields(dd_test* t)
{
	dd_arena arena;
	sys_mounts mounts = {NULL, 0};
	const sys_mount* disk;
	const sys_mount* ext3;
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_mounts_parse(dd_string_cstr(mount_fixture), &arena, &mounts)))
	{
		// The line without a dash is no mount.
		DD_EXPECT_EQ_U64(t, 7, mounts.len);
		// An escaped space is decoded in a mount point.
		disk = mount_named(mounts, "/media/alice/My Disk");
		DD_EXPECT(t, disk != NULL);
		if (disk != NULL)
		{
			DD_EXPECT_EQ_U64(t, 8, disk->major);
			DD_EXPECT_EQ_U64(t, 17, disk->minor);
			DD_EXPECT_STR(t, "vfat", disk->fs_type);
			DD_EXPECT_STR(t, "/dev/sdb1", disk->source);
		}
		ext3 = mount_named(mounts, "/mnt/parent");
		DD_EXPECT(t, ext3 != NULL);
		if (ext3 != NULL)
		{
			// The options are the mount's, then its super options.
			DD_EXPECT_STR(t, "rw,noatime,rw,errors=continue", ext3->options);
			DD_EXPECT_STR(t, "/mnt1", ext3->root);
		}
	}
	dd_arena_free(&arena);
}

static void mount_kinds(dd_test* t)
{
	dd_arena arena;
	sys_mounts mounts = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_mounts_parse(dd_string_cstr(mount_fixture), &arena, &mounts)))
	{
		const sys_mount* share = mount_named(mounts, "/mnt/share");
		const sys_mount* remote = mount_named(mounts, "/home/alice/remote");
		const sys_mount* tmp = mount_named(mounts, "/tmp");
		const sys_mount* drive = mount_named(mounts, "/mnt/c");
		const sys_mount* local = mount_named(mounts, "/media/alice/My Disk");
		DD_EXPECT(t, share != NULL && sys_mount_is_network(share));
		DD_EXPECT(t, remote != NULL && sys_mount_is_network(remote));
		DD_EXPECT(t, local != NULL && !sys_mount_is_network(local));
		DD_EXPECT(t, tmp != NULL && sys_mount_is_virtual(tmp));
		DD_EXPECT(t, share != NULL && !sys_mount_is_virtual(share));
		// 9p with aname=drvfs is a Windows drive, and a Windows drive is local.
		DD_EXPECT(t, drive != NULL && sys_mount_is_windows_drive(drive));
		DD_EXPECT(t, drive != NULL && !sys_mount_is_network(drive));
	}
	dd_arena_free(&arena);
}

static void mount_find(dd_test* t)
{
	dd_arena arena;
	sys_mounts mounts = {NULL, 0};
	const sys_mount* found;
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_mounts_parse(dd_string_cstr(mount_fixture), &arena, &mounts)))
	{
		// The longest mount point wins; a path is on the root when nothing is nearer.
		found = sys_mounts_find(mounts, dd_string_cstr("/home/alice/remote/projects/x"));
		DD_EXPECT(t, found != NULL && dd_string_eq(found->mount_point, dd_string_cstr("/home/alice/remote")));
		found = sys_mounts_find(mounts, dd_string_cstr("/home/bob/file"));
		DD_EXPECT(t, found != NULL && dd_string_eq(found->mount_point, dd_string_cstr("/")));
		DD_EXPECT(t, sys_mounts_network_path(mounts, dd_string_cstr("/mnt/share/data"), &arena));
		DD_EXPECT(t, !sys_mounts_network_path(mounts, dd_string_cstr("/tmp/x"), &arena));
		// Whole components only.
		DD_EXPECT(t, !sys_path_within(dd_string_cstr("/mnt/cc"), dd_string_cstr("/mnt/c")));
		DD_EXPECT(t, sys_path_within(dd_string_cstr("/mnt/c/x"), dd_string_cstr("/mnt/c")));
	}
	dd_arena_free(&arena);
}

static void mount_lexical(dd_test* t)
{
	dd_arena arena;
	dd_string out = {NULL, 0};
	static const char leaf[] = "relative/leaf";
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT(t, sys_path_lexical(dd_string_cstr("/a/b/../c/./d/"), &arena, &out));
	DD_EXPECT_STR(t, "/a/c/d", out);
	DD_EXPECT(t, sys_path_lexical(dd_string_cstr("/.."), &arena, &out));
	DD_EXPECT_STR(t, "/", out);
	DD_EXPECT(t, sys_path_lexical(dd_string_cstr("/x//y"), &arena, &out));
	DD_EXPECT_STR(t, "/x/y", out);
	DD_EXPECT(t, sys_path_lexical(dd_string_make(NULL, 0), &arena, &out));
	DD_EXPECT_EQ_U64(t, 0, out.len);
	// A relative path is made absolute by the working folder, and keeps its own parts.
	DD_EXPECT(t, sys_path_lexical(dd_string_cstr(leaf), &arena, &out));
	DD_EXPECT(t, out.len > sizeof leaf - 1 && out.p[0] == '/');
	DD_EXPECT(t, out.len > sizeof leaf - 1 && memcmp(out.p + out.len - (sizeof leaf - 1), leaf, sizeof leaf - 1) == 0);
	dd_arena_free(&arena);
}

// The trash and storage rules on mount tables of their own: a home on the root's ext4 beside a network share, a Windows
// drive under WSL and a FUSE client, and a home that is itself a network share. Golden cases: the answers an earlier
// implementation gave for the same mounts.
static void mount_trash_and_storage(dd_test* t)
{
	static const char remotes[] = "1 0 8:1 / / rw,relatime - ext4 /dev/sda1 rw\n"
								  "2 1 0:50 / /srv/nfs rw,relatime - nfs4 server:/export rw\n"
								  "3 1 0:51 / /mnt/c rw,noatime - 9p C:\\134 rw,dirsync,aname=drvfs;path=C:\\134\n"
								  "4 1 0:52 / /mnt/ssh rw,relatime - fuse.sshfs me@host:/ rw\n";
	static const char network_home[] = "1 0 8:1 / / rw,relatime - ext4 /dev/sda1 rw\n"
									   "2 1 0:50 / /home/zac rw,relatime - nfs4 server:/home rw\n";
	dd_arena arena;
	dd_arena scratch;
	sys_trash_env env;
	sys_storage storage;
	sys_mounts mounts = {NULL, 0};
	memset(&env, 0, sizeof env);
	env.home = dd_string_cstr("/home/zac");
	dd_arena_init_growable(&arena, t->alloc, 0);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_mounts_parse(dd_string_cstr(remotes), &arena, &mounts)))
	{
		DD_EXPECT(t, sys_trash_can_in(mounts, &env, dd_string_cstr("/home/zac/Pictures/a.jpg"), &scratch));
		DD_EXPECT(t, !sys_trash_can_in(mounts, &env, dd_string_cstr("/srv/nfs/photos/a.jpg"), &scratch));
		DD_EXPECT(t, !sys_trash_can_in(mounts, &env, dd_string_cstr("/mnt/ssh/photos"), &scratch));
		DD_EXPECT(t, !sys_trash_can_in(mounts, &env, dd_string_cstr("/mnt/c/Users/zac/a.txt"), &scratch));
		sys_storage_on(mounts, dd_string_cstr("/srv/nfs/photos"), 0, &scratch, &storage);
		DD_EXPECT(t, storage.network);
		sys_storage_on(mounts, dd_string_cstr("/mnt/ssh/photos"), 0, &scratch, &storage);
		DD_EXPECT(t, storage.network);
		sys_storage_on(mounts, dd_string_cstr("/mnt/c/Users"), 0, &scratch, &storage);
		DD_EXPECT(t, !storage.network);
		sys_storage_on(mounts, dd_string_cstr("/home/zac/Pictures"), 0, &scratch, &storage);
		DD_EXPECT(t, !storage.network);
	}
	if (DD_EXPECT_OK(t, sys_mounts_parse(dd_string_cstr(network_home), &arena, &mounts)))
	{
		// An item on the home trash's own mount can be trashed, though the mount is a network's.
		DD_EXPECT(t, sys_trash_can_in(mounts, &env, dd_string_cstr("/home/zac/Pictures/a.jpg"), &scratch));
		sys_storage_on(mounts, dd_string_cstr("/home/zac/Pictures"), 0, &scratch, &storage);
		DD_EXPECT(t, storage.network);
	}
	if (DD_EXPECT_OK(t, sys_mounts_parse(dd_string_make(NULL, 0), &arena, &mounts)))
	{
		// With no mount table no trash is promised, and no network is claimed.
		DD_EXPECT(t, !sys_trash_can_in(mounts, &env, dd_string_cstr("/home/zac/Pictures/a.jpg"), &scratch));
		sys_storage_on(mounts, dd_string_cstr("/home/zac/Pictures"), 0, &scratch, &storage);
		DD_EXPECT(t, !storage.network);
	}
	// Each answer gave its scratch back.
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

static const dd_test_case mount_cases[] = {
	{"fields", mount_fields},
	{"kinds", mount_kinds},
	{"find", mount_find},
	{"lexical", mount_lexical},
	{"trash_and_storage", mount_trash_and_storage},
};

const dd_test_suite files_platform_suite = {"mount", mount_cases, sizeof mount_cases / sizeof mount_cases[0]};
