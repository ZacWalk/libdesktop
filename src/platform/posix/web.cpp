// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The HTTP client as platform:: offers it, over the system's libcurl: the contract of the Windows
// client, with TLS checked against the system's certificate authorities and the proxy the environment names,
// and the connectivity check and verified download that go with it. The policy every transfer is made under is
// here, and the asynchronous session (async_web.cpp) makes its transfers under it too.
//
// Every call blocks the thread that makes it, so a caller is a worker, never the UI thread. libcurl forbids two
// threads on one easy handle at once, so a host keeps a few idle handles: a request takes one for the length of
// its transfer and puts it back, and threads that share a host overlap on handles - and connections - of their own.

#include "libdesktop/platform.h"
#include "curl_internal.h"
#include "web_internal.h"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

core_assert_movable(platform::web_request);
core_assert_movable(platform::web_response);

namespace
{
	// The Windows client's delimiter, so a server sees the same bytes from either.
	constexpr std::string_view multipart_boundary = "54B8723DE6044695A68C838E8BF0CB00";
	// A body is held in memory whole, and refused past what the Windows client takes.
	constexpr uint64_t max_content_bytes = 0xFFFFFFFFull;
	constexpr size_t max_idle_handles = 4;
	constexpr size_t max_digest_file_bytes = 1024;
	constexpr long default_connect_seconds = 30;
	constexpr long default_stall_seconds = 30;

	std::atomic<long> connect_seconds = default_connect_seconds;
	std::atomic<long> stall_seconds = default_stall_seconds;

	char ascii_lower(const char c)
	{
		return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
	}

	bool iequals(const std::string_view a, const std::string_view b)
	{
		return std::ranges::equal(a, b, [](const char x, const char y) { return ascii_lower(x) == ascii_lower(y); });
	}

	std::string_view trim_blanks(std::string_view text)
	{
		while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
		while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
		return text;
	}

