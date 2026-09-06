// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The socket side of loopback_http.h, over Winsock or POSIX sockets: one thread accepts, and each
// connection is served on its own thread, so a response held back to test a timeout does not hold up the next
// test.

#include "loopback_http.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace
{
#ifdef _WIN32
	using socket_t = SOCKET;
	constexpr socket_t no_socket = INVALID_SOCKET;

	void close_socket(const socket_t s)
	{
		closesocket(s);
	}

	void end_sending(const socket_t s)
	{
		shutdown(s, SD_SEND);
	}

	void end_both(const socket_t s)
	{
		shutdown(s, SD_BOTH);
	}

	void set_receive_timeout(const socket_t s, const int ms)
	{
		DWORD timeout = static_cast<DWORD>(ms);
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
	}

	ptrdiff_t receive(const socket_t s, char* buffer, const size_t size)
	{
		// NOLINTNEXTLINE(clang-analyzer-unix.BlockInCriticalSection): serve's delay lock ends before it receives
		return recv(s, buffer, static_cast<int>(size), 0);
	}

	ptrdiff_t transmit(const socket_t s, const char* data, const size_t size)
	{
		return send(s, data, static_cast<int>(size), 0);
	}

	bool accept_can_retry()
	{
		const auto error = WSAGetLastError();
		return error == WSAECONNRESET || error == WSAEINTR;
	}
#else
	using socket_t = int;
	constexpr socket_t no_socket = -1;

	void close_socket(const socket_t s)
	{
		::close(s);
	}

	void end_sending(const socket_t s)
	{
		::shutdown(s, SHUT_WR);
	}

	void end_both(const socket_t s)
	{
		::shutdown(s, SHUT_RDWR);
	}

	void set_receive_timeout(const socket_t s, const int ms)
	{
		timeval timeout{};
		timeout.tv_sec = ms / 1000;
		timeout.tv_usec = (ms % 1000) * 1000;
		::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
	}

	ptrdiff_t receive(const socket_t s, char* buffer, const size_t size)
	{
		return ::recv(s, buffer, size, 0);
	}

	// A client that has gone away must not end the test process with SIGPIPE.
	ptrdiff_t transmit(const socket_t s, const char* data, const size_t size)
	{
		return ::send(s, data, size, MSG_NOSIGNAL);
	}

	bool accept_can_retry()
	{
		return errno == EINTR || errno == ECONNABORTED;
	}
#endif

	bool iequal(const std::string_view a, const std::string_view b)
	{
		if (a.size() != b.size()) return false;
		for (size_t i = 0; i < a.size(); ++i)
		{
			auto x = a[i];
			auto y = b[i];
			if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
			if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
			if (x != y) return false;
		}
		return true;
	}

	std::string_view trim(std::string_view text)
	{
		while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
		while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
		return text;
	}

	std::string header_in(const std::string_view headers, const std::string_view name)
	{
		size_t start = 0;
		while (start < headers.size())
		{
			auto end = headers.find("\r\n", start);
			if (end == std::string_view::npos) end = headers.size();
			const auto line = headers.substr(start, end - start);
			if (const auto colon = line.find(':');
			    colon != std::string_view::npos && iequal(line.substr(0, colon), name))
				return std::string(trim(line.substr(colon + 1)));
			start = end + 2;
		}
		return {};
	}
}

std::string loopback::http_response(const int status, const std::string_view reason, const std::string_view body,
                                    const std::string_view extra_headers, const bool keep_alive)
{
	return std::format("HTTP/1.1 {} {}\r\nContent-Length: {}\r\n{}{}\r\n{}", status, reason, body.size(),
	                   keep_alive ? "" : "Connection: close\r\n", extra_headers, body);
}

std::string loopback::header_value(const recorded_request& request, const std::string_view name)
{
	return header_in(request.headers, name);
}

struct loopback::server::impl
{
	socket_t listener = no_socket;
	int port = 0;
#ifdef _WIN32
	bool started = false;
#endif
	std::atomic<bool> stopping = false;
	std::thread acceptor;

	mutable std::mutex mutex;
	std::condition_variable stopped;
	std::map<std::string, response> responses;
	std::vector<recorded_request> recorded;
	std::vector<std::thread> connections;
	// The sockets being served, so a server that is torn down ends what is waiting on them.
	std::set<socket_t> clients;
	int accepted = 0;

	// One request from the front of data and then the socket, leaving what follows it in data.
	static bool read_request(const socket_t client, std::string& data, recorded_request& request)
	{
		char buffer[8192];
		auto header_end = data.find("\r\n\r\n");

		while (header_end == std::string::npos)
		{
			const auto n = receive(client, buffer, sizeof(buffer));
			if (n <= 0) return false;
			data.append(buffer, static_cast<size_t>(n));
			header_end = data.find("\r\n\r\n");
		}

		const auto line_end = data.find("\r\n");
		request.request_line = data.substr(0, line_end);
		request.headers = line_end < header_end ? data.substr(line_end + 2, header_end - line_end - 2) : std::string();

		size_t length = 0;
		const auto length_text = header_in(request.headers, "Content-Length");
		if (!length_text.empty()) std::from_chars(length_text.data(), length_text.data() + length_text.size(), length);

		const auto body_start = header_end + 4;

		while (data.size() < body_start + length)
		{
			const auto n = receive(client, buffer, sizeof(buffer));
			if (n <= 0) break;
			data.append(buffer, static_cast<size_t>(n));
		}

		request.body = data.substr(body_start, length);
		data.erase(0, std::min(data.size(), body_start + length));
		return true;
	}

