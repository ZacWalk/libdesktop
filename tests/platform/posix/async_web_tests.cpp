// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The asynchronous HTTP session against the scripted loopback server: its callbacks in order on the session's
// worker; an error status, a redirect, and what cannot be reached; a large body in pieces and a compressed one;
// cancellation before a request starts and part way through; stop() with requests in flight; and the policy it keeps
// with the synchronous client.

#include "libdesktop/platform.h"
#include "web_internal.h"
#include "test.h"
#include "platform/loopback_http.h"
#include "environment_override.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace std::literals;

namespace
{
	constexpr auto patience = 10s;

	// "hello, compressed world", gzipped.
	constexpr uint8_t gzip_body[] = {0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0xcb,
	                                 0x48, 0xcd, 0xc9, 0xc9, 0xd7, 0x51, 0x48, 0xce, 0xcf, 0x2d, 0x28,
	                                 0x4a, 0x2d, 0x2e, 0x4e, 0x4d, 0x51, 0x28, 0xcf, 0x2f, 0xca, 0x49,
	                                 0x01, 0x00, 0x08, 0x9e, 0x34, 0x35, 0x17, 0x00, 0x00, 0x00};

	// What one request's callbacks were given, in the order the worker made them.
	struct recording
	{
		std::mutex mutex;
		std::condition_variable changed;
		std::vector<std::string> events;
		int status = 0;
		std::string content_type;
		uint64_t content_length = 0;
		std::string body;
		int pieces = 0;
		std::string error;
		std::set<std::thread::id> threads;
		// Set once a cancel or a stop has returned: a callback that starts after it is counted.
		std::atomic<bool> is_closed = false;
		std::atomic<int> late = 0;

		template <typename Change> void note(const std::string_view event, const Change& change)
		{
			if (is_closed) ++late;
			{
				std::lock_guard lock(mutex);
				events.emplace_back(event);
				threads.insert(std::this_thread::get_id());
				change();
			}
			changed.notify_all();
		}

		// Called with the lock held.
		bool is_finished() const
		{
			return !events.empty() && (events.back() == "complete" || events.back() == "error");
		}

		template <typename Predicate> bool wait_until(const Predicate& predicate)
		{
			std::unique_lock lock(mutex);
			return changed.wait_for(lock, patience, [&] { return predicate(*this); });
		}

		bool wait_until_finished()
		{
			return wait_until([](const recording& r) { return r.is_finished(); });
		}

		std::string summary()
		{
			std::lock_guard lock(mutex);
			std::string text;
			for (const auto& event : events) text += text.empty() ? event : ", " + event;
			return error.empty() ? text : std::format("{} ({})", text, error);
		}
	};

	platform::async_http_callbacks record(const std::shared_ptr<recording>& r)
	{
		platform::async_http_callbacks callbacks;
		callbacks.on_headers = [r](const int status, std::string type, const uint64_t length)
		{
			r->note("headers", [&]
			{
				r->status = status;
				r->content_type = std::move(type);
				r->content_length = length;
			});
		};
		callbacks.on_data = [r](const uint8_t* const data, const size_t size)
		{
			r->note("data", [&]
			{
				r->body.append(reinterpret_cast<const char*>(data), size);
				++r->pieces;
			});
		};
		callbacks.on_complete = [r]
		{
			r->note("complete", [] {});
		};
		callbacks.on_error = [r](std::string error)
		{
			r->note("error", [&] { r->error = std::move(error); });
		};
		return callbacks;
	}

	// Headers, then any pieces of the body, then complete; or an error, after any of those or alone.
	bool in_order(const std::vector<std::string>& events)
	{
		if (events.empty() || (events.back() != "complete" && events.back() != "error")) return false;
		if (events.size() == 1) return events.back() == "error";
		return events.front() == "headers" &&
		       std::all_of(events.begin() + 1, events.end() - 1, [](const std::string& e) { return e == "data"; });
	}