	bool header_token(const std::string_view text)
	{
		return !text.empty() && std::ranges::all_of(text, [](const unsigned char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
			       std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) != std::string_view::npos;
		});
	}

	bool multipart_name(const std::string_view text)
	{
		return platform::posix_detail::header_value(text) && text.find_first_of("\"\\") == std::string_view::npos;
	}

	struct curl_deleter
	{
		void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
	};

	using curl_ptr = std::unique_ptr<CURL, curl_deleter>;

	struct slist_deleter
	{
		void operator()(curl_slist* list) const { curl_slist_free_all(list); }
	};

	using slist_ptr = std::unique_ptr<curl_slist, slist_deleter>;

	// What the callbacks collect from one transfer.
	struct transfer
	{
		std::string headers;
		std::string body;
		core::file_path download_path;
		platform::file_ptr download;
		// Set once the file exists, so what is at download_path came from this request, whole or not.
		bool download_created = false;
	};

	bool create_download(transfer& t)
	{
		t.download = platform::open_file(t.download_path, platform::file_open_mode::create);
		t.download_created = t.download != nullptr;
		return t.download_created;
	}

	// libcurl is C: an exception must not cross it, and a short count stops the transfer.
	size_t collect_header(char* data, const size_t size, const size_t count, void* user)
	{
		auto& t = *static_cast<transfer*>(user);
		const auto length = size * count;

		try
		{
			const std::string_view line(data, length);
			// The answer to a redirect, or to a proxy, is not the response: the last block of headers is.
			if (line.starts_with("HTTP/")) t.headers.clear();
			t.headers.append(line);
			return length;
		}
		catch (...)
		{
			return 0;
		}
	}

	size_t collect_body(char* data, const size_t size, const size_t count, void* user)
	{
		auto& t = *static_cast<transfer*>(user);
		const auto length = size * count;

		try
		{
			if (t.download_path.is_empty())
			{
				t.body.append(data, length);
				return length;
			}

			if (!t.download && !create_download(t)) return 0;
			return t.download->write(reinterpret_cast<const uint8_t*>(data), length) == length ? length : 0;
		}
		catch (...)
		{
			return 0;
		}
	}

	// The path and query a request line carries, or nothing where it could not carry them safely.
	std::optional<std::string> request_target(const platform::web_request& req)
	{
		// WinINet sends an object name that lacks its leading '/' as though it had one, and download_and_verify
		// passes a bare file name.
		auto target = req.path.empty() ? std::string("/") : req.path.front() == '/' ? req.path : "/" + req.path;
		if (target.size() >= INT_MAX || target.starts_with("//")) return {};
		if (std::ranges::any_of(target,
		                        [](const unsigned char c) { return c <= 32 || c == 127 || c == '\\' || c == '#'; }))
			return {};

		if (!req.query.empty())
		{
			target += !target.contains('?') ? '?' : '&';
			bool is_first = true;

			for (const auto& [name, value] : req.query)
			{
				if (!is_first) target += '&';
				target += platform::url_encode(name);
				target += '=';
				target += platform::url_encode(value);
				is_first = false;
			}
		}

		return target.size() < INT_MAX ? std::optional(std::move(target)) : std::nullopt;
	}

	void begin_part(std::string& content, const std::string_view disposition, const std::string_view type)
	{
		content += "--";
		content += multipart_boundary;
		content += "\r\nContent-Disposition: form-data; ";
		content += disposition;
		content += "\r\nContent-Type: ";
		content += type;
		content += "\r\n\r\n";
	}

	// The body of a POST: the form fields and the attachment as multipart/form-data, byte for byte what the
	// Windows client sends. An attachment that cannot be opened is left off, so what goes with it - a crash
	// report's text - still goes; one that opens and cannot be read whole fails the request, since half a file is
	// not to be sent as the file. Nothing is returned where the request is not one to send.
	std::optional<std::string> post_content(const platform::web_request& req, bool& is_multipart)
	{
		std::string content;
		is_multipart = false;

		for (const auto& [name, value] : req.form_data)
		{
			if (!multipart_name(name) || content.size() + name.size() + value.size() + 256 > max_content_bytes)
				return {};

			begin_part(content, std::format("name=\"{}\"", name), "text/plain; charset=\"utf-8\"");
			content += value;
			content += "\r\n";
			is_multipart = true;
		}

		platform::file_ptr attachment;

		if (!req.file_path.is_empty() && !req.file_form_data_name.empty())
		{
			attachment = platform::open_file(req.file_path, platform::file_open_mode::read);
			if (!attachment) core::log("platform::send_request", std::format("could not read {}", req.file_path.str()));
		}

		if (attachment)
		{
			if (!multipart_name(req.file_form_data_name) || !multipart_name(req.file_name)) return {};

			const auto size = attachment->size();
			if (size > max_content_bytes ||
			    content.size() + req.file_form_data_name.size() + req.file_name.size() + size + 512 > max_content_bytes)
				return {};

			begin_part(content, std::format("name=\"{}\"; filename=\"{}\"", req.file_form_data_name, req.file_name),
			           iequals(req.file_path.extension(), ".zip") ? "application/x-zip-compressed"
			                                                      : "application/octet-stream");

			const auto start = content.size();
			content.resize(start + size);
			if (attachment->read(reinterpret_cast<uint8_t*>(content.data()) + start, size) != size) return {};
			content += "\r\n";
			is_multipart = true;
		}

		if (is_multipart)
		{
			content += "--";
			content += multipart_boundary;
			content += "--";
		}

		return content;
	}

	// The lines libcurl is given for the request's headers, or nothing where one is not safe to send.
	std::optional<std::vector<std::string>> header_lines(const platform::web_request& req, const size_t content_size)
	{
		std::vector<std::string> lines;

		for (const auto& [name, value] : req.headers)
		{
			if (!header_token(name) || !platform::posix_detail::header_value(value) ||
			    iequals(name, "Transfer-Encoding"))
				return {};

			if (iequals(name, "Content-Length"))
			{
				// libcurl announces the length it counts, so a caller's must be that one.
				const auto length = platform::posix_detail::parse_length(trim_blanks(value));
				if (!length || *length != content_size) return {};
				continue;
			}

			lines.push_back(std::format("{}: {}", name, value));
		}

		return lines;
	}
}

