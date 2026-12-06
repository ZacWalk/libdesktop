// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The folder Linux keeps instance sockets and locks in: $XDG_RUNTIME_DIR, the folder Flatpak shares among an
// application's instances, or a private folder in /tmp where neither will do; and a socket put where its path fits.

#include "desktop_internal.h"
#include "platform/posix/environment_override.h"
#include "platform/posix/instance_support.h"
#include "platform/test_support.h"
#include "test.h"

#include <sys/stat.h>
#include <unistd.h>

using namespace instance_support;

namespace
{
	void should_find_the_runtime_folder()
	{
		const auto base = temps.next_folder("runtime");
		const auto private_base = std::string(base.text()) + "/private";
		assert_equal(0, ::mkdir(private_base.c_str(), 0700), "a private runtime folder is made");
		const auto fallback = std::format("/tmp/libdesktop-{}", ::geteuid());

		const environment_override flatpak("FLATPAK_ID", nullptr);
		{
			const environment_override runtime("XDG_RUNTIME_DIR", private_base.c_str());
			assert_equal_strict(private_base, platform::posix_detail::runtime_folder(), "$XDG_RUNTIME_DIR is used");

			// Flatpak shares one folder among the instances of an app, and a name that would leave it is no app.
			const auto shared = private_base + "/app/org.test.App";
			assert_equal(0, ::mkdir((private_base + "/app").c_str(), 0700), "the app folder's parent is made");
			assert_equal(0, ::mkdir(shared.c_str(), 0755), "and the app's folder");
			{
				const environment_override app("FLATPAK_ID", "org.test.App");
				assert_equal_strict(shared, platform::posix_detail::runtime_folder(), "the app's folder is used");
			}
			{
				const environment_override app("FLATPAK_ID", "../private");
				assert_equal_strict(private_base, platform::posix_detail::runtime_folder(),
				                    "a name with a slash is not");
			}
			{
				const environment_override app("FLATPAK_ID", "org.test.Missing");
				assert_equal_strict(private_base, platform::posix_detail::runtime_folder(),
				                    "nor is an app with no folder");
			}

			assert_equal(0, ::chmod(private_base.c_str(), 0755), "the runtime folder is opened to others");
			assert_equal_strict(fallback, platform::posix_detail::runtime_folder(),
			                    "one that others can use is not used");
			::chmod(private_base.c_str(), 0700);
		}
		{
			const environment_override runtime("XDG_RUNTIME_DIR", "relative/folder");
			assert_equal_strict(fallback, platform::posix_detail::runtime_folder(), "a relative path is not used");
		}
		{
			const environment_override runtime("XDG_RUNTIME_DIR", (private_base + "/missing").c_str());
			assert_equal_strict(fallback, platform::posix_detail::runtime_folder(),
			                    "a folder that is not there is not");
		}
		{
			const environment_override runtime("XDG_RUNTIME_DIR", nullptr);
			assert_equal_strict(fallback, platform::posix_detail::runtime_folder(),
			                    "with none set, a folder of the user's");
			struct stat info{};
			assert_equal(true,
			             ::stat(fallback.c_str(), &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() &&
			                 (info.st_mode & 077) == 0,
			             "which only the user can use");
		}
	}

	void should_put_a_socket_where_its_path_fits()
	{
		// A runtime folder so deep that a socket's name does not fit beneath it, and private, as a runtime folder must
		// be, however deep the run's own folder already is.
		auto folder = std::string(temps.next_folder("deep-runtime").text());
		do
		{
			folder += "/" + std::string(40, 'r');
			assert_equal(0, ::mkdir(folder.c_str(), 0700), "a deeper folder is made");
		} while (folder.size() < 100);
		const environment_override flatpak("FLATPAK_ID", nullptr);
		const environment_override runtime("XDG_RUNTIME_DIR", folder.c_str());
		const auto temporary = std::format("/tmp/libdesktop-{}/", ::geteuid());

		const auto name = receiver_name();
		assert_equal_strict(folder, platform::posix_detail::runtime_folder(), "the deep folder is the runtime folder");
		assert_equal(true, platform::posix_detail::instance_socket_path(name).starts_with(temporary),
		             "but a socket goes where its path fits");

		auto listener = platform::receive_instance_requests(name, [](const auto&) { return true; });
		assert_equal(true, listener.receiver != nullptr, "a receiver listens there");
		sender request(name, requested_files());
		assert_equal(true, request.wait().status == platform::instance_request_status::accepted, "and receives");

		auto signals = 0;
		const core::scope_exit forget([&] { platform::register_instance_signal(name, [] {}); });
		assert_equal(true, platform::register_instance_signal(name, [&] { ++signals; }), "a signal is registered");
		assert_equal(true, platform::signal_existing_instance(name), "and reaches its listener");
		pump_until([&] { return signals == 1; });
		assert_equal(1, signals, "wherever it is");
	}

	void should_keep_instance_locks_in_the_runtime_folder()
	{
		const auto base = temps.next_folder("locks");
		const auto private_base = std::string(base.text()) + "/private";
		assert_equal(0, ::mkdir(private_base.c_str(), 0700), "a private runtime folder is made");
		const environment_override flatpak("FLATPAK_ID", nullptr);
		const environment_override runtime("XDG_RUNTIME_DIR", private_base.c_str());

		const auto name = receiver_name();
		const auto lock = platform::try_lock_instance(name);
		assert_equal(true, lock.lock != nullptr, "the lock is taken");
		bool in_folder = false;
		for (const auto& file : std::filesystem::directory_iterator(private_base))
			in_folder = in_folder || file.path().filename().string().starts_with("libdesktop-instance-");
		assert_equal(true, in_folder, "in the runtime folder");
		assert_equal(true, platform::try_lock_instance(name).already_running, "and held there");
	}
}

void register_runtime_folder_tests(test_registry& tests)
{
	tests.add("Should find the runtime folder", should_find_the_runtime_folder);
	tests.add("Should put a socket where its path fits", should_put_a_socket_where_its_path_fits);
	tests.add("Should keep instance locks in the runtime folder", should_keep_instance_locks_in_the_runtime_folder);
}