	// The session lets go of what a request's callbacks hold once it has done with the request, so the recording is
	// the test's alone again.
	bool released(const std::shared_ptr<recording>& r)
	{
		const auto deadline = std::chrono::steady_clock::now() + patience;

		while (r.use_count() > 1)
		{
			if (std::chrono::steady_clock::now() > deadline) return false;
			std::this_thread::sleep_for(5ms);
		}

		return true;
	}

	std::string url_of(const loopback::server& server, const std::string_view path)
	{
		return std::format("http://127.0.0.1:{}{}", server.port(), path);
	}

	platform::async_http_session_ptr make_session(const std::string_view user_agent = "LibDesktop-Tests/2.0")
	{
		auto session = platform::create_async_http_session(user_agent);
		assert_equal(true, session != nullptr, "a session is made");
		return session;
	}

	std::shared_ptr<recording> fetch(platform::async_http_session& session, const std::string& url)
	{
		auto r = std::make_shared<recording>();
		const auto request = session.get(url, record(r));
		assert_equal(true, request != nullptr, url, "a request is made");
		assert_equal(true, r->wait_until_finished(), url, "and finishes");
		return r;
	}

	// Headers that promise twice what is sent at once; the rest follows after the delay given.
	loopback::response stalling(const int rest_delay_ms)
	{
		loopback::response stall;
		stall.raw = "HTTP/1.1 200 OK\r\nContent-Length: 2000\r\nConnection: close\r\n\r\n" + std::string(1000, 'a');
		stall.rest = std::string(1000, 'b');
		stall.rest_delay_ms = rest_delay_ms;
		return stall;
	}

	void should_call_back_in_order_on_its_worker()
	{
		loopback::server server;
		server.respond("/hello", {loopback::http_response(200, "OK", "hello world",
		                                                  "Content-Type: text/plain; charset=utf-8\r\n")});
		server.respond("/zipped",
		               {loopback::http_response(200, "OK",
		                                        {reinterpret_cast<const char*>(gzip_body), sizeof(gzip_body)},
		                                        "Content-Encoding: gzip\r\n")});
		const auto session = make_session();
		if (!session) return;

		const auto hello = fetch(*session, url_of(server, "/hello"));
		{
			std::lock_guard lock(hello->mutex);
			assert_equal(true, in_order(hello->events) && hello->events.back() == "complete",
			             "headers, the body, then complete");
			assert_equal(200, hello->status, "the status");
			assert_equal_strict("text/plain; charset=utf-8", hello->content_type, "the content type");
			assert_equal(uint64_t{11}, hello->content_length, "the length");
			assert_equal_strict("hello world", hello->body, "the body");
			assert_equal(true, hello->threads.size() == 1 && !hello->threads.contains(std::this_thread::get_id()),
			             "all made on one worker, not the caller's thread");
		}

		assert_equal_strict("GET /hello HTTP/1.1", server.last().request_line, "the request line");
		assert_equal_strict("LibDesktop-Tests/2.0", loopback::header_value(server.last(), "User-Agent"),
		                    "the agent it was given");

		const auto zipped = fetch(*session, url_of(server, "/zipped"));
		assert_equal_strict("hello, compressed world", zipped->body, "a compressed body arrives inflated");

		// The agent the Windows session sends when it is given none.
		const auto unnamed = make_session("");
		if (!unnamed) return;
		fetch(*unnamed, url_of(server, "/hello"));
		assert_equal_strict("libdesktop/1.0", loopback::header_value(server.last(), "User-Agent"), "the default agent");

		assert_equal(true, platform::create_async_http_session("agent\r\nX-Injected: 1") == nullptr,
		             "an agent that would end its header line makes no session");
	}

	void should_answer_an_error_status_as_a_response()
	{
		loopback::server server;
		const auto session = make_session();
		if (!session) return;

		const auto missing = fetch(*session, url_of(server, "/nowhere"));
		std::lock_guard lock(missing->mutex);
		assert_equal(true, in_order(missing->events) && missing->events.back() == "complete",
		             "an error status is a response that completes");
		assert_equal(404, missing->status, "with its status");
		assert_equal_strict("missing", missing->body, "and its body");
	}

