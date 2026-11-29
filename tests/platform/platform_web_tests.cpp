// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The web clients against a scripted loopback server, on both backends: what a request puts on the wire,
// what each answer comes back as and where it came from, how a request or a transfer that cannot succeed is
// reported, and data: URLs, which both clients answer without the network.

#include "libdesktop/platform.h"
#include "test.h"
#include "platform/test_support.h"
#include "loopback_http.h"

#include <condition_variable>
#include <format>
#include <mutex>

using namespace std::literals;

namespace
{
	constexpr std::string_view boundary = "54B8723DE6044695A68C838E8BF0CB00";
	constexpr std::string_view zip_bytes = std::string_view("PK\x03\x04zip", 7);

	platform::web_host_ptr connect_to(const loopback::server& server)
	{
		assert_equal(true, server.listening(), "the loopback server listens");
		const auto host = platform::connect_to_host("127.0.0.1", false, server.port());
		assert_equal(true, host != nullptr, "connected");
		return host;
	}

	// Bytes that are not alike, so a body put together in the wrong order is not the one sent.
	std::string patterned(const size_t size)
	{
		std::string text(size, '\0');
		for (size_t i = 0; i != size; ++i) text[i] = static_cast<char>(i * 7 % 251);
		return text;
	}

	void should_read_the_status_headers_and_body_of_a_response()
	{
		loopback::server server;
		server.respond("/hello", {loopback::http_response(200, "OK", "hello world", "Content-Type: text/plain\r\n")});
		server.respond("/typed",
		               {loopback::http_response(200, "OK", "{}", "Content-Type: application/json; charset=utf-8\r\n")});
		server.respond("/broken", {loopback::http_response(500, "Internal Server Error", "broken")});
		server.respond("/empty", {"HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n"});
		server.respond("/chunked", {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		                            "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n"});
		const auto big = patterned(1u << 20);
		server.respond("/big", {loopback::http_response(200, "OK", big)});
		const auto host = connect_to(server);

		platform::web_request get;
		get.path = "/hello";
		auto r = platform::send_request(host, get);
		assert_equal(200, r.status_code, "status");
		assert_equal_strict("hello world", r.body, "body");
		assert_equal_strict("text/plain", r.content_type, "content type");
		assert_equal(true, r.headers.starts_with("HTTP/1.1 200 OK\r\n"), "the headers begin with the status line");
		assert_equal(true, r.headers.find("Content-Length: 11\r\n") != std::string::npos, "and are the server's");
		assert_equal_strict("GET /hello HTTP/1.1", server.last().request_line, "request line");
		assert_equal_strict(core::app_name(), loopback::header_value(server.last(), "User-Agent"),
		                    "the application is the agent");

		get.path = "/typed";
		r = platform::send_request(host, get);
		assert_equal_strict("application/json; charset=utf-8", r.content_type, "a content type keeps its parameters");

		// An HTTP error is an answer: the status and what came with it reach the caller.
		get.path = "/broken";
		r = platform::send_request(host, get);
		assert_equal(500, r.status_code, "a server error is a response");
		assert_equal_strict("broken", r.body, "with its body");

		get.path = "/nowhere";
		r = platform::send_request(host, get);
		assert_equal(404, r.status_code, "an unscripted path is missing");
		assert_equal_strict("missing", r.body, "with the server's words");

		get.path = "/empty";
		r = platform::send_request(host, get);
		assert_equal(204, r.status_code, "no content");
		assert_equal(true, r.body.empty(), "no body");

		get.path = "/chunked";
		r = platform::send_request(host, get);
		assert_equal_strict("hello world", r.body, "a chunked body is put together");

		get.path = "/big";
		r = platform::send_request(host, get);
		assert_equal(200, r.status_code, "a large answer");
		assert_equal(true, r.body == big, "arrives whole and in order");
	}