	void serve(const socket_t client, const int connection)
	{
		set_receive_timeout(client, 10000);

		std::string data;

		for (;;)
		{
			recorded_request request;
			request.connection = connection;
			if (!read_request(client, data, request)) break;

			auto path = request.request_line;
			if (const auto space = path.find(' '); space != std::string::npos) path = path.substr(space + 1);
			if (const auto space = path.find(' '); space != std::string::npos) path.resize(space);
			if (const auto query = path.find('?'); query != std::string::npos) path.resize(query);

			response reply;
			{
				std::scoped_lock lock(mutex);
				recorded.push_back(request);
				if (const auto found = responses.find(path); found != responses.end()) reply = found->second;
				else reply.raw = http_response(404, "Not Found", "missing");
			}

			if (reply.delay_ms)
			{
				std::unique_lock lock(mutex);
				stopped.wait_for(lock, std::chrono::milliseconds(reply.delay_ms), [this] { return stopping.load(); });
			}

			size_t sent = 0;
			while (sent < reply.raw.size())
			{
				const auto n = transmit(client, reply.raw.data() + sent, reply.raw.size() - sent);
				if (n <= 0) break;
				sent += static_cast<size_t>(n);
			}

			if (sent == reply.raw.size() && !reply.rest.empty())
			{
				bool is_stopping = false;
				{
					std::unique_lock lock(mutex);
					is_stopping = stopped.wait_for(lock, std::chrono::milliseconds(reply.rest_delay_ms),
					                               [this] { return stopping.load(); });
				}

				size_t rest_sent = 0;
				while (!is_stopping && rest_sent < reply.rest.size())
				{
					const auto n = transmit(client, reply.rest.data() + rest_sent, reply.rest.size() - rest_sent);
					if (n <= 0) break;
					rest_sent += static_cast<size_t>(n);
				}

				if (rest_sent < reply.rest.size()) break;
			}

			if (sent < reply.raw.size() || !reply.keep_alive) break;
		}

		char buffer[8192];
		end_sending(client);
		while (receive(client, buffer, sizeof(buffer)) > 0)
		{
		}

		// Out of the set before it is closed, or a teardown could shut down a number another socket has taken.
		{
			std::scoped_lock lock(mutex);
			clients.erase(client);
		}
		close_socket(client);
	}
};

loopback::server::server() : _impl(std::make_unique<impl>())
{
#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
	_impl->started = true;
#endif

	_impl->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (_impl->listener == no_socket) return;

	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = 0;

	socklen_t size = sizeof(address);
	if (bind(_impl->listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
	    listen(_impl->listener, SOMAXCONN) != 0 ||
	    getsockname(_impl->listener, reinterpret_cast<sockaddr*>(&address), &size) != 0)
	{
		close_socket(_impl->listener);
		_impl->listener = no_socket;
		return;
	}

	_impl->port = ntohs(address.sin_port);
	_impl->acceptor = std::thread([impl = _impl.get()]
	{
		for (;;)
		{
			const auto client = accept(impl->listener, nullptr, nullptr);

			if (client == no_socket)
			{
				if (!impl->stopping && accept_can_retry()) continue;
				break;
			}

			std::scoped_lock lock(impl->mutex);

			if (impl->stopping)
			{
				close_socket(client);
				break;
			}

			const auto connection = ++impl->accepted;
			impl->clients.insert(client);
			impl->connections.emplace_back([impl, client, connection] { impl->serve(client, connection); });
		}
	});
}

loopback::server::~server()
{
	{
		std::scoped_lock lock(_impl->mutex);
		_impl->stopping = true;
		for (const auto client : _impl->clients) end_both(client);
	}
	_impl->stopped.notify_all();

	// Closing the listener wakes a thread waiting in accept on Windows; elsewhere shutting it down does, and
	// it is closed once that thread is gone.
	if (_impl->listener != no_socket)
	{
#ifdef _WIN32
		closesocket(_impl->listener);
#else
		::shutdown(_impl->listener, SHUT_RDWR);
		// On macOS/BSD shutdown() on an unconnected listening socket returns ENOTCONN and does not wake accept();
		// a short loopback connection wakes the acceptor thread reliably on every POSIX kernel.
		if (_impl->port > 0)
		{
			const auto waker = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (waker >= 0)
			{
				sockaddr_in addr{};
				addr.sin_family = AF_INET;
				addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
				addr.sin_port = htons(static_cast<uint16_t>(_impl->port));
				(void)::connect(waker, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
				::close(waker);
			}
		}
#endif
	}
	if (_impl->acceptor.joinable()) _impl->acceptor.join();
#ifndef _WIN32
	if (_impl->listener != no_socket) close_socket(_impl->listener);
#endif

	std::vector<std::thread> connections;
	{
		std::scoped_lock lock(_impl->mutex);
		connections.swap(_impl->connections);
	}
	for (auto& c : connections) c.join();

#ifdef _WIN32
	if (_impl->started) WSACleanup();
#endif
}

bool loopback::server::listening() const
{
	return _impl->port != 0;
}

int loopback::server::port() const
{
	return _impl->port;
}

void loopback::server::respond(std::string path, response r)
{
	std::scoped_lock lock(_impl->mutex);
	_impl->responses[std::move(path)] = std::move(r);
}

std::vector<loopback::recorded_request> loopback::server::requests() const
{
	std::scoped_lock lock(_impl->mutex);
	return _impl->recorded;
}

loopback::recorded_request loopback::server::last() const
{
	std::scoped_lock lock(_impl->mutex);
	return _impl->recorded.empty() ? recorded_request{} : _impl->recorded.back();
}