	void should_follow_a_redirect_to_where_it_ends()
	{
		loopback::server server;
		server.respond("/old", {loopback::http_response(302, "Found", "moved", "Location: /new\r\n")});
		server.respond("/new", {loopback::http_response(200, "OK", "arrived")});
		const auto session = make_session();
		if (!session) return;

		const auto moved = fetch(*session, url_of(server, "/old"));
		std::lock_guard lock(moved->mutex);
		assert_equal(true, in_order(moved->events) && moved->events.back() == "complete", "the redirect is followed");
		assert_equal(1, static_cast<int>(std::ranges::count(moved->events, "headers"s)), "headers are given once");
		assert_equal(200, moved->status, "for the response it ended at");
		assert_equal_strict("arrived", moved->body, "with that body alone");
		assert_equal(2, static_cast<int>(server.requests().size()), "after two requests");
	}

	void should_report_what_cannot_be_reached_as_an_error()
	{
		int closed_port = 0;
		{
			const loopback::server gone;
			closed_port = gone.port();
		}

		const auto session = make_session();
		if (!session) return;

		for (const auto& url :
		     {std::format("http://127.0.0.1:{}/hello", closed_port), "not a url"s, "ftp://127.0.0.1/file"s, "http://"s})
		{
			const auto r = fetch(*session, url);
			std::lock_guard lock(r->mutex);
			assert_equal(true, r->events.size() == 1 && r->events.back() == "error", url, "is an error alone");
			assert_equal(false, r->error.empty(), url, "that says what went wrong");
			assert_equal(false, r->threads.contains(std::this_thread::get_id()), url, "made on the worker");
		}
	}

	void should_deliver_a_large_body_in_pieces()
	{
		std::string big(4u << 20, '\0');
		for (size_t i = 0; i != big.size(); ++i) big[i] = static_cast<char>(i * 7 % 251);

		loopback::server server;
		server.respond("/big", {loopback::http_response(200, "OK", big)});
		const auto session = make_session();
		if (!session) return;

		const auto r = fetch(*session, url_of(server, "/big"));
		std::lock_guard lock(r->mutex);
		assert_equal(true, in_order(r->events) && r->events.back() == "complete", "a large body completes");
		assert_equal(true, r->pieces > 1, "in more than one piece");
		assert_equal(uint64_t{big.size()}, r->content_length, "its length announced first");
		assert_equal(true, r->body == big, "whole and in order");
	}

	void should_never_call_back_once_cancelled_before_it_starts()
	{
		loopback::server server;
		server.respond("/first", {loopback::http_response(200, "OK", "first")});
		server.respond("/second", {loopback::http_response(200, "OK", "second")});
		server.respond("/slow", {loopback::http_response(200, "OK", "slow"), 300});
		const auto session = make_session();
		if (!session) return;

		// Made and cancelled from another request's callback, while the worker is busy with that one.
		const auto second = std::make_shared<recording>();
		const auto first = std::make_shared<recording>();
		auto callbacks = record(first);
		callbacks.on_headers = [second, &session, &server, headers = callbacks.on_headers](const int status,
		                                                                                   std::string type,
		                                                                                   const uint64_t length)
		{
			const auto request = session->get(url_of(server, "/second"), record(second));
			request->cancel();
			headers(status, std::move(type), length);
		};
		const auto first_request = session->get(url_of(server, "/first"), std::move(callbacks));
		assert_equal(true, first->wait_until_finished(), "the first request finishes");
		assert_equal(true, released(second), "the cancelled one is let go");
		assert_equal(true, second->summary().empty(), "without a callback", second->summary());

		const auto requests = server.requests();
		assert_equal(true,
		             std::ranges::none_of(requests, [](const loopback::recorded_request& r)
		{ return r.request_line.contains("/second"); }),
		             "nor reaching the server");

		// Cancelled from the caller's thread before anything has come back.
		const auto slow = std::make_shared<recording>();
		const auto pending = session->get(url_of(server, "/slow"), record(slow));
		pending->cancel();
		slow->is_closed = true;
		assert_equal(true, released(slow), "a cancelled request is let go");
		std::this_thread::sleep_for(500ms);
		assert_equal(true, slow->summary().empty(), "without a callback, even once the server answers",
		             slow->summary());
	}