	void should_carry_the_path_query_and_headers_of_a_request()
	{
		loopback::server server;
		server.respond("/hello", {loopback::http_response(200, "OK", "hello")});
		server.respond("/", {loopback::http_response(200, "OK", "root")});
		const auto host = connect_to(server);

		platform::web_request query;
		query.path = "/query";
		query.query = {{"a", "1"}, {"b", "x y"}, {"c", "\xC3\xA9&="}};
		query.headers = {{"X-Test", "1"}};
		auto r = platform::send_request(host, query);
		assert_equal(404, r.status_code, "the path is the server's to answer");
		assert_equal_strict("GET /query?a=1&b=x%20y&c=%C3%A9%26%3D HTTP/1.1", server.last().request_line,
		                    "the query is encoded");
		assert_equal_strict("1", loopback::header_value(server.last(), "X-Test"), "a request header");

		query.path = "/query?x=1";
		platform::send_request(host, query);
		assert_equal_strict("GET /query?x=1&a=1&b=x%20y&c=%C3%A9%26%3D HTTP/1.1", server.last().request_line,
		                    "a query already in the path is added to");

		// A bare file name is sent as the root's: download_and_verify asks for one.
		platform::web_request bare;
		bare.path = "hello";
		r = platform::send_request(host, bare);
		assert_equal(200, r.status_code, "a path without its leading slash");
		assert_equal_strict("GET /hello HTTP/1.1", server.last().request_line, "is sent with one");

		platform::web_request root;
		r = platform::send_request(host, root);
		assert_equal_strict("root", r.body, "no path is the root");
		assert_equal_strict("GET / HTTP/1.1", server.last().request_line, "which is sent as one");

		// A tile server asks its clients to say who they are, so the caller's agent replaces the application's.
		platform::web_request named;
		named.path = "/hello";
		named.headers = {{"User-Agent", "tiles/1.0"}};
		platform::send_request(host, named);
		assert_equal_strict("tiles/1.0", loopback::header_value(server.last(), "User-Agent"),
		                    "a caller's agent is the agent");
	}

	void should_post_form_fields_as_multipart()
	{
		loopback::server server;
		server.respond("/form", {loopback::http_response(200, "OK", "form ok")});
		const auto host = connect_to(server);

		platform::web_request form;
		form.verb = platform::web_request_verb::post;
		form.path = "/form";
		form.form_data = {{"name", "value"}, {"note", "caf\xC3\xA9"}};
		const auto r = platform::send_request(host, form);

		assert_equal(200, r.status_code, "form status");
		assert_equal_strict("form ok", r.body, "form answer");
		assert_equal_strict("POST /form HTTP/1.1", server.last().request_line, "form request line");
		assert_equal_strict(std::format("multipart/form-data; boundary={}", boundary),
		                    loopback::header_value(server.last(), "Content-Type"), "form content type");
		assert_equal_strict(
			std::format("--{0}\r\nContent-Disposition: form-data; name=\"name\"\r\nContent-Type: text/plain; "
		                "charset=\"utf-8\"\r\n\r\nvalue\r\n--{0}\r\nContent-Disposition: form-data; name=\"note\"\r\n"
		                "Content-Type: text/plain; charset=\"utf-8\"\r\n\r\ncaf\xC3\xA9\r\n--{0}--",
		                boundary),
			server.last().body, "form body");
		assert_equal_strict(std::to_string(server.last().body.size()),
		                    loopback::header_value(server.last(), "Content-Length"), "the body's length is announced");

		// A POST with nothing to send is still a POST, with an empty body.
		platform::web_request empty;
		empty.verb = platform::web_request_verb::post;
		empty.path = "/form";
		platform::send_request(host, empty);
		assert_equal_strict("POST /form HTTP/1.1", server.last().request_line, "an empty post");
		assert_equal(true, server.last().body.empty(), "has no body");
		assert_equal_strict("0", loopback::header_value(server.last(), "Content-Length"), "and says so");
		assert_equal(true, loopback::header_value(server.last(), "Content-Type").empty(), "and names no type");
	}

