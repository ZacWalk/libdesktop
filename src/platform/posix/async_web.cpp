// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The asynchronous HTTP session over the system's libcurl: GETs made under the synchronous
// client's policy (web.cpp) and answered with the callbacks the Windows session makes. A data: URL is answered by
// the worker itself, without libcurl.
//
// A session has one worker thread, the only one to touch its multi handle and the transfers in it. The worker waits
// in curl_multi_poll, and a thread that hands it a request, cancels one or stops the session wakes it with
// curl_multi_wakeup. Every callback is made on the worker, so one request's callbacks never overlap, and a callback
// that has not started when its request is cancelled is never made.

#include "libdesktop/platform.h"
#include "curl_internal.h"
#include "../crash_internal.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace
{
	constexpr std::string_view log_context = "platform::async_http_session";
	// The agent the Windows session sends when the application names none.
	constexpr std::string_view default_user_agent = "libdesktop/1.0";
	// A wake-up ends the worker's wait at once, and libcurl shortens one to its own timers, so this bounds only a
	// wait with nothing to do.
	constexpr int idle_wait_ms = 60 * 1000;

	struct easy_deleter
	{
		void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
	};

	struct multi_deleter
	{
		void operator()(CURLM* handle) const { curl_multi_cleanup(handle); }
	};

	struct url_deleter
	{
		void operator()(CURLU* handle) const { curl_url_cleanup(handle); }
	};

	struct text_deleter
	{
		void operator()(char* text) const { curl_free(text); }
	};

	using easy_ptr = std::unique_ptr<CURL, easy_deleter>;
	using multi_ptr = std::unique_ptr<CURLM, multi_deleter>;
	using url_ptr = std::unique_ptr<CURLU, url_deleter>;
	using text_ptr = std::unique_ptr<char, text_deleter>;

	// The code of a status line, "HTTP/1.1 200 OK" or "HTTP/2 200", or 0.
	int status_of(const std::string_view line)
	{
		const auto space = line.find(' ');
		if (space == std::string_view::npos) return 0;

		auto status = 0;
		const auto code = line.substr(space + 1, 3);
		const auto parsed = std::from_chars(code.data(), code.data() + code.size(), status);
		return parsed.ec == std::errc{} ? status : 0;
	}

	class session_worker;

	// One GET. Its callbacks are made, and let go, on the session's worker; other threads only cancel it.
	class request final
	{
		std::weak_ptr<session_worker> _worker;
		std::atomic<bool> _cancelled = false;
		platform::async_http_callbacks _callbacks;

		// The response its headers describe, read as they arrive: a block of them begins with a status line and ends
		// with a blank one.
		int _status = 0;
		std::string _content_type;
		uint64_t _content_length = 0;
		bool _names_location = false;
		bool _headers_sent = false;

		// A callback not started by the time the request is cancelled is not made. One that throws must not unwind
		// through libcurl, which is C: it is logged, and the request ends there as if cancelled.
		template <typename Call> bool deliver(const Call& call)
		{
			if (cancelled()) return false;

			try
			{
				call();
			}
			catch (const std::exception& e)
			{
				core::log(log_context, std::format("a callback failed: {}", e.what()));
				_cancelled = true;
			}
			catch (...)
			{
				core::log(log_context, "a callback failed");
				_cancelled = true;
			}

			return !cancelled();
		}

		bool send_headers(const int status, std::string content_type, const uint64_t content_length)
		{
			_headers_sent = true;
			if (_callbacks.on_url && !deliver([this] { _callbacks.on_url(effective_url()); })) return false;

			return deliver([&]
			{
				if (_callbacks.on_headers) _callbacks.on_headers(status, std::move(content_type), content_length);
			});
		}

		// Where the redirects led, as libcurl followed them; the URL asked for where it cannot say.
		std::string effective_url() const
		{
			const char* where = nullptr;
			if (easy && curl_easy_getinfo(easy.get(), CURLINFO_EFFECTIVE_URL, &where) == CURLE_OK && where)
				return where;
			return url;
		}

		// Headers that never closed a block of their own are described as libcurl read them.
		bool send_headers_once()
		{
			if (_headers_sent) return !cancelled();

			long status = 0;
			const char* content_type = nullptr;
			curl_off_t content_length = -1;
			curl_easy_getinfo(easy.get(), CURLINFO_RESPONSE_CODE, &status);
			curl_easy_getinfo(easy.get(), CURLINFO_CONTENT_TYPE, &content_type);
			curl_easy_getinfo(easy.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &content_length);
			return send_headers(static_cast<int>(status),
			                    content_type ? std::string(core::trim(content_type)) : std::string(),
			                    content_length > 0 ? static_cast<uint64_t>(content_length) : 0);
		}

	public:
		std::string url;
		bool secure = false;
		bool loopback = false;
		// Not an http or https URL with a host: reported on the worker in place of a response.
		bool invalid = false;
		// A data: URL, which the worker answers itself.
		bool is_data = false;
		easy_ptr easy;
		char error[CURL_ERROR_SIZE] = {};

		request(std::weak_ptr<session_worker> worker, platform::async_http_callbacks callbacks) :
			_worker(std::move(worker)), _callbacks(std::move(callbacks))
		{
		}

		void cancel();

		bool cancelled() const { return _cancelled.load(); }

		// A line of the response's headers; false ends the transfer.
		bool header_line(const std::string_view line)
		{
			if (cancelled()) return false;

			if (line.starts_with("HTTP/"))
			{
				_status = status_of(line);
				_content_type.clear();
				_content_length = 0;
				_names_location = false;
				return true;
			}

			const auto text = core::trim(line);

			if (text.empty())
			{
				// An interim answer and a redirect libcurl follows are not the response, nor are trailers after it.
				if (_headers_sent || _status < 200 || (_names_location && _status >= 300 && _status < 400)) return true;
				return send_headers(_status, std::move(_content_type), _content_length);
			}

			const auto colon = text.find(':');
			if (colon == std::string_view::npos) return true;

			const auto name = core::trim(text.substr(0, colon));
			const auto value = core::trim(text.substr(colon + 1));

			if (core::icmp(name, "Content-Type") == 0) _content_type = value;
			else if (core::icmp(name, "Content-Length") == 0)
				_content_length = platform::posix_detail::parse_length(value).value_or(0);
			else if (core::icmp(name, "Location") == 0) _names_location = !value.empty();

			return true;
		}

		// A piece of the body; false ends the transfer.
		bool body(const char* const data, const size_t size)
		{
			if (!send_headers_once()) return false;

			return size == 0 || deliver([&]
			{
				if (_callbacks.on_data) _callbacks.on_data(reinterpret_cast<const uint8_t*>(data), size);
			});
		}

		void fail(std::string message)
		{
			deliver([&]
			{
				if (_callbacks.on_error) _callbacks.on_error(std::move(message));
			});
		}

		void finish(const CURLcode code)
		{
			if (code != CURLE_OK)
			{
				fail(error[0] != 0 ? std::string(error) : std::string(curl_easy_strerror(code)));
				return;
			}

			if (send_headers_once())
			{
				deliver([this]
				{
					if (_callbacks.on_complete) _callbacks.on_complete();
				});
			}
		}

		// A data: URL answered as a server answers a GET: status 200, its media type, its bytes.
		void answer_data()
		{
			const auto parsed = platform::parse_data_url(url);
			if (!parsed)
			{
				fail("invalid data: url");
				return;
			}

			if (!send_headers(200, parsed->media_type, parsed->data.size())) return;
			if (!parsed->data.empty() && !deliver([&]
			{
				if (_callbacks.on_data)
					_callbacks.on_data(reinterpret_cast<const uint8_t*>(parsed->data.data()), parsed->data.size());
			}))
				return;

			deliver([this]
			{
				if (_callbacks.on_complete) _callbacks.on_complete();
			});
		}

		// Called on the worker once the request is done with, so what its callbacks hold is let go there and then.
		void release()
		{
			_callbacks = {};
			easy.reset();
		}
	};

	// libcurl is C: an exception must not cross it, and a short count ends the transfer.
	size_t on_header(char* const data, const size_t size, const size_t count, void* const user)
	{
		const auto length = size * count;

		try
		{
			return static_cast<request*>(user)->header_line({data, length}) ? length : 0;
		}
		catch (...)
		{
			return 0;
		}
	}

	size_t on_body(char* const data, const size_t size, const size_t count, void* const user)
	{
		const auto length = size * count;

		try
		{
			return static_cast<request*>(user)->body(data, length) ? length : 0;
		}
		catch (...)
		{
			return 0;
		}
	}

	// The scheme and host choose the redirects a request may follow and whether a proxy is asked; a URL that is not
	// an http or https one with a host is not requested.
	void read_url(request& r)
	{
		const url_ptr parsed(curl_url());
		char* scheme = nullptr;
		char* host = nullptr;
		const auto is_read = parsed && !r.url.contains('\0') &&
		                     curl_url_set(parsed.get(), CURLUPART_URL, r.url.c_str(), 0) == CURLUE_OK &&
		                     curl_url_get(parsed.get(), CURLUPART_SCHEME, &scheme, 0) == CURLUE_OK &&
		                     curl_url_get(parsed.get(), CURLUPART_HOST, &host, 0) == CURLUE_OK;
		const text_ptr scheme_text(scheme);
		const text_ptr host_text(host);

		const std::string_view scheme_name = scheme ? scheme : "";
		const std::string_view host_name = host ? host : "";
		r.secure = scheme_name == "https";
		r.loopback = platform::posix_detail::is_loopback_host(host_name);
		r.invalid = !is_read || host_name.empty() || (!r.secure && scheme_name != "http");
	}

	bool configure(request& r, const std::string& user_agent)
	{
		auto* const easy = r.easy.get();
		if (!platform::posix_detail::apply_transfer_policy(easy, r.secure, r.loopback, user_agent.c_str(), r.error))
			return false;

		CURLcode status = CURLE_OK;
		const auto set = [&](const CURLoption option, auto value)
		{
			if (status == CURLE_OK) status = curl_easy_setopt(easy, option, value);
		};

		set(CURLOPT_URL, r.url.c_str());
		// A compressed answer is taken and inflated, as the Windows session has WinHTTP do.
		set(CURLOPT_ACCEPT_ENCODING, "");
		set(CURLOPT_HEADERFUNCTION, on_header);
		set(CURLOPT_HEADERDATA, static_cast<void*>(&r));
		set(CURLOPT_WRITEFUNCTION, on_body);
		set(CURLOPT_WRITEDATA, static_cast<void*>(&r));
		return status == CURLE_OK;
	}

	// What a session shares with its worker thread, which holds it for as long as it runs: the multi handle, the
	// requests handed over and not yet started, and every request a stop must reach.
	class session_worker final
	{
		multi_ptr _multi;
		const std::string _user_agent;

		std::mutex _mutex;
		std::condition_variable _settled;
		std::vector<std::shared_ptr<request>> _arrived;
		std::vector<std::weak_ptr<request>> _requests;
		std::thread::id _thread;
		uint64_t _stops_asked = 0;
		uint64_t _stops_done = 0;
		bool _quit = false;

		// The worker's alone.
		std::vector<std::shared_ptr<request>> _running;

		void start(const std::shared_ptr<request>& r)
		{
			if (r->is_data)
			{
				r->answer_data();
				r->release();
				return;
			}

			if (r->invalid)
			{
				r->fail("invalid url");
				r->release();
				return;
			}

			r->easy.reset(curl_easy_init());
			if (!r->easy || !configure(*r, _user_agent))
			{
				r->fail("the request could not be made");
				r->release();
				return;
			}

			_running.push_back(r);

			if (curl_multi_add_handle(_multi.get(), r->easy.get()) != CURLM_OK)
			{
				_running.pop_back();
				r->fail("the request could not be made");
				r->release();
			}
		}

		void finish_transfers()
		{
			auto left = 0;

			while (const auto* const message = curl_multi_info_read(_multi.get(), &left))
			{
				if (message->msg != CURLMSG_DONE) continue;

				// The message is gone once its handle leaves the multi handle.
				auto* const easy = message->easy_handle;
				const auto code = message->data.result;
				const auto found = std::ranges::find_if(_running, [easy](const std::shared_ptr<request>& r)
				{ return r->easy.get() == easy; });
				if (found == _running.end()) continue;

				const auto r = std::move(*found);
				_running.erase(found);
				curl_multi_remove_handle(_multi.get(), easy);
				r->finish(code);
				r->release();
			}
		}

	public:
		session_worker(multi_ptr multi, std::string user_agent) :
			_multi(std::move(multi)), _user_agent(std::move(user_agent))
		{
		}

		void wake() { curl_multi_wakeup(_multi.get()); }

		void submit(const std::shared_ptr<request>& r)
		{
			{
				std::lock_guard lock(_mutex);
				std::erase_if(_requests, [](const std::weak_ptr<request>& known) { return known.expired(); });
				_requests.emplace_back(r);
				_arrived.push_back(r);
			}

			wake();
		}

		// Cancels every request made so far and, but on the worker itself, returns only once the worker has let them
		// all go: none of their callbacks is running, or will be made.
		void stop()
		{
			std::vector<std::weak_ptr<request>> requests;
			uint64_t asked = 0;
			bool is_waiting = false;
			{
				std::lock_guard lock(_mutex);
				requests.swap(_requests);
				asked = ++_stops_asked;
				is_waiting = !_quit && std::this_thread::get_id() != _thread;
			}

			for (const auto& known : requests)
			{
				if (const auto r = known.lock()) r->cancel();
			}

			wake();
			if (!is_waiting) return;

			std::unique_lock lock(_mutex);
			_settled.wait(lock, [&] { return _stops_done >= asked || _quit; });
		}

		void quit()
		{
			{
				std::lock_guard lock(_mutex);
				_quit = true;
			}

			wake();
		}

		void run()
		{
			core::set_thread_description("http session");
			platform::detail::use_crash_stack();
			{
				std::lock_guard lock(_mutex);
				_thread = std::this_thread::get_id();
			}

			for (;;)
			{
				std::vector<std::shared_ptr<request>> arrived;
				uint64_t stops = 0;
				bool is_quitting = false;
				{
					std::lock_guard lock(_mutex);
					arrived.swap(_arrived);
					stops = _stops_asked;
					is_quitting = _quit;
				}

				// A cancelled transfer leaves at once, closing its connection, and what its callbacks hold goes with it.
				std::erase_if(_running, [&](const std::shared_ptr<request>& r)
				{
					if (!is_quitting && !r->cancelled()) return false;
					curl_multi_remove_handle(_multi.get(), r->easy.get());
					r->release();
					return true;
				});

				for (const auto& r : arrived)
				{
					if (is_quitting || r->cancelled()) r->release();
					else start(r);
				}

				arrived.clear();

				{
					std::lock_guard lock(_mutex);
					_stops_done = stops;
				}

				_settled.notify_all();
				if (is_quitting) return;

				auto running = 0;
				curl_multi_perform(_multi.get(), &running);
				finish_transfers();

				// Release any transfer that cancelled itself inside a header/body callback immediately rather than
				// waiting for curl_multi_poll() or the next wakeup.
				std::erase_if(_running, [&](const std::shared_ptr<request>& r)
				{
					if (!r->cancelled()) return false;
					curl_multi_remove_handle(_multi.get(), r->easy.get());
					r->release();
					return true;
				});

				// A wait that fails returns at once, and is not let spin the worker.
				if (curl_multi_poll(_multi.get(), nullptr, 0, idle_wait_ms, nullptr) != CURLM_OK)
				{
					core::log_once(log_context, "libcurl could not wait for the session's transfers");
					std::this_thread::sleep_for(std::chrono::milliseconds(50));
				}
			}
		}
	};

	void request::cancel()
	{
		if (_cancelled.exchange(true)) return;
		if (const auto worker = _worker.lock()) worker->wake();
	}
}

