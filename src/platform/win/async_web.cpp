// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: WinHTTP asynchronous GET sessions with cancellation and streaming callbacks, and data: URLs, which a
// pool worker answers in the same callbacks without the network.

#include "libdesktop/platform.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace
{
	bool is_data_url(const std::string_view url)
	{
		constexpr std::string_view scheme = "data:";
		return url.size() >= scheme.size() && core::icmp(url.substr(0, scheme.size()), scheme) == 0;
	}

	// A data: URL, answered on a pool worker as a server would answer it, without the network.
	class win_data_request final
	{
		std::atomic<bool> _cancelled = false;

	public:
		void cancel() { _cancelled = true; }

		void answer(const std::string& url, const platform::async_http_callbacks& callbacks) const
		{
			const auto parsed = platform::parse_data_url(url);
			if (_cancelled) return;

			if (!parsed)
			{
				if (callbacks.on_error) callbacks.on_error("invalid data: url");
				return;
			}

			if (callbacks.on_url) callbacks.on_url(url);
			if (_cancelled) return;
			if (callbacks.on_headers) callbacks.on_headers(200, parsed->media_type, parsed->data.size());
			if (_cancelled) return;
			if (!parsed->data.empty() && callbacks.on_data)
				callbacks.on_data(reinterpret_cast<const uint8_t*>(parsed->data.data()), parsed->data.size());
			if (_cancelled) return;
			if (callbacks.on_complete) callbacks.on_complete();
		}
	};

	class win_async_request final : public std::enable_shared_from_this<win_async_request>
	{
		std::mutex _mutex;
		HINTERNET _connect = nullptr;
		HINTERNET _request = nullptr;
		bool _cancelled = false;
		platform::async_http_callbacks _callbacks;
		// The URL asked for, reported where WinHTTP cannot say where its redirects led.
		std::string _url;
		std::vector<uint8_t> _read_buffer;
		std::shared_ptr<win_async_request> _self_keep_alive;

		std::pair<HINTERNET, HINTERNET> take_handles_locked()
		{
			const auto handles = std::pair{_request, _connect};
			_request = nullptr;
			_connect = nullptr;
			return handles;
		}

		static void close_handles(const std::pair<HINTERNET, HINTERNET>& handles)
		{
			if (handles.first) WinHttpCloseHandle(handles.first);
			if (handles.second) WinHttpCloseHandle(handles.second);
		}

		void fail(std::string error)
		{
			platform::async_http_callbacks callbacks;
			std::pair<HINTERNET, HINTERNET> handles;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				_cancelled = true;
				callbacks = std::move(_callbacks);
				handles = take_handles_locked();
			}
			close_handles(handles);
			if (callbacks.on_error) callbacks.on_error(std::move(error));
		}

		void complete()
		{
			platform::async_http_callbacks callbacks;
			std::pair<HINTERNET, HINTERNET> handles;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				_cancelled = true;
				callbacks = std::move(_callbacks);
				handles = take_handles_locked();
			}
			close_handles(handles);
			if (callbacks.on_complete) callbacks.on_complete();
		}

		void headers_available()
		{
			HINTERNET request;
			platform::async_http_callbacks callbacks;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				request = _request;
				callbacks = _callbacks;
			}

			// Where the redirects led: WinHTTP follows them before it reports the headers.
			if (callbacks.on_url)
			{
				std::string url = _url;
				DWORD url_size = 0;
				if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, nullptr, &url_size) &&
				    GetLastError() == ERROR_INSUFFICIENT_BUFFER && url_size != 0)
				{
					std::wstring value(url_size / sizeof(wchar_t) + 1, L'\0');
					url_size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
					if (WinHttpQueryOption(request, WINHTTP_OPTION_URL, value.data(), &url_size))
					{
						value.resize(wcsnlen(value.c_str(), value.size()));
						url = core::utf16_to_utf8(value);
					}
				}

				callbacks.on_url(std::move(url));
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
			}

			DWORD status = 0;
			DWORD status_size = sizeof(status);
			WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status,
			                    &status_size, nullptr);

			std::string content_type;
			DWORD content_type_size = 0;
			WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE, nullptr, nullptr, &content_type_size, nullptr);
			if (content_type_size != 0)
			{
				std::wstring value((content_type_size + sizeof(wchar_t) - 1) / sizeof(wchar_t), L'\0');
				if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE, nullptr, value.data(), &content_type_size,
				                        nullptr))
				{
					if (!value.empty() && value.back() == L'\0') value.pop_back();
					content_type = core::utf16_to_utf8(value);
				}
			}

			uint64_t content_length = 0;
			DWORD content_length_size = 0;
			WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, nullptr, &content_length_size, nullptr);
			if (content_length_size != 0)
			{
				std::wstring value((content_length_size + sizeof(wchar_t) - 1) / sizeof(wchar_t), L'\0');
				if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, value.data(),
				                        &content_length_size, nullptr))
				{
					while (!value.empty() && value.back() == L'\0') value.pop_back();
					try
					{
						content_length = std::stoull(value);
					}
					catch (...)
					{
						content_length = 0;
					}
				}
			}

			if (callbacks.on_headers)
				callbacks.on_headers(static_cast<int>(status), std::move(content_type), content_length);
			query_data_available();
		}

		void query_data_available()
		{
			HINTERNET request;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				request = _request;
			}
			if (!request || !WinHttpQueryDataAvailable(request, nullptr)) fail("query data available failed");
		}

		void data_available(const DWORD bytes)
		{
			if (bytes == 0)
			{
				complete();
				return;
			}

			HINTERNET request;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				request = _request;
				_read_buffer.assign(bytes, 0);
			}
			if (!request || !WinHttpReadData(request, _read_buffer.data(), bytes, nullptr)) fail("read data failed");
		}

		void read_complete(const DWORD bytes)
		{
			platform::async_http_callbacks callbacks;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				callbacks = _callbacks;
			}
			if (bytes == 0)
			{
				complete();
				return;
			}
			if (callbacks.on_data) callbacks.on_data(_read_buffer.data(), bytes);
			query_data_available();
		}

		static void CALLBACK callback(HINTERNET, const DWORD_PTR context, const DWORD status, LPVOID info,
		                              const DWORD info_length)
		{
			if (context == 0) return;
			auto* const self = reinterpret_cast<win_async_request*>(context);
			switch (status)
			{
			case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE: self->send_complete(); break;
			case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: self->headers_available(); break;
			case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
				self->data_available(info ? *static_cast<DWORD*>(info) : 0);
				break;
			case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: self->read_complete(info_length); break;
			case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
			{
				std::string error = "winhttp request error";
				if (info)
				{
					const auto* const result = static_cast<const WINHTTP_ASYNC_RESULT*>(info);
					error = std::format("winhttp error {} (code {})", static_cast<unsigned>(result->dwResult),
					                    static_cast<unsigned>(result->dwError));
				}
				self->fail(std::move(error));
			}
			break;
			case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
			{
				std::shared_ptr<win_async_request> keep;
				{
					std::scoped_lock lock(self->_mutex);
					keep = std::move(self->_self_keep_alive);
				}
				(void)keep;
			}
			break;
			default: break;
			}
		}

		void send_complete()
		{
			HINTERNET request;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				request = _request;
			}
			if (!request || !WinHttpReceiveResponse(request, nullptr)) fail("receive response failed");
		}

	public:
		~win_async_request()
		{
			std::pair<HINTERNET, HINTERNET> handles;
			{
				std::scoped_lock lock(_mutex);
				handles = take_handles_locked();
			}
			close_handles(handles);
		}

		void cancel()
		{
			std::pair<HINTERNET, HINTERNET> handles;
			{
				std::scoped_lock lock(_mutex);
				if (_cancelled) return;
				_cancelled = true;
				handles = take_handles_locked();
			}
			close_handles(handles);
		}

		bool start(const HINTERNET session, const std::string_view url, platform::async_http_callbacks callbacks)
		{
			_callbacks = std::move(callbacks);
			_url = std::string(url);
			URL_COMPONENTS components = {};
			components.dwStructSize = sizeof(components);
			components.dwSchemeLength = static_cast<DWORD>(-1);
			components.dwHostNameLength = static_cast<DWORD>(-1);
			components.dwUrlPathLength = static_cast<DWORD>(-1);
			components.dwExtraInfoLength = static_cast<DWORD>(-1);
			const auto wide_url = core::utf8_to_utf16(url);
			if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &components) || !components.lpszHostName)
			{
				fail("invalid url");
				return false;
			}

			const std::wstring host(components.lpszHostName, components.dwHostNameLength);
			const auto path_length = static_cast<size_t>(components.dwUrlPathLength) + components.dwExtraInfoLength;
			std::wstring object = components.lpszUrlPath && path_length != 0
			                          ? std::wstring(components.lpszUrlPath, path_length)
			                          : L"/";
			const bool secure = components.nScheme == INTERNET_SCHEME_HTTPS ||
			                    components.nPort == INTERNET_DEFAULT_HTTPS_PORT ||
			                    (components.lpszScheme && components.dwSchemeLength == 5 &&
			                     _wcsnicmp(components.lpszScheme, L"https", 5) == 0);

			const auto connect = WinHttpConnect(session, host.c_str(), components.nPort, 0);
			if (!connect)
			{
				fail(std::format("connect failed (err {})", GetLastError()));
				return false;
			}
			const auto request = WinHttpOpenRequest(connect, L"GET", object.c_str(), nullptr, nullptr, nullptr,
			                                        secure ? WINHTTP_FLAG_SECURE : 0);
			if (!request)
			{
				const auto error = GetLastError();
				WinHttpCloseHandle(connect);
				fail(std::format("open request failed (err {})", error));
				return false;
			}

			WinHttpSetStatusCallback(request, &win_async_request::callback,
			                         WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0);
			bool cancelled;
			{
				std::scoped_lock lock(_mutex);
				cancelled = _cancelled;
				if (!cancelled)
				{
					_connect = connect;
					_request = request;
					_self_keep_alive = shared_from_this();
				}
			}
			if (cancelled)
			{
				WinHttpCloseHandle(request);
				WinHttpCloseHandle(connect);
				return false;
			}

			if (!WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, reinterpret_cast<DWORD_PTR>(this)))
			{
				fail(std::format("send request failed (err {})", GetLastError()));
				return false;
			}
			return true;
		}
	};

	// End anonymous namespace before defining platform::async_http_request::impl and platform::async_http_session::impl.
}

