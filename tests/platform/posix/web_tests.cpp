// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the POSIX web client does beyond the contract every backend shares: what counts as a connection,
// connections reused and hosts shared between threads, the proxy the environment names, a server that goes quiet,
// and downloads held to the digest their publisher serves.

#include "web_internal.h"
#include "test.h"
#include "platform/test_support.h"
#include "platform/loopback_http.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <array>
#include <atomic>
#include <cstdlib>
#include <optional>
#include <set>
#include <thread>

using namespace std::literals;

namespace
{
	// SHA-256 of "abc", from FIPS 180-2's own examples, so the digest a download is held to does not come from the
	// code that checks it.
	constexpr std::string_view abc_digest = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

	constexpr unsigned int up = IFF_UP | IFF_RUNNING;

	// A list of interfaces made by hand: each has the flags and the address text it is given, or no address.
	class fake_interfaces
	{
		std::array<ifaddrs, 8> _entries{};
		std::array<sockaddr_storage, 8> _addresses{};
		size_t _count = 0;

	public:
		fake_interfaces& add(const unsigned int flags, const char* address = nullptr, const int family = 0)
		{
			auto& entry = _entries[_count];
			auto& storage = _addresses[_count];
			entry.ifa_name = const_cast<char*>("fake");
			entry.ifa_flags = flags;

			if (address != nullptr)
			{
				const auto is_v6 = std::string_view(address).contains(':');
				storage.ss_family = static_cast<sa_family_t>(is_v6 ? AF_INET6 : AF_INET);
				auto* const bytes = is_v6 ? static_cast<void*>(&reinterpret_cast<sockaddr_in6*>(&storage)->sin6_addr)
				                          : static_cast<void*>(&reinterpret_cast<sockaddr_in*>(&storage)->sin_addr);
				assert_equal(1, ::inet_pton(is_v6 ? AF_INET6 : AF_INET, address, bytes), "the address is valid");
				entry.ifa_addr = reinterpret_cast<sockaddr*>(&storage);
			}
			else if (family != 0)
			{
				storage.ss_family = static_cast<sa_family_t>(family);
				entry.ifa_addr = reinterpret_cast<sockaddr*>(&storage);
			}

			if (_count > 0) _entries[_count - 1].ifa_next = &entry;
			++_count;
			return *this;
		}

		const ifaddrs* head() const { return _count == 0 ? nullptr : _entries.data(); }
	};

	bool online(const fake_interfaces& interfaces)
	{
		return platform::posix_detail::has_online_interface(interfaces.head());
	}

	class scoped_environment
	{
		std::vector<std::pair<std::string, std::optional<std::string>>> _saved;

	public:
		scoped_environment() = default;
		scoped_environment(const scoped_environment&) = delete;
		scoped_environment& operator=(const scoped_environment&) = delete;

		// An empty value removes the variable for as long as this lives.
		void set(const std::string& name, const std::string& value)
		{
			const auto* const old = std::getenv(name.c_str());
			_saved.emplace_back(name, old ? std::optional(std::string(old)) : std::nullopt);

			if (value.empty()) ::unsetenv(name.c_str());
			else ::setenv(name.c_str(), value.c_str(), 1);
		}

		~scoped_environment()
		{
			for (auto it = _saved.rbegin(); it != _saved.rend(); ++it)
			{
				if (it->second) ::setenv(it->first.c_str(), it->second->c_str(), 1);
				else ::unsetenv(it->first.c_str());
			}
		}
	};

	platform::web_host_ptr connect_to(const loopback::server& server)
	{
		assert_equal(true, server.listening(), "the loopback server listens");
		const auto host = platform::connect_to_host("127.0.0.1", false, server.port());
		assert_equal(true, host != nullptr, "connected");
		return host;
	}

	struct download_result
	{
		int calls = 0;
		core::file_path path;
	};

	download_result download(const platform::web_host_ptr& host, const std::string_view name,
	                         const core::folder_path& folder)
	{
		download_result result;
		platform::posix_detail::download_and_verify_to(host, name, folder, [&](const core::file_path path)
		{
			++result.calls;
			result.path = path;
		});
		return result;
	}

	size_t files_in(const core::folder_path& folder)
	{
		return platform::iterate_file_items(folder, true).files.size();
	}