	void should_attach_a_file_to_a_posted_form()
	{
		loopback::server server;
		const auto host = connect_to(server);

		const auto zip = temps.next_path(".zip");
		write_test_file(zip, zip_bytes);
		platform::web_request upload;
		upload.verb = platform::web_request_verb::post;
		upload.path = "/upload";
		upload.form_data = {{"k", "v"}};
		upload.file_form_data_name = "ff";
		upload.file_name = "logs.zip";
		upload.file_path = zip;
		auto r = platform::send_request(host, upload);

		assert_equal(404, r.status_code, "upload status");
		assert_equal_strict(
			std::format("--{0}\r\nContent-Disposition: form-data; name=\"k\"\r\nContent-Type: text/plain; "
		                "charset=\"utf-8\"\r\n\r\nv\r\n--{0}\r\nContent-Disposition: form-data; name=\"ff\"; "
		                "filename=\"logs.zip\"\r\nContent-Type: application/x-zip-compressed\r\n\r\n{1}\r\n--{0}--",
		                boundary, zip_bytes),
			server.last().body, "upload body");

		// What is not a zip is any bytes at all, and an extension is read whatever its case.
		const auto bytes = temps.next_path(".BIN");
		write_test_file(bytes, "binary");
		upload.file_path = bytes;
		upload.file_name = "data.bin";
		platform::send_request(host, upload);
		assert_equal(true,
		             server.last().body.find("filename=\"data.bin\"\r\nContent-Type: application/octet-stream\r\n\r\n"
		                                     "binary\r\n--") != std::string::npos,
		             "another type is octet-stream");

		const auto loud = temps.next_path(".ZIP");
		write_test_file(loud, zip_bytes);
		upload.file_path = loud;
		platform::send_request(host, upload);
		assert_equal(true, server.last().body.find("Content-Type: application/x-zip-compressed") != std::string::npos,
		             "a capital extension is a zip as well");

		// An attachment that cannot be read is left off and the rest of the request still goes, so a crash
		// report's text is not lost with its archive.
		auto unreadable = upload;
		unreadable.file_path = temps.next_path(".zip");
		const auto before = server.requests().size();
		r = platform::send_request(host, unreadable);
		assert_equal(404, r.status_code, "the request without its attachment was answered");
		assert_equal(true, server.requests().size() == before + 1, "the request was sent");
		assert_equal_strict(std::format("--{0}\r\nContent-Disposition: form-data; name=\"k\"\r\nContent-Type: "
		                                "text/plain; charset=\"utf-8\"\r\n\r\nv\r\n--{0}--",
		                                boundary),
		                    server.last().body, "the body without the attachment");
	}

	void should_follow_redirects()
	{
		loopback::server server;
		server.respond("/old", {loopback::http_response(302, "Found", "", "Location: /new\r\n")});
		server.respond("/moved",
		               {loopback::http_response(301, "Moved Permanently", "",
		                                        std::format("Location: http://127.0.0.1:{}/new\r\n", server.port()))});
		server.respond("/new", {loopback::http_response(200, "OK", "arrived", "Content-Type: text/plain\r\n")});
		server.respond("/loop", {loopback::http_response(302, "Found", "", "Location: /loop\r\n")});
		const auto host = connect_to(server);

		platform::web_request get;
		get.path = "/old";
		auto r = platform::send_request(host, get);
		assert_equal(200, r.status_code, "the redirect is followed");
		assert_equal_strict("arrived", r.body, "to its body");
		assert_equal_strict("GET /new HTTP/1.1", server.last().request_line, "at the place it named");
		assert_equal(true, r.headers.starts_with("HTTP/1.1 200 OK\r\n"), "the headers are the last response's");
		assert_equal(true, r.headers.find("Location:") == std::string::npos, "not the redirect's");
		assert_equal(2, static_cast<int>(server.requests().size()), "it took two requests");
		const auto arrived_at = std::format("http://127.0.0.1:{}/new", server.port());
		assert_equal_strict(arrived_at, r.url, "the response says where it came from");

		get.path = "/moved";
		r = platform::send_request(host, get);
		assert_equal(200, r.status_code, "an absolute location is followed");
		assert_equal_strict("arrived", r.body, "as well");
		assert_equal_strict(arrived_at, r.url, "and says where it led");

		get.path = "/new";
		r = platform::send_request(host, get);
		assert_equal_strict(arrived_at, r.url, "a response not redirected came from where it was asked for");

		// A redirect answers a POST with a GET, and a download is the body of the last response.
		platform::web_request form;
		form.verb = platform::web_request_verb::post;
		form.path = "/old";
		form.form_data = {{"k", "v"}};
		r = platform::send_request(host, form);
		assert_equal(200, r.status_code, "a posted form is redirected");
		assert_equal_strict("GET /new HTTP/1.1", server.last().request_line, "as a GET");

		const auto download = temps.next_path(".txt");
		platform::web_request fetch;
		fetch.path = "/old";
		fetch.download_file_path = download;
		r = platform::send_request(host, fetch);
		assert_equal(200, r.status_code, "a download is redirected");
		assert_equal_strict("arrived", read_test_file(download), "and holds what it arrived at");

		// A redirect that never ends is a transfer that failed.
		get.path = "/loop";
		r = platform::send_request(host, get);
		assert_equal(0, r.status_code, "a loop has no status");
		assert_equal(true, r.body.empty(), "nor a body");
	}

