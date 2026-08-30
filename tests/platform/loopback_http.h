// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A scripted HTTP/1.1 server on 127.0.0.1, so the web clients can be tested offline on either OS. Each
// path answers with the bytes a test gives it, and every request is recorded as it arrived. The implementation
// is in loopback_http.cpp, which keeps the sockets out of the test files.

#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace loopback
{
	struct response
	{
		// Sent verbatim: status line, headers and body. Declaring a longer body than is sent, then
		// closing, is how a test cuts a response short.
		std::string raw;
		int delay_ms = 0;
		// Serves the connection's next request once this one is answered; the raw response must not close it.
		bool keep_alive = false;
		// Sent rest_delay_ms after raw, unless the server is torn down first: a body that stalls part way.
		std::string rest{};
		int rest_delay_ms = 0;
	};

	struct recorded_request
	{
		std::string request_line;
		std::string headers;
		std::string body;
		// Which connection carried it, counting from 1: two requests on one connection share the number.
		int connection = 0;
	};

	// A response with Content-Length and, unless keep_alive, Connection: close; extra_headers are complete lines.
	std::string http_response(int status, std::string_view reason, std::string_view body,
	                          std::string_view extra_headers = {}, bool keep_alive = false);

	// The value of the first header with this name, compared without regard to ASCII case.
	std::string header_value(const recorded_request& request, std::string_view name);

	class server
	{
	public:
		server();
		~server();
		server(const server&) = delete;
		server& operator=(const server&) = delete;

		[[nodiscard]] bool listening() const;
		[[nodiscard]] int port() const;

		// The path is matched without its query; an unscripted path answers 404. A request a proxy is asked
		// to forward carries its whole URL in the request line, and that is the path it is matched by.
		void respond(std::string path, response r);
		[[nodiscard]] std::vector<recorded_request> requests() const;
		[[nodiscard]] recorded_request last() const;

	private:
		struct impl;
		std::unique_ptr<impl> _impl;
	};
}