struct platform::web_host
{
	bool secure = true;
	bool loopback = false;
	std::string name;
	// host[:port] as a URL has it, an IPv6 address in brackets.
	std::string authority;
	std::string user_agent;

	std::mutex mutex;
	std::vector<curl_ptr> idle;
};

namespace
{
	curl_ptr take_handle(platform::web_host& host)
	{
		{
			std::lock_guard lock(host.mutex);

			if (!host.idle.empty())
			{
				auto handle = std::move(host.idle.back());
				host.idle.pop_back();
				return handle;
			}
		}

		return curl_ptr(curl_easy_init());
	}

	// Only a handle whose transfer succeeded comes back: the connection of a failed one is not worth keeping.
	void return_handle(platform::web_host& host, curl_ptr handle)
	{
		curl_easy_reset(handle.get());
		std::lock_guard lock(host.mutex);
		if (host.idle.size() < max_idle_handles) host.idle.push_back(std::move(handle));
	}

	// Answers false where any option was refused: a request is never sent with part of its settings.
	bool configure(CURL* easy, const platform::web_host& host, const std::string& url, curl_slist* headers,
	               const std::string* content, transfer& t, char* error)
	{
		if (!platform::posix_detail::apply_transfer_policy(easy, host.secure, host.loopback, host.user_agent.c_str(),
		                                                   error))
			return false;

		CURLcode status = CURLE_OK;
		const auto set = [&](const CURLoption option, auto value)
		{
			if (status == CURLE_OK) status = curl_easy_setopt(easy, option, value);
		};

		set(CURLOPT_URL, url.c_str());

		if (headers) set(CURLOPT_HTTPHEADER, headers);

		if (content)
		{
			set(CURLOPT_POST, 1L);
			set(CURLOPT_POSTFIELDS, content->c_str());
			set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(content->size()));
		}

		set(CURLOPT_HEADERFUNCTION, collect_header);
		set(CURLOPT_HEADERDATA, static_cast<void*>(&t));
		set(CURLOPT_WRITEFUNCTION, collect_body);
		set(CURLOPT_WRITEDATA, static_cast<void*>(&t));
		return status == CURLE_OK;
	}

	void refuse(const platform::web_host& host, const std::string_view why)
	{
		core::log_once("platform::send_request", std::format("{}: not sent: {}", host.name, why));
	}
}

bool platform::posix_detail::curl_ready()
{
	// libcurl's global state is not safe to set up while another thread is using it, so it is made once, here,
	// before the first handle exists.
	static const bool ready = []
	{
		const auto code = curl_global_init(CURL_GLOBAL_DEFAULT);
		if (code != CURLE_OK)
			core::log("platform::web", std::format("libcurl did not start: {}", curl_easy_strerror(code)));
		return code == CURLE_OK;
	}();
	return ready;
}

bool platform::posix_detail::header_value(const std::string_view text)
{
	return text.size() < INT_MAX &&
	       std::ranges::none_of(text, [](const unsigned char c) { return (c < 32 && c != '\t') || c == 127; });
}

std::optional<uint64_t> platform::posix_detail::parse_length(const std::string_view text)
{
	uint64_t value = 0;
	if (text.empty()) return {};
	const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
	if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return {};
	return value;
}

bool platform::posix_detail::is_loopback_host(const std::string_view host)
{
	if (iequals(host, "localhost") || host == "::1" || host == "[::1]") return true;

	in_addr address{};
	return ::inet_pton(AF_INET, std::string(host).c_str(), &address) == 1 && (ntohl(address.s_addr) >> 24) == 127;
}