	void should_download_a_response_to_a_file()
	{
		loopback::server server;
		server.respond("/file", {loopback::http_response(200, "OK", "file body")});
		server.respond("/nothing", {loopback::http_response(200, "OK", "")});
		const auto big = patterned(3u << 20);
		server.respond("/big", {loopback::http_response(200, "OK", big)});
		const auto host = connect_to(server);

		const auto download = temps.next_path(".txt");
		platform::web_request fetch;
		fetch.path = "/file";
		fetch.download_file_path = download;
		auto r = platform::send_request(host, fetch);
		assert_equal(200, r.status_code, "download status");
		assert_equal(true, r.body.empty(), "a download leaves the body empty");
		assert_equal_strict("file body", read_test_file(download), "downloaded content");

		// More than one write's worth arrives whole and in order.
		const auto large = temps.next_path(".bin");
		fetch.path = "/big";
		fetch.download_file_path = large;
		r = platform::send_request(host, fetch);
		assert_equal(200, r.status_code, "a large download");
		assert_equal(true, read_test_file(large) == big, "is the file served");

		// An answer with nothing in it is a download of an empty file.
		const auto empty = temps.next_path(".txt");
		write_test_file(empty, "earlier");
		fetch.path = "/nothing";
		fetch.download_file_path = empty;
		r = platform::send_request(host, fetch);
		assert_equal(200, r.status_code, "an empty download");
		assert_equal(true, platform::exists(empty), "makes its file");
		assert_equal_strict("", read_test_file(empty), "of nothing, replacing what was there");
	}

	void should_answer_a_failed_transfer_with_no_response()
	{
		loopback::server server;
		server.respond("/short", {"HTTP/1.1 200 OK\r\nContent-Length: 100\r\nConnection: close\r\n\r\n0123456789"});
		const auto host = connect_to(server);

		// A transfer cut short is no response at all, and leaves nothing at the download path: a truncated
		// download is not to be taken for a whole one.
		platform::web_request cut;
		cut.path = "/short";
		auto r = platform::send_request(host, cut);
		assert_equal(0, r.status_code, "a body cut short has no status");
		assert_equal(true, r.body.empty(), "nor a body");
		assert_equal(true, r.headers.empty() && r.content_type.empty(), "nor headers");

		const auto cut_download = temps.next_path(".txt");
		write_test_file(cut_download, "earlier");
		cut.download_file_path = cut_download;
		r = platform::send_request(host, cut);
		assert_equal(0, r.status_code, "a download cut short has no status");
		assert_equal(false, platform::exists(cut_download), "and leaves no file, not even the one it replaced");

		// The host is made without the server being asked, and a request to one that is gone has no response.
		int closed_port = 0;
		{
			const loopback::server gone;
			closed_port = gone.port();
		}

		const auto nowhere = platform::connect_to_host("127.0.0.1", false, closed_port);
		assert_equal(true, nowhere != nullptr, "connecting does not reach the server");

		platform::web_request get;
		get.path = "/hello";
		r = platform::send_request(nowhere, get);
		assert_equal(0, r.status_code, "a refused request has no status");
		assert_equal(true, r.body.empty(), "nor a body");

		// A transfer that never started has made no file, and one that was there stays.
		const auto kept = temps.next_path(".txt");
		write_test_file(kept, "earlier");
		get.download_file_path = kept;
		r = platform::send_request(nowhere, get);
		assert_equal(0, r.status_code, "a refused download has no status");
		assert_equal_strict("earlier", read_test_file(kept), "and leaves the file that was there");

		assert_equal(0, platform::send_request(nullptr, get).status_code, "no host, no response");
	}