	void should_tell_a_connection_from_its_absence()
	{
		assert_equal(false, online(fake_interfaces{}), "no interfaces, no connection");
		assert_equal(false, online(fake_interfaces().add(up | IFF_LOOPBACK, "127.0.0.1")),
		             "the loopback is not a way out");
		assert_equal(true, online(fake_interfaces().add(up, "192.168.1.20")), "an address on a running interface");
		assert_equal(true, online(fake_interfaces().add(up, "2001:db8::1")), "an IPv6 address");
		assert_equal(true, online(fake_interfaces().add(up, "fd00::5")), "a unique local address is a network too");

		assert_equal(false, online(fake_interfaces().add(IFF_UP, "192.168.1.20")), "a cable pulled out");
		assert_equal(false, online(fake_interfaces().add(IFF_RUNNING, "192.168.1.20")), "an interface that is down");
		assert_equal(false, online(fake_interfaces().add(up)), "no address");
#ifdef AF_PACKET
		constexpr int hardware_family = AF_PACKET;
#else
		constexpr int hardware_family = AF_LINK;
#endif
		assert_equal(false, online(fake_interfaces().add(up, nullptr, hardware_family)),
		             "a hardware address is not one");
		assert_equal(false, online(fake_interfaces().add(up, "169.254.3.4")), "the address nothing assigned");
		assert_equal(false, online(fake_interfaces().add(up, "fe80::1")), "the address every interface has");
		assert_equal(false, online(fake_interfaces().add(up, "0.0.0.0")), "an unspecified address");
		assert_equal(false, online(fake_interfaces().add(up, "::")), "an unspecified IPv6 address");

		assert_equal(true,
		             online(fake_interfaces()
		                        .add(up | IFF_LOOPBACK, "127.0.0.1")
		                        .add(IFF_UP, "172.17.0.1")
		                        .add(up, "fe80::2")
		                        .add(up, "10.0.0.7")),
		             "any one of the interfaces is enough");

		// The real answer is quick however the network is: callers ask it before every piece of network work. A call
		// that waited on the network would take far longer than this between a hundred.
		const auto started = core::now_ms();
		for (auto i = 0; i < 100; ++i) platform::is_online();
		assert_equal(true, core::now_ms() - started < 5000, "asking a hundred times takes no time");
	}

	void should_reuse_a_connection_and_share_a_host_between_threads()
	{
		loopback::server server;
		server.respond("/hi", {loopback::http_response(200, "OK", "hi", {}, true), 0, true});
		const auto host = connect_to(server);

		platform::web_request get;
		get.path = "/hi";
		for (auto i = 0; i < 3; ++i) assert_equal(200, platform::send_request(host, get).status_code, "a request");
		const auto sequential = server.requests();
		assert_equal(3, static_cast<int>(sequential.size()), "three requests");
		assert_equal(true,
		             sequential[0].connection == sequential[1].connection &&
		                 sequential[1].connection == sequential[2].connection,
		             "one after another they share a connection");

		// Threads that share a host never share a handle while they overlap, so each request is whole.
		constexpr auto workers = 4;
		constexpr auto each = 10;
		std::atomic<int> answered = 0;
		std::vector<std::thread> threads;
		threads.reserve(workers);

		for (auto w = 0; w < workers; ++w)
		{
			threads.emplace_back([&]
			{
				for (auto i = 0; i < each; ++i)
				{
					const auto r = platform::send_request(host, get);
					if (r.status_code == 200 && r.body == "hi") ++answered;
				}
			});
		}

		for (auto& t : threads) t.join();
		assert_equal(workers * each, answered.load(), "every overlapping request was answered whole");

		std::set<int> connections;
		for (const auto& request : server.requests()) connections.insert(request.connection);
		assert_equal(true, connections.size() <= static_cast<size_t>(workers),
		             "and at most a connection each was made for them");
	}

	void should_not_wait_for_a_server_to_agree_to_a_large_post()
	{
		loopback::server server;
		const auto host = connect_to(server);

		const auto big = temps.next_path(".bin");
		write_test_file(big, std::string(2u << 20, 'x'));
		platform::web_request upload;
		upload.verb = platform::web_request_verb::post;
		upload.path = "/upload";
		upload.form_data = {{"k", "v"}};
		upload.file_form_data_name = "ff";
		upload.file_name = "big.bin";
		upload.file_path = big;
		const auto r = platform::send_request(host, upload);

		assert_equal(404, r.status_code, "the upload was answered");
		assert_equal(true, server.last().body.size() > (2u << 20), "whole");
		assert_equal(true, loopback::header_value(server.last(), "Expect").empty(), "without asking to continue");
	}