bool platform::posix_detail::apply_transfer_policy(CURL* const easy, const bool secure, const bool loopback,
                                                   const char* const user_agent, char* const error)
{
	CURLcode status = CURLE_OK;
	const auto set = [&](const CURLoption option, auto value)
	{
		if (status == CURLE_OK) status = curl_easy_setopt(easy, option, value);
	};

	set(CURLOPT_ERRORBUFFER, error);
	// Called from worker threads, so libcurl installs no signal handler of its own.
	set(CURLOPT_NOSIGNAL, 1L);
	set(CURLOPT_USERAGENT, user_agent);

	// Redirects are followed, to ten, as the Windows client follows them; a secure host is never sent to an
	// insecure address, which would hand the rest of the exchange to whoever can see it.
	set(CURLOPT_FOLLOWLOCATION, 1L);
	set(CURLOPT_MAXREDIRS, 10L);
	set(CURLOPT_PROTOCOLS_STR, "http,https");
	set(CURLOPT_REDIR_PROTOCOLS_STR, secure ? "https" : "http,https");

	set(CURLOPT_SSL_VERIFYPEER, 1L);
	set(CURLOPT_SSL_VERIFYHOST, 2L);
	set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));

	// libcurl would wait for ever on a server that never answers, and a worker must not be held for good.
	set(CURLOPT_CONNECTTIMEOUT, connect_seconds.load());
	set(CURLOPT_LOW_SPEED_LIMIT, 1L);
	set(CURLOPT_LOW_SPEED_TIME, stall_seconds.load());

	if (loopback) set(CURLOPT_PROXY, "");
	set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
	return status == CURLE_OK;
}

bool platform::posix_detail::has_online_interface(const ifaddrs* interfaces)
{
	constexpr unsigned int required = IFF_UP | IFF_RUNNING;

	for (const auto* i = interfaces; i != nullptr; i = i->ifa_next)
	{
		if (i->ifa_addr == nullptr || (i->ifa_flags & required) != required || (i->ifa_flags & IFF_LOOPBACK) != 0)
			continue;

		if (i->ifa_addr->sa_family == AF_INET)
		{
			const auto address = ntohl(reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr);
			// 169.254.0.0/16 is where an interface falls back when nothing gave it an address.
			if (address != 0 && (address >> 16) != 0xA9FE) return true;
		}
		else if (i->ifa_addr->sa_family == AF_INET6)
		{
			const auto& address = reinterpret_cast<const sockaddr_in6*>(i->ifa_addr)->sin6_addr;
			if (!IN6_IS_ADDR_LINKLOCAL(&address) && !IN6_IS_ADDR_UNSPECIFIED(&address) &&
			    !IN6_IS_ADDR_LOOPBACK(&address))
				return true;
		}
	}

	return false;
}

// What InternetGetConnectedState answers on Windows: whether the machine has a way out. It reads the interfaces
// the kernel lists, in an instant, where probing the network would wait on it. Callers skip their network work
// when this is false, so a wrong "online" costs a request that fails and a wrong "offline" costs the feature;
// where the interfaces cannot be listed, the answer is yes.
bool platform::is_online()
{
	ifaddrs* interfaces = nullptr;

	if (::getifaddrs(&interfaces) != 0)
	{
		core::log_once(__FUNCTION__, std::format("the interfaces cannot be listed ({}); assuming a connection",
		                                         std::strerror(errno)));
		return true;
	}

	const std::unique_ptr<ifaddrs, void (*)(ifaddrs*)> owner(interfaces, ::freeifaddrs);
	return posix_detail::has_online_interface(interfaces);
}

void platform::posix_detail::test_set_web_timeouts(const long connect_in, const long stall_in)
{
	connect_seconds = connect_in > 0 ? connect_in : default_connect_seconds;
	stall_seconds = stall_in > 0 ? stall_in : default_stall_seconds;
}

// Asks nothing of the network, as on Windows: the first request finds the server, so a host for an address
// that is down is made all the same.
platform::web_host_ptr platform::connect_to_host(const std::string_view host, const bool secure, const int port)
{
	const auto user_agent = core::app_name();
	if (host.empty() || host.size() >= INT_MAX || port < 0 || port > 65535 || !posix_detail::header_value(user_agent))
		return nullptr;

	for (const unsigned char c : host)
	{
		if (c <= 32 || c == 127 || std::string_view("/\\?#@").find(static_cast<char>(c)) != std::string_view::npos)
			return nullptr;
	}

	if (!posix_detail::curl_ready()) return nullptr;

	auto result = std::make_shared<web_host>();
	result->secure = secure;
	result->loopback = posix_detail::is_loopback_host(host);
	result->name = std::string(host);
	result->user_agent = std::string(user_agent);
	result->authority = host.contains(':') && host.front() != '[' ? std::format("[{}]", host) : std::string(host);
	if (port != 0) result->authority += std::format(":{}", port);
	return result;
}