	void should_send_nothing_it_cannot_carry_safely()
	{
		loopback::server server;
		server.respond("/hello", {loopback::http_response(200, "OK", "hello")});
		const auto host = connect_to(server);

		// What reaches the wire is a line, so what could add one, or move the request, is not sent.
		const auto refused = [&](const platform::web_request& request, const std::string_view what)
		{
			const auto before = server.requests().size();
			const auto r = platform::send_request(host, request);
			assert_equal(0, r.status_code, what);
			assert_equal(true, server.requests().size() == before, what);
		};

		platform::web_request base;
		base.path = "/hello";
		const auto zip = temps.next_path(".zip");
		write_test_file(zip, zip_bytes);

		auto request = base;
		request.headers = {{"X-Test", "a\r\nX-Evil: 1"}};
		refused(request, "a header value that ends its line");
		request.headers = {{"X Test", "1"}};
		refused(request, "a header name that is not a token");
		request.headers = {{"Transfer-Encoding", "chunked"}};
		refused(request, "a framing header");
		request.headers = {{"Content-Length", "3"}};
		refused(request, "a length that is not the body's");

		request = base;
		request.path = "//hello";
		refused(request, "a path that names another host");
		request.path = "/a b";
		refused(request, "a path with a space");
		request.path = "/a#b";
		refused(request, "a path with a fragment");
		request.path = "/a\\b";
		refused(request, "a path with a backslash");
		request.path = "/a\x01";
		refused(request, "a path with a control character");

		request = base;
		request.verb = platform::web_request_verb::post;
		request.form_data = {{"a\"b", "v"}};
		refused(request, "a field name that ends its quotes");
		request.form_data = {{"k", "v"}};
		request.file_path = zip;
		request.file_form_data_name = "f\"f";
		request.file_name = "logs.zip";
		refused(request, "an attachment name that ends its quotes");

		// The one thing a caller may say of the body is its length, and it must be right.
		request = base;
		request.headers = {{"Content-Length", "0"}};
		assert_equal(200, platform::send_request(host, request).status_code, "a length that is the body's is sent");
		assert_equal(200, platform::send_request(host, base).status_code, "and a request that is safe still goes");

		// A host is a name, not a place the rest of a URL could be put.
		assert_equal(true, platform::connect_to_host("", false, server.port()) == nullptr, "no name");
		assert_equal(true, platform::connect_to_host("127.0.0.1/x", false, server.port()) == nullptr, "a path");
		assert_equal(true, platform::connect_to_host("127.0.0.1?x", false, server.port()) == nullptr, "a query");
		assert_equal(true, platform::connect_to_host("user@127.0.0.1", false, server.port()) == nullptr, "a user");
		assert_equal(true, platform::connect_to_host("127.0.0.1 ", false, server.port()) == nullptr, "a space");
		assert_equal(true, platform::connect_to_host("127.0.0.1", false, 70000) == nullptr, "a port past 65535");
		assert_equal(true, platform::connect_to_host("127.0.0.1", false, -1) == nullptr, "a negative port");
	}

	void should_fetch_a_whole_url()
	{
		loopback::server server;
		server.respond("/old", {loopback::http_response(302, "Found", "", "Location: /new\r\n")});
		server.respond("/new", {loopback::http_response(200, "OK", "arrived", "Content-Type: text/plain\r\n")});
		const auto origin = std::format("http://127.0.0.1:{}", server.port());

		auto r = platform::fetch(origin + "/old?x=1#part", {{"X-Test", "1"}});
		assert_equal(200, r.status_code, "a URL is fetched");
		assert_equal_strict("arrived", r.body, "and its redirect followed");
		assert_equal_strict(origin + "/new", r.url, "to where it led");
		assert_equal_strict("GET /old?x=1 HTTP/1.1", server.requests().front().request_line,
		                    "its path and query asked for, without the fragment");
		assert_equal_strict("1", loopback::header_value(server.requests().front(), "X-Test"), "with the headers given");

		r = platform::fetch(std::format("HTTP://127.0.0.1:{}", server.port()));
		assert_equal(404, r.status_code, "a scheme in capitals, and no path");
		assert_equal_strict("GET / HTTP/1.1", server.last().request_line, "asks for the root");
		r = platform::fetch(origin + "/a b?q=\xC3\xA9");
		assert_equal_strict("GET /a%20b?q=%C3%A9 HTTP/1.1", server.last().request_line,
		                    "what a request line cannot carry is percent-encoded");

		assert_equal(0, platform::fetch("ftp://127.0.0.1/x").status_code, "another scheme is not fetched");
		assert_equal(0, platform::fetch("http://").status_code, "nor a URL with no host");
		assert_equal(0, platform::fetch("http://127.0.0.1:99999/").status_code, "nor one with no such port");
		assert_equal(0, platform::fetch(std::format("http://user@127.0.0.1:{}/new", server.port())).status_code,
		             "nor one with a user");
		assert_equal(0, platform::fetch("hello").status_code, "nor what is not a URL");
	}