struct platform::async_http_request::impl
{
	std::variant<std::shared_ptr<win_data_request>, std::shared_ptr<win_async_request>> inner;

	void cancel()
	{
		std::visit([](auto& r)
		{
			if (r) r->cancel();
		}, inner);
	}
};

struct platform::async_http_session::impl
{
	HINTERNET _session = nullptr;
	std::mutex _mutex;
	std::vector<std::weak_ptr<platform::async_http_request::impl>> _requests;

	explicit impl(const std::wstring& user_agent)
	{
		_session = WinHttpOpen(user_agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr,
		                       WINHTTP_FLAG_ASYNC);
		if (!_session) return;
		WinHttpSetTimeouts(_session, 30000, 30000, 30000, 30000);
		DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
		protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
		WinHttpSetOption(_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
#if defined(WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL) && defined(WINHTTP_PROTOCOL_FLAG_HTTP2)
		DWORD http_protocols = WINHTTP_PROTOCOL_FLAG_HTTP2;
		WinHttpSetOption(_session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http_protocols, sizeof(http_protocols));
#endif
		DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
		WinHttpSetOption(_session, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));
		DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
		WinHttpSetOption(_session, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
	}

	~impl()
	{
		stop();
		if (_session) WinHttpCloseHandle(_session);
	}

	std::shared_ptr<platform::async_http_request::impl> get(const std::string_view url,
	                                                        platform::async_http_callbacks callbacks)
	{
		if (is_data_url(url))
		{
			auto data_req = std::make_shared<win_data_request>();
			auto req = std::make_shared<platform::async_http_request::impl>(
				platform::async_http_request::impl{data_req});
			{
				std::scoped_lock lock(_mutex);
				std::erase_if(_requests, [](const auto& known) { return known.expired(); });
				_requests.emplace_back(req);
			}
			platform::run_async([data_req, url = std::string(url), callbacks = std::move(callbacks)]
			{ data_req->answer(url, callbacks); });
			return req;
		}

		if (!_session)
		{
			if (callbacks.on_error) callbacks.on_error("no session");
			return nullptr;
		}
		auto net_req = std::make_shared<win_async_request>();
		auto req = std::make_shared<platform::async_http_request::impl>(platform::async_http_request::impl{net_req});
		{
			std::scoped_lock lock(_mutex);
			std::erase_if(_requests, [](const auto& known) { return known.expired(); });
			_requests.emplace_back(req);
		}
		net_req->start(_session, url, std::move(callbacks));
		return req;
	}

	void stop()
	{
		std::vector<std::weak_ptr<platform::async_http_request::impl>> requests;
		{
			std::scoped_lock lock(_mutex);
			requests.swap(_requests);
		}
		for (const auto& weak : requests)
			if (const auto request = weak.lock()) request->cancel();
	}
};

platform::async_http_request::async_http_request(std::shared_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::async_http_request::~async_http_request() = default;

void platform::async_http_request::cancel()
{
	if (_impl) _impl->cancel();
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
	const auto agent = user_agent.empty() ? std::wstring(L"libdesktop/1.0") : core::utf8_to_utf16(user_agent);
	return async_http_session_ptr(new async_http_session(std::make_unique<async_http_session::impl>(agent)));
}