	void should_use_the_proxy_the_environment_names_but_never_for_this_machine()
	{
		loopback::server proxy;
		proxy.respond("http://example.invalid/hello", {loopback::http_response(200, "OK", "via the proxy")});
		loopback::server direct;
		direct.respond("/hello", {loopback::http_response(200, "OK", "direct")});
		assert_equal(true, proxy.listening() && direct.listening(), "the servers listen");

		scoped_environment environment;
		environment.set("http_proxy", std::format("http://127.0.0.1:{}", proxy.port()));
		for (const auto* name : {"HTTP_PROXY", "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY"})
			environment.set(name, "");

		platform::web_request get;
		get.path = "/hello";

		const auto remote = platform::connect_to_host("example.invalid", false);
		assert_equal(true, remote != nullptr, "a host that is not here");
		auto r = platform::send_request(remote, get);
		assert_equal(200, r.status_code, "reached through the proxy");
		assert_equal_strict("via the proxy", r.body, "which answered");
		assert_equal_strict("GET http://example.invalid/hello HTTP/1.1", proxy.last().request_line,
		                    "with the whole address, as a proxy is asked");

		// A proxy cannot reach what is on this machine except through its own, so nothing here is sent to it.
		const auto proxied_before = proxy.requests().size();
		r = platform::send_request(connect_to(direct), get);
		assert_equal(200, r.status_code, "a server on the loopback");
		assert_equal_strict("direct", r.body, "answers for itself");
		assert_equal(true, proxy.requests().size() == proxied_before, "and the proxy was not asked");
	}

	void should_give_up_on_a_server_that_goes_quiet()
	{
		loopback::server server;
		server.respond("/slow", {loopback::http_response(200, "OK", "late"), 20000});
		const auto host = connect_to(server);

		platform::posix_detail::test_set_web_timeouts(0, 1);
		const core::scope_exit restore([] { platform::posix_detail::test_set_web_timeouts(0, 0); });

		platform::web_request get;
		get.path = "/slow";
		const auto started = core::now_ms();
		const auto r = platform::send_request(host, get);
		const auto waited = core::now_ms() - started;

		assert_equal(0, r.status_code, "a server that says nothing has no response");
		assert_equal(true, r.body.empty(), "nor a body");
		assert_equal(true, waited < 10000, "and was not waited on for its answer");
	}