struct platform::async_http_request::impl
{
	std::shared_ptr<request> inner;
};

struct platform::async_http_session::impl
{
	std::shared_ptr<session_worker> _worker;
	std::thread _thread;

	explicit impl(std::shared_ptr<session_worker> worker) :
		_worker(std::move(worker)), _thread([shared = _worker] { shared->run(); })
	{
	}

	impl(const impl&) = delete;
	impl& operator=(const impl&) = delete;

	~impl()
	{
		_worker->stop();
		_worker->quit();

		// Let go in one of its own callbacks, the worker cannot be waited for: it holds what it needs, and ends
		// once that callback returns.
		if (_thread.get_id() == std::this_thread::get_id()) _thread.detach();
		else _thread.join();
	}

	std::shared_ptr<platform::async_http_request::impl> get(const std::string_view url,
	                                                        platform::async_http_callbacks callbacks)
	{
		auto r = std::make_shared<request>(_worker, std::move(callbacks));
		r->url = std::string(url);
		r->is_data = url.size() >= 5 && core::icmp(url.substr(0, 5), "data:") == 0;
		if (!r->is_data) read_url(*r);
		_worker->submit(r);
		return std::make_shared<platform::async_http_request::impl>(platform::async_http_request::impl{std::move(r)});
	}

	void stop() { _worker->stop(); }
};