	void should_stop_calling_back_once_cancelled_part_way()
	{
		loopback::server server;
		server.respond("/stall", stalling(300));
		std::string big(1u << 20, 'x');
		server.respond("/stream", {loopback::http_response(200, "OK", big)});
		const auto session = make_session();
		if (!session) return;

		// From the caller's thread, while the server holds back the rest of the body.
		const auto stalled = std::make_shared<recording>();
		const auto request = session->get(url_of(server, "/stall"), record(stalled));
		assert_equal(true, stalled->wait_until([](const recording& r) { return r.body.size() == 1000; }),
		             "the first part arrives");
		request->cancel();
		stalled->is_closed = true;
		assert_equal(true, released(stalled), "a request cancelled part way is let go");
		std::this_thread::sleep_for(500ms);
		assert_equal(0, stalled->late.load(), "with no callback after cancel returned", stalled->summary());
		assert_equal_strict("headers, data", stalled->summary(), "neither completing nor failing");

		// From its own callback, at the first piece of a body that keeps coming.
		struct holder
		{
			std::mutex mutex;
			std::condition_variable is_set;
			platform::async_http_request_ptr request;
		};

		const auto own = std::make_shared<holder>();
		const auto streamed = std::make_shared<recording>();

		{
			// Scoped so the moved-from std::function objects do not keep recording references alive on libc++ ABI v1.
			auto callbacks = record(streamed);
			callbacks.on_data = [own, streamed, data = callbacks.on_data](const uint8_t* const bytes, const size_t size)
			{
				data(bytes, size);
				std::unique_lock lock(own->mutex);
				if (!own->is_set.wait_for(lock, patience, [&] { return own->request != nullptr; })) return;
				own->request->cancel();
				streamed->is_closed = true;
			};

			auto made = session->get(url_of(server, "/stream"), std::move(callbacks));
			std::lock_guard lock(own->mutex);
			own->request = std::move(made);
		}

		own->is_set.notify_all();
		assert_equal(true, streamed->wait_until([](const recording& r) { return r.pieces > 0; }), "a piece arrives");
		assert_equal(true, released(streamed), "and the request is let go");
		assert_equal(0, streamed->late.load(), "with no callback after it cancelled itself", streamed->summary());
		assert_equal_strict("headers, data", streamed->summary(), "after the one piece");
	}

	void should_stop_every_request_and_wait_for_its_worker()
	{
		loopback::server server;
		server.respond("/stall", stalling(5000));
		server.respond("/silent", {loopback::http_response(200, "OK", "late"), 5000});
		server.respond("/hello", {loopback::http_response(200, "OK", "hello")});
		const auto session = make_session();
		if (!session) return;

		std::vector<std::shared_ptr<recording>> in_flight;
		std::vector<platform::async_http_request_ptr> requests;

		for (const auto* path : {"/stall", "/stall", "/silent"})
		{
			in_flight.push_back(std::make_shared<recording>());
			requests.push_back(session->get(url_of(server, path), record(in_flight.back())));
		}

		for (size_t i = 0; i != 2; ++i)
		{
			assert_equal(true, in_flight[i]->wait_until([](const recording& r) { return r.body.size() == 1000; }),
			             "a stalled request has its first part");
		}

		// One more, whose callback is running when the session is stopped.
		std::atomic<bool> is_inside = false;
		const auto busy = std::make_shared<recording>();
		auto callbacks = record(busy);
		callbacks.on_data = [&is_inside, busy](const uint8_t*, const size_t)
		{
			{
				std::lock_guard lock(busy->mutex);
				is_inside = true;
			}
			busy->changed.notify_all();
			std::this_thread::sleep_for(300ms);
			is_inside = false;
		};
		const auto running = session->get(url_of(server, "/hello"), std::move(callbacks));
		assert_equal(true, busy->wait_until([&is_inside](const recording&) { return is_inside.load(); }),
		             "a callback is running");

		const auto started = std::chrono::steady_clock::now();
		session->stop();
		const auto waited = std::chrono::steady_clock::now() - started;

		assert_equal(false, is_inside.load(), "stop waits for a callback that is running");
		assert_equal(true, waited < 3s, "and not for the server");

		for (const auto& r : in_flight) r->is_closed = true;
		busy->is_closed = true;

		for (const auto& r : in_flight)
		{
			assert_equal(true, r.use_count() == 1, "a stopped request is let go by the time stop returns",
			             r->summary());
		}

		std::this_thread::sleep_for(200ms);

		for (const auto& r : in_flight)
		{
			assert_equal(0, r->late.load(), "with no callback after stop returned", r->summary());
			assert_equal(false, r->summary().ends_with("complete"), "and none that completes", r->summary());
		}

		assert_equal(0, busy->late.load(), "nor after the callback that was running", busy->summary());

		// A stopped session still makes requests, as the Windows one does.
		const auto again = fetch(*session, url_of(server, "/hello"));
		assert_equal_strict("hello", again->body, "a session answers after a stop");
	}