platform::web_response platform::send_request(const web_host_ptr& host, const web_request& req)
{
	web_response result;
	if (!host) return result;

	const auto target = request_target(req);
	if (!target)
	{
		refuse(*host, "the path cannot be carried safely");
		return result;
	}

	const bool is_post = req.verb == web_request_verb::post;
	std::string content;
	bool is_multipart = false;

	if (is_post)
	{
		auto built = post_content(req, is_multipart);
		if (!built)
		{
			refuse(*host, "the form or its attachment cannot be sent");
			return result;
		}

		content = std::move(*built);
	}

	auto lines = header_lines(req, content.size());
	if (!lines)
	{
		refuse(*host, "a header cannot be carried safely");
		return result;
	}

	if (is_multipart)
		lines->push_back(std::format("Content-Type: multipart/form-data; boundary={}", multipart_boundary));
	// A POST of nothing says nothing of its type, where libcurl would call it a form.
	else if (is_post && std::ranges::none_of(req.headers,
	                                         [](const auto& header) { return iequals(header.first, "Content-Type"); }))
		lines->push_back("Content-Type:");
	// Without this a large body waits a moment for a "100 Continue" that a server may never send.
	if (is_post) lines->push_back("Expect:");

	curl_slist* list = nullptr;

	for (const auto& line : *lines)
	{
		auto* const next = curl_slist_append(list, line.c_str());

		if (!next)
		{
			curl_slist_free_all(list);
			return result;
		}

		list = next;
	}

	const slist_ptr headers(list);
	transfer t;
	t.download_path = req.download_file_path;
	const bool is_download = !t.download_path.is_empty();

	auto easy = take_handle(*host);
	if (!easy) return result;

	const auto url = std::format("{}://{}{}", host->secure ? "https" : "http", host->authority, *target);
	char error[CURL_ERROR_SIZE] = {};
	auto code = CURLE_FAILED_INIT;

	if (configure(easy.get(), *host, url, list, is_post ? &content : nullptr, t, error))
	{
		code = curl_easy_perform(easy.get());
		// A body of no bytes never reaches the callback, and its download is a file all the same.
		if (code == CURLE_OK && is_download && !t.download && !create_download(t)) code = CURLE_WRITE_ERROR;
	}

	// Closed before it is judged, and before it can be removed.
	t.download.reset();

	if (code != CURLE_OK)
	{
		// A transfer that failed or was cut short is no response: status 0 and no body. What it left at the
		// download path is removed, so the caller cannot validate and run whatever is there - an installer from
		// an earlier session, which is exactly the file a download replaces.
		const std::string reason = error[0] != 0 ? error : curl_easy_strerror(code);
		core::log_once("platform::send_request", std::format("{}: {}", host->name, reason));

		if (is_download)
		{
			if (t.download_created) platform::delete_file(t.download_path);
			core::log("platform::send_request", std::format("could not download {}", t.download_path.str()));
		}

		return result;
	}

	long status = 0;
	const char* content_type = nullptr;
	const char* effective_url = nullptr;
	curl_easy_getinfo(easy.get(), CURLINFO_RESPONSE_CODE, &status);
	curl_easy_getinfo(easy.get(), CURLINFO_CONTENT_TYPE, &content_type);
	curl_easy_getinfo(easy.get(), CURLINFO_EFFECTIVE_URL, &effective_url);

	result.status_code = static_cast<int>(status);
	result.headers = std::move(t.headers);
	result.body = std::move(t.body);
	if (content_type) result.content_type = trim_blanks(content_type);
	// Where the redirects led, so the caller can read what the server sent against the server's own address.
	result.url = effective_url ? std::string(effective_url) : url;

	return_handle(*host, std::move(easy));
	return result;
}