	void should_read_data_urls()
	{
		const auto read = [](const std::string_view url, const std::string_view media_type, const std::string_view data)
		{
			const auto parsed = platform::parse_data_url(url);
			assert_equal(true, parsed.has_value(), url, "is read");
			if (!parsed) return;
			assert_equal_strict(media_type, parsed->media_type, url, "media type");
			assert_equal_strict(data, parsed->data, url, "data");
		};

		read("data:text/plain;base64,aGVsbG8gd29ybGQ=", "text/plain", "hello world");
		read("DATA:image/PNG;BASE64,iVBORw0KGgo=", "image/png", std::string_view("\x89PNG\r\n\x1a\n", 8));
		read("data:,Hello%2C%20World%21", "text/plain;charset=US-ASCII", "Hello, World!");
		read("data:text/html;charset=utf-8,%3Ch1%3E%C3%A9%3C%2Fh1%3E", "text/html;charset=utf-8", "<h1>\xC3\xA9</h1>");
		read("data:;charset=utf-8,x", "text/plain;charset=utf-8", "x");
		read("data:text/plain;base64,aGVs bG8=\n", "text/plain", "hello");
		read("data:text/plain;base64,aGVsbG8", "text/plain", "hello");
		read("data:text/plain ; base64 ,aGk=", "text/plain", "hi");
		read("data:image/svg+xml,<svg/>#part", "image/svg+xml", "<svg/>");
		read("data:nonsense,x", "text/plain;charset=US-ASCII", "x");
		read("data:,100%zz", "text/plain;charset=US-ASCII", "100%zz");
		read("data:,", "text/plain;charset=US-ASCII", "");

		assert_equal(false, platform::parse_data_url("data:text/plain;base64,a").has_value(), "a lone base64 digit");
		assert_equal(false, platform::parse_data_url("data:text/plain;base64,ab!c").has_value(), "base64 that is not");
		assert_equal(false, platform::parse_data_url("data:text/plain").has_value(), "no comma");
		assert_equal(false, platform::parse_data_url("http://example.com/").has_value(), "another scheme");

		auto r = platform::fetch("data:text/plain;base64,aGVsbG8gd29ybGQ=");
		assert_equal(200, r.status_code, "the synchronous client answers a data: URL");
		assert_equal_strict("hello world", r.body, "with its bytes");
		assert_equal_strict("text/plain", r.content_type, "and its media type");
		assert_equal_strict("data:text/plain;base64,aGVsbG8gd29ybGQ=", r.url, "from where it was asked for");
		assert_equal(0, platform::fetch("data:text/plain;base64,a").status_code, "and fails one it cannot read");
	}

	// What an asynchronous GET's callbacks were given, once it has finished.
	struct async_answer
	{
		std::vector<std::string> events;
		std::string url;
		int status = 0;
		std::string content_type;
		uint64_t content_length = 0;
		std::string body;
	};

