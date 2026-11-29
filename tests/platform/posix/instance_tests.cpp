// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Instance requests and signals between a receiver and a sender in one process, stale sockets, malformed
// frames and bounded waits, the descriptors they leave, and the startup scope. Where the folder their sockets live in
// comes from is tested with each system's backend.

#include "desktop_internal.h"
#include "instance_support.h"
#include "platform/test_support.h"
#include "system.h"
#include "test.h"

#include <atomic>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;
using namespace instance_support;

namespace
{
	// What a child process writes, read on a thread of its own so that this one can pump while it waits.
	class child_output
	{
		std::mutex _mutex;
		std::string _text;
		std::atomic_bool _ended = false;
		std::jthread _reader;

	public:
		explicit child_output(const platform::process_ptr& child)
		{
			_reader = std::jthread([this, child]
			{
				std::array<char, 256> buffer{};
				for (;;)
				{
					const auto count = platform::process_read(child, buffer.data(), buffer.size());
					if (count == 0) break;
					std::lock_guard lock(_mutex);
					_text.append(buffer.data(), count);
				}
				_ended = true;
			});
		}

		std::string text()
		{
			std::lock_guard lock(_mutex);
			return _text;
		}

		bool ended() const { return _ended; }
	};

	platform::process_ptr start_child(const std::string_view mode, const std::string& name)
	{
		platform::process_options options;
		options.exe = platform::running_app_path().str();
		options.args = {std::string(mode), name};
		return platform::process_spawn(options);
	}