	// WinINet can report a chunked body that never ends as a whole one; libcurl cannot, and a download the server
	// did not finish must not be taken for the file.
	void should_answer_a_chunked_body_cut_short_with_no_response()
	{
		loopback::server server;
		server.respond("/chunked",
		               {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n5\r\nhello\r\n"});
		const auto host = connect_to(server);

		platform::web_request get;
		get.path = "/chunked";
		auto r = platform::send_request(host, get);
		assert_equal(0, r.status_code, "a chunked body that does not end has no status");
		assert_equal(true, r.body.empty(), "nor a body");

		const auto download = temps.next_path(".bin");
		get.download_file_path = download;
		r = platform::send_request(host, get);
		assert_equal(0, r.status_code, "nor does a download of one");
		assert_equal(false, platform::exists(download), "and it leaves no file");
	}

	void should_hold_a_download_to_its_published_digest()
	{
		loopback::server server;
		const auto sums = std::format("{}  app.bin\n", abc_digest);
		server.respond("/app.bin", {loopback::http_response(200, "OK", "abc")});
		server.respond("/app.bin.sha256", {loopback::http_response(200, "OK", sums)});
		const auto host = connect_to(server);

		// A folder that is not there yet is made once the digest is in hand, and holds the file alone.
		const auto folder = temps.folder().combine("downloads");
		auto result = download(host, "app.bin", folder);
		assert_equal(1, result.calls, "the caller is told once");
		assert_equal_strict(folder.combine_file("app.bin").str(), result.path.str(), "of where the file is");
		assert_equal_strict("abc", read_test_file(result.path), "which is the file published");
		assert_equal(1, static_cast<int>(files_in(folder)), "and nothing else is left beside it");
		assert_equal(true, server.requests().size() == 2 && server.requests()[0].request_line.contains(".sha256"),
		             "the digest was asked for first");

		// A file that is not the one published is not handed over, and the one already there is not replaced.
		server.respond("/wrong.bin", {loopback::http_response(200, "OK", "abd")});
		server.respond("/wrong.bin.sha256", {loopback::http_response(200, "OK", std::string(abc_digest))});
		write_test_file(folder.combine_file("wrong.bin"), "earlier");
		result = download(host, "wrong.bin", folder);
		assert_equal(1, result.calls, "a failure is told once as well");
		assert_equal(true, result.path.is_empty(), "with no path");
		assert_equal_strict("earlier", read_test_file(folder.combine_file("wrong.bin")), "the earlier file stands");
		assert_equal(2, static_cast<int>(files_in(folder)), "and the wrong bytes are gone");

		// Nothing is asked for where no digest is published, or one cannot be read.
		const auto asked = server.requests().size();
		result = download(host, "unpublished.bin", folder);
		assert_equal(true, result.calls == 1 && result.path.is_empty(), "no digest, no download");
		assert_equal(true, server.requests().size() == asked + 1, "and the file was not asked for");

		server.respond("/short-digest.bin.sha256", {loopback::http_response(200, "OK", abc_digest.substr(1))});
		server.respond("/not-hex.bin.sha256",
		               {loopback::http_response(200, "OK", std::format("{}g", abc_digest.substr(0, 63)))});
		server.respond("/empty-digest.bin.sha256", {loopback::http_response(200, "OK", "")});
		for (const auto name : {"short-digest.bin", "not-hex.bin", "empty-digest.bin"})
		{
			server.respond(std::format("/{}", name), {loopback::http_response(200, "OK", "abc")});
			result = download(host, name, folder);
			assert_equal(true, result.calls == 1 && result.path.is_empty(), name);
		}

		// A transfer that fails is a download that did not happen.
		server.respond("/missing.bin.sha256", {loopback::http_response(200, "OK", sums)});
		result = download(host, "missing.bin", folder);
		assert_equal(true, result.calls == 1 && result.path.is_empty(), "a file the server does not have");

		server.respond("/cut.bin.sha256", {loopback::http_response(200, "OK", sums)});
		server.respond("/cut.bin", {"HTTP/1.1 200 OK\r\nContent-Length: 100\r\nConnection: close\r\n\r\nabc"});
		result = download(host, "cut.bin", folder);
		assert_equal(true, result.calls == 1 && result.path.is_empty(), "a file cut short");
		assert_equal(2, static_cast<int>(files_in(folder)), "leaves nothing in the folder");

		// A name is a file's, not a way to another folder or a request for something else.
		const auto before = server.requests().size();
		for (const auto name : {"../app.bin", "a/app.bin", "", "..", "."})
		{
			result = download(host, name, folder);
			assert_equal(true, result.calls == 1 && result.path.is_empty(), name);
		}
		assert_equal(true, server.requests().size() == before, "and none of them reached the server");

		result = download(nullptr, "app.bin", folder);
		assert_equal(true, result.calls == 1 && result.path.is_empty(), "without a host there is nothing to do");
	}
}

void register_posix_web_tests(test_registry& tests)
{
	tests.add("Should tell a connection from its absence"s, should_tell_a_connection_from_its_absence);
	tests.add("Should reuse a connection and share a host between threads"s,
	          should_reuse_a_connection_and_share_a_host_between_threads);
	tests.add("Should not wait for a server to agree to a large post"s,
	          should_not_wait_for_a_server_to_agree_to_a_large_post);
	tests.add("Should use the proxy the environment names but never for this machine"s,
	          should_use_the_proxy_the_environment_names_but_never_for_this_machine);
	tests.add("Should give up on a server that goes quiet"s, should_give_up_on_a_server_that_goes_quiet);
	tests.add("Should answer a chunked body cut short with no response"s,
	          should_answer_a_chunked_body_cut_short_with_no_response);
	tests.add("Should hold a download to its published digest"s, should_hold_a_download_to_its_published_digest);
}