platform::async_http_request::async_http_request(std::shared_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::async_http_request::~async_http_request() = default;

void platform::async_http_request::cancel()
{
	if (_impl && _impl->inner) _impl->inner->cancel();
}

platform::async_http_session::async_http_session(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::async_http_session::~async_http_session() = default;

platform::async_http_request_ptr platform::async_http_session::get(const std::string_view url,
                                                                   async_http_callbacks callbacks)
{
	auto req = _impl ? _impl->get(url, std::move(callbacks)) : nullptr;
	return req ? async_http_request_ptr(new async_http_request(std::move(req))) : nullptr;
}

void platform::async_http_session::stop()
{
	if (_impl) _impl->stop();
}

platform::async_http_session_ptr platform::create_async_http_session(const std::string_view user_agent)
{
	const auto agent = user_agent.empty() ? default_user_agent : user_agent;

	if (!posix_detail::header_value(agent))
	{
		core::log(log_context, "the user agent cannot be sent as a header");
		return nullptr;
	}

	if (!posix_detail::curl_ready()) return nullptr;

	multi_ptr multi(curl_multi_init());

	if (!multi)
	{
		core::log(log_context, "libcurl made no multi handle");
		return nullptr;
	}

	try
	{
		return async_http_session_ptr(new async_http_session(std::make_unique<async_http_session::impl>(
			std::make_shared<session_worker>(std::move(multi), std::string(agent)))));
	}
	catch (const std::system_error& e)
	{
		core::log(log_context, std::format("the session's worker did not start: {}", e.what()));
		return nullptr;
	}
}