	int connect_raw(const std::string& path)
	{
		sockaddr_un address{};
		address.sun_family = AF_UNIX;
		std::memcpy(address.sun_path, path.c_str(), std::min(path.size(), sizeof(address.sun_path) - 1));
		const auto connection = platform::sys::unix_socket(SOCK_STREAM, false);
		if (connection >= 0 && ::connect(connection, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
		{
			::close(connection);
			return -1;
		}
		return connection;
	}

	void append_u32(std::string& out, const uint32_t value)
	{
		for (auto shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((value >> shift) & 0xFF));
	}

	// A request as the protocol writes it: tag, length of what follows, then each path's length and bytes.
	std::string frame(const std::vector<std::string_view>& paths, const std::string_view tag = "LDI\x01")
	{
		std::string payload;
		for (const auto path : paths)
		{
			append_u32(payload, static_cast<uint32_t>(path.size()));
			payload += path;
		}
		std::string result(tag);
		append_u32(result, static_cast<uint32_t>(payload.size()));
		return result + payload;
	}

	enum class reply_kind
	{
		declined,
		accepted,
		closed,
		none
	};

	// What the receiver answers on a connection, pumping this thread's UI tasks while it waits for one.
	reply_kind read_reply(const int connection, const bool pump)
	{
		const auto deadline = steady_clock::now() + 10s;
		while (steady_clock::now() < deadline)
		{
			if (pump) platform::pump_ui_tasks(5ms);
			pollfd event{connection, POLLIN, 0};
			if (::poll(&event, 1, pump ? 0 : 50) <= 0) continue;

			uint8_t answer = 0;
			const auto count = ::recv(connection, &answer, 1, 0);
			if (count == 1) return answer != 0 ? reply_kind::accepted : reply_kind::declined;
			return reply_kind::closed;
		}
		return reply_kind::none;
	}

	bool is_socket(const std::string& path)
	{
		struct stat info{};
		return ::lstat(path.c_str(), &info) == 0 && S_ISSOCK(info.st_mode);
	}

	void should_forward_files_to_the_running_instance()
	{
		const auto name = receiver_name();
		std::vector<core::file_path> received;
		std::thread::id handler_thread;
		auto calls = 0;
		auto listener = platform::receive_instance_requests(name, [&](auto files)
		{
			received = std::move(files);
			handler_thread = std::this_thread::get_id();
			++calls;
			return true;
		});
		assert_equal(true, listener.receiver != nullptr && listener.error.empty(), "the receiver owns its name");
		assert_equal(true, platform::can_receive_instance_requests(), "the backend receives instance requests");

		const auto duplicate = platform::receive_instance_requests(name, [](const auto&) { return true; });
		assert_equal(true, duplicate.already_running && !duplicate.receiver && duplicate.error.empty(),
		             "a concurrent receiver cannot take the name");
		auto other = platform::receive_instance_requests(name + "-other", [](const auto&) { return false; });
		assert_equal(true, other.receiver != nullptr, "another name is independent");

		sender request(name, requested_files());
		const auto& result = request.wait();
		assert_equal(true, result.status == platform::instance_request_status::accepted && result.error.empty(),
		             "the sender sees the handler's acceptance");
		assert_equal(1, calls, "the handler sees the request once");
		assert_equal(true, std::ranges::equal(received, requested_files()),
		             "spaces, Unicode and file order survive the socket");
		assert_equal(true, handler_thread == std::this_thread::get_id(), "the thread that pumps owns acceptance");

		sender activation(name, {});
		assert_equal(true, activation.wait().status == platform::instance_request_status::accepted,
		             "an empty list requests activation alone");
		assert_equal(true, received.empty(), "and reaches the handler as an empty list");

		listener.receiver.reset();
		const auto missing = platform::send_instance_request(name, {}, 0ms);
		assert_equal(true, missing.status == platform::instance_request_status::not_running,
		             "destruction removes the receiver");
		assert_equal(false, is_socket(platform::posix_detail::instance_socket_path(name)), "and its socket's file");
		auto reacquired = platform::receive_instance_requests(name, [](const auto&) { return true; });
		assert_equal(true, reacquired.receiver != nullptr, "destruction releases the claim");
	}

	void should_decline_and_refuse_requests()
	{
		const auto name = receiver_name();
		auto calls = 0;
		auto listener = platform::receive_instance_requests(name, [&](const auto&)
		{
			++calls;
			return false;
		});
		assert_equal(true, listener.receiver != nullptr, "the receiver starts");

		sender declined(name, requested_files());
		assert_equal(true, declined.wait().status == platform::instance_request_status::declined,
		             "the sender sees a policy refusal");
		assert_equal(1, calls, "the handler saw the valid request once");

		const std::array relative{core::file_path("relative.jpg")};
		const auto invalid = platform::send_instance_request(name, relative);
		assert_equal(true, invalid.status == platform::instance_request_status::failed && !invalid.error.empty(),
		             "a relative path is not sent");
		const std::array not_utf8{core::file_path("/tmp/\xff\xfe.jpg")};
		assert_equal(true,
		             platform::send_instance_request(name, not_utf8).status ==
		                 platform::instance_request_status::failed,
		             "nor is a name that is not UTF-8");
		const std::vector excessive(257, requested_files().front());
		assert_equal(true,
		             platform::send_instance_request(name, excessive).status ==
		                 platform::instance_request_status::failed,
		             "the request has a bounded file count");
		assert_equal(1, calls, "an invalid request does not reach application code");

		assert_equal(true,
		             platform::send_instance_request("bad/name", {}).status ==
		                 platform::instance_request_status::failed,
		             "an invalid name is not sent to");
		const auto bad_name = platform::receive_instance_requests("bad/name", [](const auto&) { return true; });
		assert_equal(true, !bad_name.receiver && !bad_name.error.empty(), "an invalid name reports failure");
		const auto no_handler = platform::receive_instance_requests(receiver_name(), {});
		assert_equal(true, !no_handler.receiver && !no_handler.error.empty(), "a receiver needs a handler");

		platform::instance_receiver_result off_thread;
		std::thread([&] {
			off_thread = platform::receive_instance_requests(receiver_name(), [](const auto&) { return true; });
		}).join();
		assert_equal(true, !off_thread.receiver && !off_thread.error.empty(), "a receiver belongs to the UI thread");
	}

	void should_recover_a_stale_instance_socket()
	{
		const auto name = receiver_name();
		const auto path = platform::posix_detail::instance_socket_path(name);
		assert_equal(false, path.empty(), "a socket path is found");

		// What a receiver that was killed leaves: a socket nothing listens on.
		sockaddr_un address{};
		address.sun_family = AF_UNIX;
		std::memcpy(address.sun_path, path.c_str(), path.size());
		const auto stale = platform::sys::unix_socket(SOCK_STREAM, false);
		assert_equal(true,
		             stale >= 0 && ::bind(stale, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
		             "a stale socket is left behind");
		::close(stale);
		const core::scope_exit remove_leftover([&] { ::unlink(path.c_str()); });
		assert_equal(true, is_socket(path), "its file remains");

		const auto missing = platform::send_instance_request(name, {}, 0ms);
		assert_equal(true, missing.status == platform::instance_request_status::not_running,
		             "a sender takes it for no receiver");

		auto listener = platform::receive_instance_requests(name, [](const auto&) { return true; });
		assert_equal(true, listener.receiver != nullptr && listener.error.empty(), "a receiver takes the name over it");
		sender request(name, requested_files());
		assert_equal(true, request.wait().status == platform::instance_request_status::accepted,
		             "and receives on the new socket");

		// What is not this user's socket is left alone, whatever its name.
		const auto occupied = receiver_name();
		const auto occupied_path = platform::posix_detail::instance_socket_path(occupied);
		const core::scope_exit remove_file([&] { ::unlink(occupied_path.c_str()); });
		write_test_file(core::file_path(occupied_path), "not a socket");
		const auto refused = platform::receive_instance_requests(occupied, [](const auto&) { return true; });
		assert_equal(true, !refused.receiver && !refused.already_running && !refused.error.empty(),
		             "a file that is not a socket is not taken for a stale one");
		assert_equal(true, platform::exists(core::file_path(occupied_path)), "and is not removed");
	}

	void should_report_no_receiver_without_waiting()
	{
		const auto name = receiver_name();
		const auto started = steady_clock::now();
		const auto result = platform::send_instance_request(name, requested_files());
		const auto elapsed = steady_clock::now() - started;
		assert_equal(true, result.status == platform::instance_request_status::not_running && !result.error.empty(),
		             "with no receiver there is none to send to");
		assert_equal(true, elapsed < 1s, "and the default timeout is not waited for");
		assert_equal(true,
		             platform::send_instance_request(name, {}, 0ms).status ==
		                 platform::instance_request_status::not_running,
		             "a zero timeout is the same");
	}

	void should_wait_for_a_receiver_that_is_starting()
	{
		const auto name = receiver_name();

		// A receiver has its claim before it has its socket.
		const auto claim = platform::try_lock_named_instance(
			std::format("libdesktop.request.{}.{}", ::geteuid(), name));
		assert_equal(true, claim.lock != nullptr, "the claim is free");

		const auto started = steady_clock::now();
		const auto result = platform::send_instance_request(name, {}, 150ms);
		const auto elapsed = steady_clock::now() - started;
		assert_equal(true, result.status == platform::instance_request_status::not_running, "no socket appears");
		assert_equal(true, elapsed >= 100ms, "but the sender waits out its timeout for one");
		assert_equal(true, elapsed < 3s, "and no longer");
	}

	void should_refuse_malformed_requests()
	{
		const auto name = receiver_name();
		auto calls = 0;
		auto listener = platform::receive_instance_requests(name, [&](const auto&)
		{
			++calls;
			return true;
		});
		assert_equal(true, listener.receiver != nullptr, "the receiver starts");
		const auto path = platform::posix_detail::instance_socket_path(name);

		const auto socket_mode = [&]
		{
			struct stat info{};
			::stat(path.c_str(), &info);
			return static_cast<int>(info.st_mode & 0777);
		};
		assert_equal(0600, socket_mode(), "the socket is the user's alone");

		const auto send_raw = [&](const std::string_view bytes, const bool close_after)
		{
			const auto connection = connect_raw(path);
			assert_equal(true, connection >= 0, "connects to the receiver");
			// NOLINTNEXTLINE(clang-analyzer-unix.StdCLibraryFunctions): assert_equal threw if it did not connect
			::send(connection, bytes.data(), bytes.size(), platform::sys::send_flags());
			if (close_after) ::shutdown(connection, SHUT_WR);
			const auto answer = read_reply(connection, false);
			::close(connection);
			return answer;
		};

		assert_equal(true, send_raw(frame({"/tmp/a.jpg"}, "XXXX"), true) == reply_kind::closed,
		             "an unknown protocol gets no answer");
		std::string oversize("LDI\x01");
		append_u32(oversize, 0x7fffffffu);
		assert_equal(true, send_raw(oversize, false) == reply_kind::declined, "a length past the bound is declined");
		assert_equal(true, send_raw(frame({"relative/file.jpg"}), false) == reply_kind::declined,
		             "a relative path is declined");
		assert_equal(true, send_raw(frame({"/tmp/\xff.jpg"}), false) == reply_kind::declined,
		             "so is a name that is not UTF-8");
		assert_equal(true, send_raw(frame({"-movie-render:project.dfv"}), false) == reply_kind::declined,
		             "and a switch");
		assert_equal(true, send_raw(frame({"/tmp/folder/"}), false) == reply_kind::declined,
		             "and a path that names no file");

		std::string overrun("LDI\x01");
		append_u32(overrun, 8);
		append_u32(overrun, 1000);
		append_u32(overrun, 0);
		assert_equal(true, send_raw(overrun, false) == reply_kind::declined,
		             "a path longer than the request is declined");
		assert_equal(true, send_raw(frame({"/tmp/a.jpg"}).substr(0, 12), true) == reply_kind::closed,
		             "a request cut short gets no answer");
		assert_equal(0, calls, "malformed requests never reach application code");

		const auto connection = connect_raw(path);
		assert_equal(true, connection >= 0, "connects once more");
		const core::scope_exit close_connection([connection] { ::close(connection); });
		const auto valid = frame({"/tmp/one.jpg", "/tmp/two files/two.jpg"});
		// NOLINTNEXTLINE(clang-analyzer-unix.StdCLibraryFunctions): assert_equal threw if it did not connect
		::send(connection, valid.data(), valid.size(), platform::sys::send_flags());

		// A sender that has written all it has is still waiting for its answer.
		::shutdown(connection, SHUT_WR);
		assert_equal(true, read_reply(connection, true) == reply_kind::accepted, "a well-formed request is accepted");
		assert_equal(1, calls, "and reaches the handler");
	}

	void should_forward_files_from_another_process()
	{
		const auto name = receiver_name();
		std::vector<core::file_path> received;
		auto calls = 0;
		auto listener = platform::receive_instance_requests(name, [&](auto files)
		{
			received = std::move(files);
			++calls;
			return true;
		});
		assert_equal(true, listener.receiver != nullptr, "the receiver starts");

		const auto child = start_child("--send-instance-test", name);
		assert_equal(true, child != nullptr, "a requesting program starts");
		const core::scope_exit end_child([&] { platform::process_terminate(child); });
		child_output output(child);
		pump_until([&] { return output.ended(); });

		assert_equal_strict("accepted\n", output.text(), "the other process", "sees the acceptance");
		assert_equal(1, calls, "the handler sees its request once");
		assert_equal(true, std::ranges::equal(received, requested_files()), "with its files intact");
	}

	void should_recover_what_a_killed_receiver_leaves()
	{
		const auto name = receiver_name();
		const auto child = start_child("--receive-instance-test", name);
		assert_equal(true, child != nullptr, "a receiving program starts");
		const core::scope_exit end_child([&] { platform::process_terminate(child); });
		child_output output(child);
		for (auto waited = 0; waited < 1000 && output.text() != "ready\n" && !output.ended(); ++waited)
			std::this_thread::sleep_for(10ms);
		assert_equal_strict("ready\n", output.text(), "the other process", "is receiving");

		const auto duplicate = platform::receive_instance_requests(name, [](const auto&) { return true; });
		assert_equal(true, duplicate.already_running && !duplicate.receiver && duplicate.error.empty(),
		             "another process's receiver holds the name");

		// That process pumps, so these are answered with this thread doing nothing.
		assert_equal(true,
		             platform::send_instance_request(name, requested_files()).status ==
		                 platform::instance_request_status::accepted,
		             "the other process accepts what its handler does");
		const std::array one{requested_files().front()};
		assert_equal(true,
		             platform::send_instance_request(name, one).status == platform::instance_request_status::declined,
		             "and declines what it does not");

		// Killed, it cannot clean up: its socket stays, and the kernel releases its claim.
		platform::process_terminate(child);
		const auto path = platform::posix_detail::instance_socket_path(name);
		assert_equal(true, is_socket(path), "the socket of a receiver that was killed remains");
		assert_equal(true,
		             platform::send_instance_request(name, {}, 0ms).status ==
		                 platform::instance_request_status::not_running,
		             "and is no receiver");

		auto recovered = platform::receive_instance_requests(name, [](const auto&) { return true; });
		assert_equal(true, recovered.receiver != nullptr && recovered.error.empty(), "a new receiver takes the name");
		sender request(name, requested_files());
		assert_equal(true, request.wait().status == platform::instance_request_status::accepted, "and receives");
	}

	void should_not_accept_a_request_its_sender_gave_up_on()
	{
		const auto name = receiver_name();
		auto calls = 0;
		auto listener = platform::receive_instance_requests(name, [&](const auto&)
		{
			++calls;
			return true;
		});
		assert_equal(true, listener.receiver != nullptr, "the receiver starts");

		// This thread does not pump while the sender waits, as one inside a long operation does not.
		platform::instance_request_result result;
		std::thread([&] { result = platform::send_instance_request(name, requested_files(), 50ms); }).join();
		assert_equal(true, result.status == platform::instance_request_status::timed_out && !result.error.empty(),
		             "an unresponsive receiver cannot hold the launcher");

		std::this_thread::sleep_for(100ms);
		platform::pump_ui_tasks();
		assert_equal(0, calls, "a request its sender reported as failed is not accepted afterwards");

		sender again(name, requested_files());
		assert_equal(true, again.wait().status == platform::instance_request_status::accepted,
		             "the receiver goes on to the next request");
		assert_equal(1, calls, "which the handler sees");
	}

	// /dev/fd lists the descriptors this process has open, on Linux as a link to /proc/self/fd.
	size_t open_descriptors()
	{
		std::error_code error;
		return static_cast<size_t>(std::distance(std::filesystem::directory_iterator("/dev/fd", error),
		                                         std::filesystem::directory_iterator{}));
	}

	void should_not_leak_descriptors()
	{
		const auto before = open_descriptors();
		for (auto round = 0; round < 10; ++round)
		{
			const auto name = receiver_name();
			auto calls = 0;
			auto listener = platform::receive_instance_requests(name, [&](const auto&)
			{
				++calls;
				return calls % 2 == 0;
			});
			assert_equal(true, listener.receiver != nullptr, "the receiver starts");

			sender accepted_or_declined(name, requested_files());
			accepted_or_declined.wait();
			sender other(name, requested_files());
			other.wait();

			// One its sender gave up on, one left waiting when the receiver went, and one never made.
			platform::instance_request_result result;
			std::thread([&] { result = platform::send_instance_request(name, requested_files(), 20ms); }).join();
			sender waiting(name, requested_files(), 200ms);
			std::this_thread::sleep_for(30ms);
			listener.receiver.reset();
			waiting.wait();
			platform::pump_ui_tasks();
		}
		assert_equal(true, open_descriptors() <= before, "requests and receivers leave no descriptor open");
	}

	void should_destroy_a_receiver_with_a_request_waiting()
	{
		const auto name = receiver_name();
		auto calls = 0;
		auto listener = platform::receive_instance_requests(name, [&](const auto&)
		{
			++calls;
			return true;
		});
		assert_equal(true, listener.receiver != nullptr, "the receiver starts");

		sender request(name, requested_files(), 5000ms);
		std::this_thread::sleep_for(100ms);

		const auto started = steady_clock::now();
		listener.receiver.reset();
		assert_equal(true, steady_clock::now() - started < 2s, "destruction does not wait for the UI thread");

		const auto& result = request.wait();
		assert_equal(true, result.status != platform::instance_request_status::accepted,
		             "a request the receiver went before answering is not reported as accepted");
		assert_equal(0, calls, "and the handler it left behind is not run");

		// Nor does it wait for a client that has begun a request and stopped.
		const auto stalled_name = receiver_name();
		auto stalled = platform::receive_instance_requests(stalled_name, [](const auto&) { return true; });
		assert_equal(true, stalled.receiver != nullptr, "another receiver starts");
		const auto connection = connect_raw(platform::posix_detail::instance_socket_path(stalled_name));
		assert_equal(true, connection >= 0, "a client connects");
		const core::scope_exit close_connection([connection] { ::close(connection); });
		// NOLINTNEXTLINE(clang-analyzer-unix.StdCLibraryFunctions): assert_equal threw if it did not connect
		::send(connection, "LD", 2, platform::sys::send_flags());
		std::this_thread::sleep_for(100ms);

		const auto stalled_started = steady_clock::now();
		stalled.receiver.reset();
		assert_equal(true, steady_clock::now() - stalled_started < 1s, "destruction does not wait for a client");
	}

	void should_signal_the_instance_that_registered()
	{
		const auto name = receiver_name();
		auto first = 0;
		auto second = 0;
		std::thread::id callback_thread;
		const core::scope_exit forget([&] { platform::register_instance_signal(name, [] {}); });

		assert_equal(false, platform::signal_existing_instance(name), "no one has registered the name");
		assert_equal(false, platform::register_instance_signal(name, {}), "a signal needs a callback");
		assert_equal(false, platform::register_instance_signal("bad/name", [] {}), "and a valid name");
		assert_equal(false, platform::signal_existing_instance("bad/name"), "which is the one signalled");

		assert_equal(true,
		             platform::register_instance_signal(name,
		                                                [&]
		{
			++first;
			callback_thread = std::this_thread::get_id();
		}),
		             "a name is registered");
		assert_equal(true, platform::signal_existing_instance(name), "a signal reaches the registrant");
		pump_until([&] { return first == 1; });
		assert_equal(1, first, "its callback runs");
		assert_equal(true, callback_thread == std::this_thread::get_id(), "on the thread that pumps the UI tasks");
		assert_equal(false, platform::signal_existing_instance(name + "-other"), "another name has no registrant");

		assert_equal(true, platform::register_instance_signal(name, [&] { ++second; }), "a name is registered again");
		assert_equal(true, platform::signal_existing_instance(name), "and signalled");
		pump_until([&] { return second == 1; });
		assert_equal(1, second, "the later callback replaces the earlier");
		assert_equal(1, first, "which is not run again");
	}

	void should_claim_the_startup_scope_once()
	{
		const auto lock_name = std::format("{}StartupScope", core::app_name());
		const core::scope_exit release([] { platform::release_startup_scope(); });

		{
			const auto other = platform::try_lock_named_instance(lock_name);
			assert_equal(true, other.lock != nullptr, "the scope is free");
			assert_equal(false, platform::claim_startup_scope(), "another holder keeps it from a claim");
		}

		assert_equal(true, platform::claim_startup_scope(), "a free scope is claimed");
		assert_equal(true, platform::claim_startup_scope(), "and a repeat by its owner is too");
		assert_equal(true, platform::try_lock_named_instance(lock_name).already_running, "while it is held");

		platform::release_startup_scope();
		assert_equal(true, platform::try_lock_named_instance(lock_name).lock != nullptr, "a release frees it");
		platform::release_startup_scope();
		assert_equal(true, platform::claim_startup_scope(), "and it can be claimed again");
	}
}

std::optional<int> run_instance_test_child(const int argc, char* argv[])
{
	if (argc != 3) return std::nullopt;
	const std::string_view mode = argv[1];

	if (mode == "--send-instance-test")
	{
		const auto result = platform::send_instance_request(argv[2], requested_files());
		const auto accepted = result.status == platform::instance_request_status::accepted;
		platform::write_stdout(accepted ? "accepted\n"
		                                : std::format("{} {}\n", static_cast<int>(result.status), result.error));
		return accepted ? 0 : 1;
	}

	// Receives for a minute at the most, as a test process that is killed does not leave this one running.
	if (mode == "--receive-instance-test")
	{
		const auto receiver = platform::receive_instance_requests(argv[2],
		                                                          [](const auto& files) { return files.size() == 2; });
		if (!receiver.receiver)
		{
			platform::write_stdout(std::format("failed {}\n", receiver.error));
			return 1;
		}
		platform::write_stdout("ready\n");
		const auto deadline = steady_clock::now() + 60s;
		while (steady_clock::now() < deadline) platform::pump_ui_tasks(50ms);
		return 0;
	}

	return std::nullopt;
}

void register_instance_tests(test_registry& tests)
{
	tests.add("Should forward files to the running instance", should_forward_files_to_the_running_instance);
	tests.add("Should decline and refuse requests", should_decline_and_refuse_requests);
	tests.add("Should recover a stale instance socket", should_recover_a_stale_instance_socket);
	tests.add("Should report no receiver without waiting", should_report_no_receiver_without_waiting);
	tests.add("Should wait for a receiver that is starting", should_wait_for_a_receiver_that_is_starting);
	tests.add("Should refuse malformed requests", should_refuse_malformed_requests);
	tests.add("Should forward files from another process", should_forward_files_from_another_process);
	tests.add("Should recover what a killed receiver leaves", should_recover_what_a_killed_receiver_leaves);
	tests.add("Should not accept a request its sender gave up on", should_not_accept_a_request_its_sender_gave_up_on);
	tests.add("Should destroy a receiver with a request waiting", should_destroy_a_receiver_with_a_request_waiting);
	tests.add("Should not leak descriptors", should_not_leak_descriptors);
	tests.add("Should signal the instance that registered", should_signal_the_instance_that_registered);
	tests.add("Should claim the startup scope once", should_claim_the_startup_scope_once);
}