	void should_keep_the_policy_of_the_synchronous_client()
	{
		const auto session = make_session();
		if (!session) return;

		{
			loopback::server server;
			server.respond("/quiet", {loopback::http_response(200, "OK", "late"), 20000});

			platform::posix_detail::test_set_web_timeouts(0, 1);
			const core::scope_exit restore([] { platform::posix_detail::test_set_web_timeouts(0, 0); });

			const auto started = std::chrono::steady_clock::now();
			const auto quiet = fetch(*session, url_of(server, "/quiet"));
			assert_equal_strict("error", quiet->summary().substr(0, 5), "a server that goes quiet is given up on",
			                    quiet->summary());
			assert_equal(true, std::chrono::steady_clock::now() - started < 10s, "without waiting for its answer");
		}

		loopback::server proxy;
		proxy.respond("http://example.invalid/hello", {loopback::http_response(200, "OK", "via the proxy")});
		loopback::server direct;
		direct.respond("/hello", {loopback::http_response(200, "OK", "direct")});

		const environment_override http_proxy("http_proxy", std::format("http://127.0.0.1:{}", proxy.port()).c_str());
		const environment_override upper_proxy("HTTP_PROXY", nullptr);
		const environment_override all_proxy("all_proxy", nullptr);
		const environment_override upper_all_proxy("ALL_PROXY", nullptr);
		const environment_override no_proxy("no_proxy", nullptr);
		const environment_override upper_no_proxy("NO_PROXY", nullptr);

		const auto remote = fetch(*session, "http://example.invalid/hello");
		assert_equal_strict("via the proxy", remote->body, "the environment's proxy is asked");
		assert_equal_strict("GET http://example.invalid/hello HTTP/1.1", proxy.last().request_line,
		                    "with the whole address");

		const auto asked = proxy.requests().size();
		const auto local = fetch(*session, url_of(direct, "/hello"));
		assert_equal_strict("direct", local->body, "but never for this machine");
		assert_equal(true, proxy.requests().size() == asked, "which the proxy never sees");
	}
}

void register_posix_async_web_tests(test_registry& tests)
{
	tests.add("Should call back in order on its worker"s, should_call_back_in_order_on_its_worker);
	tests.add("Should answer an error status as a response"s, should_answer_an_error_status_as_a_response);
	tests.add("Should follow a redirect to where it ends"s, should_follow_a_redirect_to_where_it_ends);
	tests.add("Should report what cannot be reached as an error"s, should_report_what_cannot_be_reached_as_an_error);
	tests.add("Should deliver a large body in pieces"s, should_deliver_a_large_body_in_pieces);
	tests.add("Should never call back once cancelled before it starts"s,
	          should_never_call_back_once_cancelled_before_it_starts);
	tests.add("Should stop calling back once cancelled part way"s, should_stop_calling_back_once_cancelled_part_way);
	tests.add("Should stop every request and wait for its worker"s, should_stop_every_request_and_wait_for_its_worker);
	tests.add("Should keep the policy of the synchronous client"s, should_keep_the_policy_of_the_synchronous_client);
}