namespace
{
	int hex_value(const char c)
	{
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	}

	// The SHA-256 a publisher serves beside a file, as `sha256sum` writes it: the digest in hex, then perhaps a name.
	std::optional<core::sha256_digest> published_digest(const platform::web_host_ptr& host,
	                                                    const std::string_view file_name)
	{
		platform::web_request req;
		req.path = std::format("{}.sha256", file_name);

		const auto response = platform::send_request(host, req);
		if (response.status_code != 200 || response.body.size() > max_digest_file_bytes) return {};

		constexpr std::string_view blanks = " \t\r\n";
		std::string_view text = response.body;
		text.remove_prefix(std::min(text.find_first_not_of(blanks), text.size()));

		const auto token = text.substr(0, text.find_first_of(blanks));
		core::sha256_digest digest{};
		if (token.size() != digest.size() * 2) return {};

		for (size_t i = 0; i != digest.size(); ++i)
		{
			const auto high = hex_value(token[2 * i]);
			const auto low = hex_value(token[2 * i + 1]);
			if (high < 0 || low < 0) return {};
			digest[i] = static_cast<uint8_t>(high << 4 | low);
		}

		return digest;
	}

	// The downloaded file's path where it came whole and is the file its publisher's digest names, and nothing
	// where it did not. The digest is asked for first, so a host that publishes none is not asked for the file.
	// The bytes are staged beside their destination and renamed into place once they verify: a download that
	// fails leaves nothing behind, and a file of that name already there is never replaced by one that is wrong.
	core::file_path download_verified(const platform::web_host_ptr& host, const std::string_view file_name,
	                                  const core::folder_path& folder)
	{
		constexpr std::string_view context = "platform::download_and_verify";

		if (!host || folder.is_empty() || !platform::is_valid_file_name(file_name))
		{
			core::log(context, std::format("not a download to make: {}", file_name));
			return {};
		}

		const auto expected = published_digest(host, file_name);
		if (!expected)
		{
			core::log(context, std::format("{} has no published SHA-256", file_name));
			return {};
		}

		if (!platform::exists(folder) && platform::create_folder(folder).failed())
		{
			core::log(context, std::format("could not make {}", folder.text()));
			return {};
		}

		const auto staged = platform::temp_file(".download", folder);
		bool is_placed = false;
		const core::scope_exit remove_staged([&]
		{
			if (!is_placed) platform::delete_file(staged);
		});

		platform::web_request req;
		req.path = std::string(file_name);
		req.download_file_path = staged;

		const auto response = platform::send_request(host, req);
		if (response.status_code != 200)
		{
			core::log(context, std::format("{} was answered with status {}", file_name, response.status_code));
			return {};
		}

		const auto actual = platform::file_sha256(staged);
		if (!actual || *actual != *expected)
		{
			core::log(context, std::format("{} does not match its published SHA-256", file_name));
			return {};
		}

		const auto destination = folder.combine_file(file_name);
		const auto placed = platform::move_file(staged, destination, false);
		if (placed.failed())
		{
			core::log(context, placed.format_error(std::format("could not place {}", file_name)));
			return {};
		}

		is_placed = true;
		return destination;
	}
}

void platform::posix_detail::download_and_verify_to(const web_host_ptr& host, const std::string_view file_name,
                                                    const core::folder_path& folder,
                                                    const core::function_ref<void(core::file_path)> complete)
{
	const auto path = download_verified(host, file_name, folder);
	if (complete) complete(path);
}

// Windows holds an installer to its Authenticode signature against expected_signer. A file here carries none to
// check, so it is held to the digest its publisher serves beside it: that it is the file published, and whole, over
// TLS from the host the caller named.
void platform::download_and_verify(const std::string_view host, const std::string_view file_name,
                                   const std::string_view /*expected_signer*/,
                                   const core::function_ref<void(core::file_path)> complete)
{
	const auto updates_folder = known_path(known_folder::app_cache_data).combine("updates");
	create_folder(updates_folder);
	posix_detail::download_and_verify_to(connect_to_host(host), file_name, updates_folder, complete);
}
