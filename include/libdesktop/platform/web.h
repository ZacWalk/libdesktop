// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The web: the asynchronous HTTP session, whether the machine is online, the synchronous client, and a
// download held to the digest its publisher serves.

#pragma once

#include "libdesktop/core.h"

namespace platform
{
	// Callbacks are made on a worker thread. Applications that update a window marshal their work
	// with platform::run_ui; cancellation prevents callbacks that have not started yet. A data: URL is answered
	// without the network, as a server would answer it: status 200, with its media type and its bytes.
	struct async_http_callbacks
	{
		// The URL the response came from, once, before on_headers: the one asked for, or where the server's
		// redirects led - the address relative links in what it sends resolve against.
		std::function<void(std::string url)> on_url;
		std::function<void(int status_code, std::string content_type, uint64_t content_length)> on_headers;
		std::function<void(const uint8_t* data, size_t size)> on_data;
		std::function<void()> on_complete;
		std::function<void(std::string error)> on_error;
	};

	class async_http_request final
	{
	public:
		~async_http_request();
		async_http_request(const async_http_request&) = delete;
		async_http_request& operator=(const async_http_request&) = delete;

		void cancel();

	private:
		struct impl;
		explicit async_http_request(std::shared_ptr<impl> state) noexcept;
		std::shared_ptr<impl> _impl;

		friend class async_http_session;
	};

	using async_http_request_ptr = std::shared_ptr<async_http_request>;

	class async_http_session final
	{
	public:
		~async_http_session();
		async_http_session(const async_http_session&) = delete;
		async_http_session& operator=(const async_http_session&) = delete;

		async_http_request_ptr get(std::string_view url, async_http_callbacks callbacks);
		void stop();

	private:
		struct impl;
		explicit async_http_session(std::unique_ptr<impl> state) noexcept;
		std::unique_ptr<impl> _impl;

		friend std::shared_ptr<async_http_session> create_async_http_session(std::string_view);
	};

	using async_http_session_ptr = std::shared_ptr<async_http_session>;

	// Null where no session can be made: on Linux, for a user agent that cannot be sent as a header, or where
	// libcurl did not start.
	async_http_session_ptr create_async_http_session(std::string_view user_agent = {});
}

namespace platform
{
	// Whether the system reports a network connection, which it answers without waiting on the network. Callers
	// skip their network work when it is false, and a request can still fail when it is true.
	bool is_online();

	using web_params = std::vector<std::pair<std::string, std::string>>;

	enum class web_request_verb
	{
		post,
		get
	};

	// `command` is not used. `path` is sent with a leading slash if it lacks one, and `query` is percent-encoded
	// onto it. A POST's body is `form_data`, with the file at `file_path` as one more part, as multipart/form-data;
	// a file that cannot be opened is left off, so the fields still go. With `download_file_path` the body of the
	// response is written to that file, and `web_response::body` stays empty.
	struct web_request
	{
		std::string command;
		std::string path;

		web_params query;
		web_params headers;
		web_params form_data;

		std::string file_form_data_name;
		std::string file_name;
		core::file_path file_path;

		core::file_path download_file_path;

		web_request_verb verb = web_request_verb::get;
	};

	// An HTTP error status is a response, with its body. A transfer that failed or was cut short is none: status
	// 0, nothing else set.
	struct web_response
	{
		std::string headers;
		std::string body;
		std::string content_type;
		int status_code = 0;
		// The URL the response came from: the one asked for, or where the server's redirects led.
		std::string url;
	};

	struct web_host;
	using web_host_ptr = std::shared_ptr<web_host>;

	// The synchronous client: a call blocks its thread until the transfer ends, so a worker makes it, never the
	// UI thread. The application's name is the user agent unless a request's headers name another, redirects are
	// followed, TLS is checked against the system's trust, the system's proxy applies, and a transfer that stalls
	// is given up on by the backend's own timeouts.
	// connect_to_host asks nothing of the network, so a host is made for an address that is down; it answers null
	// for a name that is not a host's. send_request sends nothing it could not carry safely - a path with a space
	// or a fragment, a header that would end its line - and answers it as a failed transfer, which also removes
	// what it had written to download_file_path.
	web_host_ptr connect_to_host(std::string_view host, bool secure = true, int port = 0);
	web_response send_request(const web_host_ptr& host, const web_request& req);

	// A GET of a whole URL by the synchronous client, its fragment left off: an http or https one through
	// connect_to_host and send_request, with these headers, and a data: URL read in place, as the asynchronous
	// session answers one. A URL of another scheme, or one that cannot be sent, is a failed transfer.
	web_response fetch(std::string_view url, const web_params& headers = {});

	// What a data: URL carries, read as the WHATWG Fetch standard reads one: its media type, which is
	// "text/plain;charset=US-ASCII" where the URL names none, and its bytes, percent-decoded, then base64-decoded
	// where the media type ends ";base64". The fragment is no part of it.
	struct data_url
	{
		std::string media_type;
		std::string data;
	};

	// Nothing for a URL that is not a data: one, that has no comma, or whose base64 does not decode.
	std::optional<data_url> parse_data_url(std::string_view url);

#ifndef WINSTORE
	// Downloads https://<host>/<file_name> into a private updates cache folder, then calls complete with its
	// path if it verifies, or with an empty path (removing any failed download). complete is called once, on the
	// calling thread, which blocks for the transfer.
	// Windows checks the installer's Authenticode signature against expected_signer (non-empty); an empty
	// expected_signer fails verification. Linux has no Authenticode signature to check, so it holds the file to
	// the SHA-256 its publisher serves beside it as <file_name>.sha256, in sha256sum's format - that it is the
	// file published, whole, from the host over TLS - and renames it into place only then.
	void download_and_verify(std::string_view host, std::string_view file_name, std::string_view expected_signer,
	                         core::function_ref<void(core::file_path)> complete);
#endif
}