	async_answer get_async(platform::async_http_session& session, const std::string& url)
	{
		struct state
		{
			std::mutex mutex;
			std::condition_variable finished;
			async_answer answer;
			bool done = false;
		};

		const auto shared = std::make_shared<state>();
		const auto note = [shared](const std::string_view event, const auto& change)
		{
			{
				std::lock_guard lock(shared->mutex);
				shared->answer.events.emplace_back(event);
				change(shared->answer);
				shared->done = event == "complete" || event == "error";
			}
			shared->finished.notify_all();
		};

		platform::async_http_callbacks callbacks;
		callbacks.on_url = [note](std::string where)
		{
			note("url", [&](async_answer& a) { a.url = std::move(where); });
		};
		callbacks.on_headers = [note](const int status, std::string type, const uint64_t length)
		{
			note("headers", [&](async_answer& a)
			{
				a.status = status;
				a.content_type = std::move(type);
				a.content_length = length;
			});
		};
		callbacks.on_data = [note](const uint8_t* data, const size_t size)
		{
			note("data", [&](async_answer& a) { a.body.append(reinterpret_cast<const char*>(data), size); });
		};
		callbacks.on_complete = [note]
		{
			note("complete", [](async_answer&) {});
		};
		callbacks.on_error = [note](const std::string&)
		{
			note("error", [](async_answer&) {});
		};

		const auto request = session.get(url, std::move(callbacks));
		std::unique_lock lock(shared->mutex);
		assert_equal(true, shared->finished.wait_for(lock, 10s, [&] { return shared->done; }), url, "finishes");
		auto answer = shared->answer;
		// Pieces of the body arrive in as many callbacks as the transfer takes.
		std::erase(answer.events, "data");
		return answer;
	}

	std::string joined(const std::vector<std::string>& events)
	{
		std::string text;
		for (const auto& event : events) text += text.empty() ? event : ", " + event;
		return text;
	}

	void should_say_where_an_asynchronous_get_came_from()
	{
		loopback::server server;
		server.respond("/old", {loopback::http_response(302, "Found", "", "Location: /new\r\n")});
		server.respond("/new", {loopback::http_response(200, "OK", "arrived", "Content-Type: text/plain\r\n")});
		const auto origin = std::format("http://127.0.0.1:{}", server.port());
		const auto session = platform::create_async_http_session("LibDesktop-Tests/2.0");
		assert_equal(true, session != nullptr, "a session is made");

		auto answer = get_async(*session, origin + "/old");
		assert_equal_strict("url, headers, complete", joined(answer.events), "where it came from, before its headers");
		assert_equal_strict(origin + "/new", answer.url, "which is where the redirect led");
		assert_equal(200, answer.status, "the response is the last one");
		assert_equal_strict("arrived", answer.body, "with its body");

		answer = get_async(*session, origin + "/new");
		assert_equal_strict(origin + "/new", answer.url, "a response not redirected came from where it was asked for");

		const auto data = "data:text/plain;base64,aGVsbG8gd29ybGQ="s;
		answer = get_async(*session, data);
		assert_equal_strict("url, headers, complete", joined(answer.events),
		                    "a data: URL is answered as a server would");
		assert_equal_strict(data, answer.url, "from itself");
		assert_equal(200, answer.status, "with success");
		assert_equal_strict("text/plain", answer.content_type, "its media type");
		assert_equal(11, static_cast<int>(answer.content_length), "its length");
		assert_equal_strict("hello world", answer.body, "and its bytes");

		answer = get_async(*session, "data:,");
		assert_equal_strict("url, headers, complete", joined(answer.events), "an empty one has no data");
		assert_equal_strict("text/plain;charset=US-ASCII", answer.content_type, "and the default media type");

		answer = get_async(*session, "data:text/plain;base64,a");
		assert_equal_strict("error", joined(answer.events), "one that cannot be read fails");
	}
}

void register_platform_web_tests(test_registry& tests)
{
	tests.add("Should read the status, headers and body of a response"s,
	          should_read_the_status_headers_and_body_of_a_response);
	tests.add("Should carry the path, query and headers of a request"s,
	          should_carry_the_path_query_and_headers_of_a_request);
	tests.add("Should post form fields as multipart"s, should_post_form_fields_as_multipart);
	tests.add("Should attach a file to a posted form"s, should_attach_a_file_to_a_posted_form);
	tests.add("Should follow redirects"s, should_follow_redirects);
	tests.add("Should download a response to a file"s, should_download_a_response_to_a_file);
	tests.add("Should answer a failed transfer with no response"s, should_answer_a_failed_transfer_with_no_response);
	tests.add("Should send nothing it cannot carry safely"s, should_send_nothing_it_cannot_carry_safely);
	tests.add("Should fetch a whole URL"s, should_fetch_a_whole_url);
	tests.add("Should read data URLs"s, should_read_data_urls);
	tests.add("Should say where an asynchronous get came from"s, should_say_where_an_asynchronous_get_came_from);
}
