// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Instance coordination over POSIX: the requests a second launch forwards to the running instance over a Unix
// socket, the signals that wake it, and the folder their sockets and locks live in.

#include "libdesktop/platform.h"
#include "desktop_internal.h"
#include "system.h"
#include "../crash_internal.h"
#include "../threads_internal.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace
{
	using steady_clock = std::chrono::steady_clock;

	constexpr size_t max_name_bytes = 128;
	constexpr size_t max_request_files = 256;
	constexpr size_t max_request_bytes = 1024 * 1024;
	constexpr size_t max_path_bytes = 4096;
	constexpr size_t header_bytes = 8;
	constexpr size_t length_bytes = 4;

	// A request opens with its tag, whose last byte is the protocol version, and the length of what follows: each file
	// is a length and its UTF-8 path. A signal is its tag alone. Integers are big-endian.
	constexpr std::array<char, 4> request_tag{'L', 'D', 'I', 1};
	constexpr std::array<char, 4> signal_tag{'L', 'D', 'S', 1};

	// A client that connects and says nothing must not hold the listener.
	constexpr auto request_read_timeout = std::chrono::seconds(2);
	constexpr auto retry_interval = std::chrono::milliseconds(10);

	bool valid_name(const std::string_view name)
	{
		return !name.empty() && name.size() <= max_name_bytes &&
		       std::ranges::all_of(name, [](const char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
			       c == '-';
		});
	}

	// A file name is a UTF-8 string everywhere else in libdesktop, so bytes that are not one are refused here rather
	// than handed on.
	bool valid_utf8(const std::string_view text)
	{
		for (size_t i = 0; i < text.size();)
		{
			const auto lead = static_cast<uint8_t>(text[i]);
			if (lead < 0x80)
			{
				++i;
				continue;
			}

			size_t length = 0;
			uint32_t code = 0;
			uint32_t minimum = 0;
			if (lead >= 0xC2 && lead <= 0xDF)
			{
				length = 2;
				code = lead & 0x1Fu;
				minimum = 0x80;
			}
			else if ((lead & 0xF0) == 0xE0)
			{
				length = 3;
				code = lead & 0x0Fu;
				minimum = 0x800;
			}
			else if (lead >= 0xF0 && lead <= 0xF4)
			{
				length = 4;
				code = lead & 0x07u;
				minimum = 0x10000;
			}
			else return false;

			if (text.size() - i < length) return false;
			for (size_t k = 1; k < length; ++k)
			{
				const auto next = static_cast<uint8_t>(text[i + k]);
				if ((next & 0xC0) != 0x80) return false;
				code = code << 6 | (next & 0x3Fu);
			}
			if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return false;
			i += length;
		}
		return true;
	}

	// What core::file_path can carry, and a handler can open: absolute, naming something, with no backslash, which
	// core's paths read as a separator.
	bool valid_instance_path(const std::string_view text)
	{
		return text.size() > 1 && text.size() <= max_path_bytes && core::is_path(text) && text.back() != '/' &&
		       text.find_first_of(std::string_view("\\\0", 2)) == std::string_view::npos && valid_utf8(text);
	}

	void put_u32(std::string& out, const size_t value)
	{
		for (auto shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((value >> shift) & 0xFF));
	}

	uint32_t get_u32(const uint8_t* const bytes)
	{
		return static_cast<uint32_t>(bytes[0]) << 24 | static_cast<uint32_t>(bytes[1]) << 16 |
		       static_cast<uint32_t>(bytes[2]) << 8 | static_cast<uint32_t>(bytes[3]);
	}

	std::string claim_name(const std::string_view name)
	{
		return std::format("libdesktop.request.{}.{}", ::geteuid(), name);
	}

	bool socket_of_ours(const std::string& path)
	{
		struct stat info{};
		return ::lstat(path.c_str(), &info) == 0 && S_ISSOCK(info.st_mode) && info.st_uid == ::geteuid();
	}

	std::optional<sockaddr_un> socket_address(const std::string& path)
	{
		sockaddr_un address{};
		if (path.empty() || path.size() >= sizeof(address.sun_path)) return std::nullopt;
		address.sun_family = AF_UNIX;
		std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
		return address;
	}

	// A folder in /tmp that only this user can use, for where there is no runtime folder.
	std::string temporary_folder(const bool create)
	{
		const auto folder = std::format("/tmp/libdesktop-{}", ::geteuid());
		if (create && ::mkdir(folder.c_str(), 0700) != 0 && errno != EEXIST) return {};
		return platform::posix_detail::owned_folder(folder, false, true) ? folder : std::string{};
	}

	// A socket's path holds a little over a hundred bytes, which a long runtime folder can leave too few for its name:
	// it then goes in /tmp. Nothing if neither has room.
	std::string socket_path_for(const std::string_view file_name)
	{
		for (const auto temporary : {false, true})
		{
			const auto folder = temporary ? temporary_folder(true) : platform::posix_detail::runtime_folder();
			auto path = std::format("{}/{}", folder, file_name);
			if (!folder.empty() && socket_address(path)) return path;
		}
		return {};
	}

	bool peer_is_current_user(const int connection)
	{
		const auto user = platform::sys::peer_user(connection);
		return user && *user == ::geteuid();
	}

	// Whether the far end of a connection has closed it, which is how a sender that stopped waiting looks. A sender
	// that has only finished writing is still waiting for its answer.
	bool peer_closed(const int connection)
	{
		pollfd event{connection, POLLOUT, 0};
		if (::poll(&event, 1, 0) > 0 && (event.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) return true;
#ifdef __APPLE__
		char zero = 0;
		if (::send(connection, &zero, 0, platform::sys::send_flags() | MSG_DONTWAIT) < 0 &&
		    (errno == EPIPE || errno == ECONNRESET || errno == ENOTCONN))
			return true;
#endif
		return false;
	}

	int remaining_ms(const steady_clock::time_point deadline)
	{
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - steady_clock::now()).count();
		return left <= 0 ? 0 : static_cast<int>(std::min<int64_t>(left, INT_MAX));
	}

	enum class io_result
	{
		done,
		timed_out,
		closed,
		failed
	};

	io_result send_all(const int connection, const std::string_view bytes, const steady_clock::time_point deadline)
	{
		size_t sent = 0;
		while (sent < bytes.size())
		{
			const auto count = ::send(connection, bytes.data() + sent, bytes.size() - sent,
			                          platform::sys::send_flags() | MSG_DONTWAIT);
			if (count > 0)
			{
				sent += static_cast<size_t>(count);
				continue;
			}
			// Sending what remains sends some of it or fails, and only a failure sets errno.
			if (count == 0) return io_result::failed;
			if (errno == EINTR) continue;
			if (errno != EAGAIN && errno != EWOULDBLOCK)
				return errno == EPIPE || errno == ECONNRESET ? io_result::closed : io_result::failed;

			pollfd event{connection, POLLOUT, 0};
			const auto ready = ::poll(&event, 1, remaining_ms(deadline));
			if (ready == 0) return io_result::timed_out;
			if (ready < 0 && errno != EINTR) return io_result::failed;
		}
		return io_result::done;
	}

	// Reads exactly `size` bytes, stopping early at the deadline, at the end of the connection, or when `stop` - a
	// descriptor that becomes readable - does.
	io_result receive_all(const int connection, void* const data, const size_t size,
	                      const steady_clock::time_point deadline, const int stop = -1)
	{
		auto* const out = static_cast<uint8_t*>(data);
		size_t received = 0;
		while (received < size)
		{
			const auto count = ::recv(connection, out + received, size - received, MSG_DONTWAIT);
			if (count > 0)
			{
				received += static_cast<size_t>(count);
				continue;
			}
			if (count == 0) return io_result::closed;
			if (errno == EINTR) continue;
			if (errno != EAGAIN && errno != EWOULDBLOCK)
				return errno == ECONNRESET ? io_result::closed : io_result::failed;

			pollfd events[] = {{connection, POLLIN, 0}, {stop, POLLIN, 0}};
			const auto ready = ::poll(events, 2, remaining_ms(deadline));
			if (ready == 0) return io_result::timed_out;
			if (ready < 0 && errno != EINTR) return io_result::failed;
			if (ready > 0 && events[1].revents != 0) return io_result::closed;
		}
		return io_result::done;
	}

	// What a receiver shares with the tasks it queues for the UI thread, which can outlive it: its handler, until the
	// receiver goes.
	struct request_state
	{
		std::mutex mutex;
		std::function<bool(std::vector<core::file_path>)> handler;
	};

	// One request waiting for the UI thread. It owns the connection, so the task the UI thread runs can ask whether
	// the sender is still there, and the listener can answer on it: whichever finishes last closes it.
	struct pending_request
	{
		pending_request(const int connection, platform::sys::wake_event done) :
			connection(connection), done(std::move(done))
		{
		}
		pending_request(const pending_request&) = delete;
		pending_request& operator=(const pending_request&) = delete;

		~pending_request() { ::close(connection); }

		const int connection;
		const platform::sys::wake_event done;
		std::mutex mutex;
		bool started = false;
		bool abandoned = false;
		bool accepted = false;
	};

	enum class frame_result
	{
		valid,
		invalid,
		dropped
	};

	// Runs on the UI thread, which owns what the handler does. A sender that has stopped waiting reported a failure
	// and opens a window of its own, so a request it gave up on is not accepted as well.
	void run_handler(request_state& state, pending_request& pending, std::vector<core::file_path> files)
	{
		{
			std::lock_guard lock(pending.mutex);
			if (pending.abandoned) return;
			if (peer_closed(pending.connection))
			{
				pending.abandoned = true;
				pending.done.raise();
				return;
			}
			pending.started = true;
		}

		std::function<bool(std::vector<core::file_path>)> handler;
		{
			std::lock_guard lock(state.mutex);
			handler = state.handler;
		}

		auto accepted = false;
		if (handler)
		{
			try
			{
				accepted = handler(std::move(files));
			}
			catch (const std::exception& error)
			{
				core::log("instance", std::format("The instance request handler threw: {}", error.what()));
			}
			catch (...)
			{
				core::log("instance", "The instance request handler threw");
			}
		}

		{
			std::lock_guard lock(pending.mutex);
			pending.accepted = accepted;
		}
		pending.done.raise();
	}

	frame_result read_request(const int connection, const int stop, std::vector<core::file_path>& files)
	{
		const auto deadline = steady_clock::now() + request_read_timeout;
		std::array<uint8_t, header_bytes> header{};
		if (receive_all(connection, header.data(), header.size(), deadline, stop) != io_result::done)
			return frame_result::dropped;
		if (std::memcmp(header.data(), request_tag.data(), request_tag.size()) != 0)
		{
			core::log("instance", "Instance request in an unknown protocol");
			return frame_result::dropped;
		}

		const auto size = get_u32(header.data() + request_tag.size());
		if (size > max_request_bytes)
		{
			core::log("instance", "Instance request is too large");
			return frame_result::invalid;
		}
		std::vector<uint8_t> payload(size);
		if (receive_all(connection, payload.data(), payload.size(), deadline, stop) != io_result::done)
			return frame_result::dropped;

		for (size_t offset = 0; offset < payload.size();)
		{
			if (payload.size() - offset < length_bytes || files.size() == max_request_files)
			{
				core::log("instance", "Invalid instance request file list");
				return frame_result::invalid;
			}
			const auto length = get_u32(payload.data() + offset);
			offset += length_bytes;
			if (length == 0 || length > max_path_bytes || length > payload.size() - offset)
			{
				core::log("instance", "Invalid instance request file list");
				return frame_result::invalid;
			}
			const std::string_view text(reinterpret_cast<const char*>(payload.data() + offset), length);
			offset += length;
			if (!valid_instance_path(text))
			{
				core::log("instance", "Instance request contains a path that is not absolute");
				return frame_result::invalid;
			}
			files.emplace_back(text);
		}
		return frame_result::valid;
	}

	void reply(const int connection, const bool accepted)
	{
		const uint8_t answer = accepted ? 1 : 0;
		::send(connection, &answer, 1, platform::sys::send_flags() | MSG_DONTWAIT);
	}

	class request_receiver final
	{
		// The claim is first, so it is the last to go: the name is free only once the socket has gone.
		platform::instance_lock_ptr _claim;
		std::string _path;
		int _listener;
		platform::sys::wake_event _stop;
		std::shared_ptr<request_state> _state;
		std::thread _thread;

		void listen()
		{
			core::set_thread_description("instance requests");
			platform::detail::use_crash_stack();
			pollfd events[] = {{_listener, POLLIN, 0}, {_stop.descriptor(), POLLIN, 0}};
			for (;;)
			{
				if (::poll(events, 2, -1) < 0)
				{
					if (errno == EINTR) continue;
					core::log("instance",
					          std::format("Waiting for instance requests failed: {}", std::strerror(errno)));
					return;
				}
				if (events[1].revents != 0) return;
				if ((events[0].revents & POLLIN) == 0) continue;

				const auto connection = platform::sys::accept_connection(_listener);
				if (connection >= 0)
				{
					serve(connection);
				}
				else if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)
				{
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
				else if (errno != EINTR && errno != EAGAIN && errno != ECONNABORTED)
				{
					core::log("instance",
					          std::format("Accepting an instance request failed: {}", std::strerror(errno)));
					return;
				}
			}
		}

		void serve(const int connection)
		{
			if (!peer_is_current_user(connection))
			{
				core::log("instance", "Instance request from another user");
				::close(connection);
				return;
			}

			std::vector<core::file_path> files;
			const auto frame = read_request(connection, _stop.descriptor(), files);
			if (frame != frame_result::valid)
			{
				if (frame == frame_result::invalid) reply(connection, false);
				::close(connection);
				return;
			}

			platform::sys::wake_event done;
			if (!done.valid())
			{
				::close(connection);
				return;
			}
			const auto pending = std::make_shared<pending_request>(connection, std::move(done));
			platform::run_ui([state = _state, pending, files = std::move(files)]() mutable
			{ run_handler(*state, *pending, std::move(files)); });
			await(*pending);
		}

		// False once the UI thread has started the handler, which cannot be taken back.
		static bool abandon(pending_request& pending)
		{
			std::lock_guard lock(pending.mutex);
			if (pending.started) return false;
			pending.abandoned = true;
			return true;
		}

		// Waits for the UI thread to answer, the sender to leave or the receiver to go.
		void await(pending_request& pending) const
		{
			pollfd events[] = {{pending.done.descriptor(), POLLIN, 0},
			                   {_stop.descriptor(), POLLIN, 0},
			                   {pending.connection, POLLIN, 0}};
			for (;;)
			{
				if (::poll(events, 3, -1) < 0)
				{
					if (errno == EINTR) continue;
					abandon(pending);
					return;
				}
				if (events[0].revents != 0) break;
				if (events[1].revents != 0)
				{
					abandon(pending);
					return;
				}
				if (events[2].revents != 0)
				{
					if (peer_closed(pending.connection) && abandon(pending)) return;
					events[2].fd = -1;
				}
			}

			auto accepted = false;
			auto abandoned = false;
			{
				std::lock_guard lock(pending.mutex);
				accepted = pending.accepted;
				abandoned = pending.abandoned;
			}
			if (!abandoned) reply(pending.connection, accepted);
		}

	public:
		request_receiver(platform::instance_lock_ptr claim, std::string path, const int listener,
		                 platform::sys::wake_event stop, std::shared_ptr<request_state> state) :
			_claim(std::move(claim)), _path(std::move(path)), _listener(listener), _stop(std::move(stop)),
			_state(std::move(state))
		{
		}

		request_receiver(const request_receiver&) = delete;
		request_receiver& operator=(const request_receiver&) = delete;

		~request_receiver()
		{
			// A request queued for the UI thread that runs after this finds no handler.
			std::function<bool(std::vector<core::file_path>)> released;
			{
				std::lock_guard lock(_state->mutex);
				released = std::move(_state->handler);
				_state->handler = nullptr;
			}
			_stop.raise();
			if (_thread.joinable()) _thread.join();
			::unlink(_path.c_str());
			::close(_listener);
		}

		void start()
		{
			_thread = std::thread([this] { listen(); });
		}
	};

	// Connects without blocking, so a receiver whose backlog is full is waited for within the timeout.
	int connect_socket(const std::string& path, int& error)
	{
		const auto address = socket_address(path);
		if (!address)
		{
			error = ENAMETOOLONG;
			return -1;
		}
		const auto connection = platform::sys::unix_socket(SOCK_STREAM, true);
		if (connection < 0)
		{
			error = errno;
			return -1;
		}
		if (::connect(connection, reinterpret_cast<const sockaddr*>(&*address), sizeof(*address)) != 0)
		{
			error = errno;
			::close(connection);
			return -1;
		}
		return connection;
	}

	std::optional<std::string> build_request(const std::span<const core::file_path> files, std::string& error)
	{
		std::string payload;
		for (const auto& file : files)
		{
			const auto text = file.str();
			if (!valid_instance_path(text))
			{
				error = "Instance requests require absolute file paths";
				return std::nullopt;
			}
			if (payload.size() + length_bytes + text.size() > max_request_bytes)
			{
				error = "Instance request is too large";
				return std::nullopt;
			}
			put_u32(payload, text.size());
			payload += text;
		}

		std::string frame(request_tag.begin(), request_tag.end());
		put_u32(frame, payload.size());
		frame += payload;
		return frame;
	}

	std::string signal_file_prefix(const std::string_view name)
	{
		return std::format("libdesktop-signal-{:016x}-", platform::posix_detail::name_hash(name));
	}

	// One per signal name in the process: a datagram socket of its own, so every process that registered a name hears
	// it, as a broadcast reaches every window that asked for it.
	class signal_listener
	{
		std::string _path;
		int _socket;
		platform::sys::wake_event _stop;
		std::mutex _mutex;
		std::function<void()> _callback;
		std::thread _thread;

		void listen()
		{
			core::set_thread_description("instance signals");
			platform::detail::use_crash_stack();
			pollfd events[] = {{_socket, POLLIN, 0}, {_stop.descriptor(), POLLIN, 0}};
			for (;;)
			{
				if (::poll(events, 2, -1) < 0)
				{
					if (errno == EINTR) continue;
					return;
				}
				if (events[1].revents != 0) return;
				if ((events[0].revents & POLLIN) == 0) continue;

				std::array<char, 64> datagram{};
				for (;;)
				{
					const auto count = ::recv(_socket, datagram.data(), datagram.size(), MSG_DONTWAIT);
					if (count < 0 && errno == EINTR) continue;
					if (count < 0) break;
					if (static_cast<size_t>(count) == signal_tag.size() &&
					    std::memcmp(datagram.data(), signal_tag.data(), signal_tag.size()) == 0)
						fire();
				}
			}
		}

		// Through run_ui, as on Windows, so the application's UI thread owns the callback.
		void fire()
		{
			std::function<void()> callback;
			{
				std::lock_guard lock(_mutex);
				callback = _callback;
			}
			if (callback) platform::run_ui(std::move(callback));
		}

	public:
		signal_listener(std::string path, const int socket, platform::sys::wake_event stop,
		                std::function<void()> callback) :
			_path(std::move(path)), _socket(socket), _stop(std::move(stop)), _callback(std::move(callback))
		{
		}

		signal_listener(const signal_listener&) = delete;
		signal_listener& operator=(const signal_listener&) = delete;

		~signal_listener()
		{
			_stop.raise();
			if (_thread.joinable()) _thread.join();
			::unlink(_path.c_str());
			::close(_socket);
		}

		void start()
		{
			_thread = std::thread([this] { listen(); });
		}

		void replace(std::function<void()> callback)
		{
			std::lock_guard lock(_mutex);
			_callback = std::move(callback);
		}
	};

	std::unique_ptr<signal_listener> create_signal_listener(const std::string_view name, std::function<void()> callback)
	{
		const auto path = socket_path_for(std::format("{}{}.sock", signal_file_prefix(name), ::getpid()));
		const auto address = socket_address(path);
		if (!address)
		{
			core::log("instance", "No folder for an instance signal socket");
			return nullptr;
		}

		// A file at this path is what a process of the same id left when it died without cleaning up.
		if (socket_of_ours(path)) ::unlink(path.c_str());
		const auto datagram = platform::sys::unix_socket(SOCK_DGRAM, true);
		if (datagram < 0) return nullptr;
		platform::sys::wake_event stop;
		if (!stop.valid() || ::bind(datagram, reinterpret_cast<const sockaddr*>(&*address), sizeof(*address)) != 0)
		{
			core::log("instance", std::format("Cannot bind the instance signal socket: {}", std::strerror(errno)));
			::close(datagram);
			return nullptr;
		}
		::chmod(path.c_str(), 0600);

		auto listener = std::make_unique<signal_listener>(path, datagram, std::move(stop), std::move(callback));
		try
		{
			listener->start();
		}
		catch (const std::system_error& error)
		{
			core::log("instance", std::format("Cannot start the instance signal thread: {}", error.what()));
			return nullptr;
		}
		return listener;
	}

	struct signal_registry
	{
		std::mutex mutex;
		std::map<std::string, std::unique_ptr<signal_listener>, std::less<>> listeners;
	};

	// Destroyed at exit, which stops the threads and removes the sockets.
	signal_registry& signal_listeners()
	{
		static signal_registry registry;
		return registry;
	}
}

bool platform::posix_detail::owned_folder(const std::string& path, const bool follow_link, const bool require_private)
{
	struct stat info{};
	const auto status = follow_link ? ::stat(path.c_str(), &info) : ::lstat(path.c_str(), &info);
	return status == 0 && S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() &&
	       (!require_private || (info.st_mode & 077) == 0);
}

std::string platform::posix_detail::runtime_folder()
{
	if (auto folder = sys::session_folder()) return std::move(*folder);
	return temporary_folder(true);
}

std::string platform::posix_detail::instance_socket_path(const std::string_view name)
{
	return socket_path_for(std::format("libdesktop-request-{:016x}.sock", name_hash(name)));
}

bool platform::register_instance_signal(const std::string_view name, std::function<void()> callback)
{
	if (!valid_name(name) || !callback) return false;

	auto& registry = signal_listeners();
	std::lock_guard lock(registry.mutex);
	if (const auto found = registry.listeners.find(name); found != registry.listeners.end())
	{
		found->second->replace(std::move(callback));
		return true;
	}

	auto listener = create_signal_listener(name, std::move(callback));
	if (!listener) return false;
	registry.listeners.emplace(std::string(name), std::move(listener));
	return true;
}

bool platform::signal_existing_instance(const std::string_view name)
{
	if (!valid_name(name)) return false;

	const auto datagram = sys::unix_socket(SOCK_DGRAM, false);
	if (datagram < 0) return false;
	const core::scope_exit close_datagram([datagram] { ::close(datagram); });

	// Only a process that registered the name has a socket for it, so the signal reaches those and nobody else; one
	// that died has left a file nothing answers, which goes. A listener is in the runtime folder or, where its path
	// would not fit there, in /tmp.
	const auto prefix = signal_file_prefix(name);
	std::vector<std::string> folders{posix_detail::runtime_folder()};
	if (const auto temporary = temporary_folder(false); temporary != folders.front()) folders.push_back(temporary);

	size_t delivered = 0;
	for (const auto& folder : folders)
	{
		if (folder.empty()) continue;
		auto* const directory = ::opendir(folder.c_str());
		if (!directory) continue;
		const core::scope_exit close_directory([directory] { ::closedir(directory); });
		while (const auto* const entry = ::readdir(directory))
		{
			const std::string_view file(entry->d_name);
			if (!file.starts_with(prefix) || !file.ends_with(".sock")) continue;

			const auto path = std::format("{}/{}", folder, file);
			const auto address = socket_address(path);
			if (!address) continue;
			const auto sent = ::sendto(datagram, signal_tag.data(), signal_tag.size(), sys::send_flags(),
			                           reinterpret_cast<const sockaddr*>(&*address), sizeof(*address));
			if (sent == static_cast<ssize_t>(signal_tag.size())) ++delivered;
			else if (sent < 0 && errno == ECONNREFUSED && socket_of_ours(path)) ::unlink(path.c_str());
		}
	}
	return delivered > 0;
}

struct platform::instance_receiver::impl
{
	request_receiver inner;

	impl(platform::instance_lock_ptr claim, std::string path, const int listener, platform::sys::wake_event stop,
	     std::shared_ptr<request_state> state) :
		inner(std::move(claim), std::move(path), listener, std::move(stop), std::move(state))
	{
	}
};

platform::instance_receiver::instance_receiver(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::instance_receiver::~instance_receiver() = default;

bool platform::can_receive_instance_requests()
{
	return true;
}

platform::instance_receiver_result platform::receive_instance_requests(
	const std::string_view name, std::function<bool(std::vector<core::file_path>)> handler)
{
	if (!valid_name(name) || !handler || !is_ui_thread())
		return {nullptr, false, "Invalid instance receiver name, handler or thread"};

	const auto path = posix_detail::instance_socket_path(name);
	if (path.empty()) return {nullptr, false, "No folder for the instance socket"};
	const auto address = socket_address(path);

	// The claim serialises receivers of one name, and a kernel that ends a process releases it, so what is left at
	// the path below is either a dead receiver's or, where the claim is not shared, a live one's.
	auto claim = try_lock_named_instance(claim_name(name));
	if (!claim.lock) return {nullptr, claim.already_running, std::move(claim.error)};

	struct stat existing{};
	if (::lstat(path.c_str(), &existing) == 0)
	{
		// Never remove what is not a socket this user made.
		if (!S_ISSOCK(existing.st_mode) || existing.st_uid != ::geteuid())
			return {nullptr, false, std::format("{} is not an instance socket", path)};

		auto error = 0;
		const auto probe = connect_socket(path, error);
		if (probe >= 0 || error == EAGAIN)
		{
			if (probe >= 0) ::close(probe);
			return {nullptr, true, {}};
		}
		if (error != ECONNREFUSED && error != ENOENT)
			return {nullptr, false, std::format("Cannot probe {}: {}", path, std::strerror(error))};
		::unlink(path.c_str());
	}
	else if (errno != ENOENT)
	{
		return {nullptr, false, std::format("Cannot examine {}: {}", path, std::strerror(errno))};
	}

	const auto listener = sys::unix_socket(SOCK_STREAM, true);
	if (listener < 0)
		return {nullptr, false, std::format("Cannot create the instance socket: {}", std::strerror(errno))};
	sys::wake_event stop;
	if (!stop.valid())
	{
		const auto error = errno;
		::close(listener);
		return {nullptr, false, std::format("Cannot create the instance socket: {}", std::strerror(error))};
	}

	// The folder is private, and the socket is as well, whatever the umask.
	if (::bind(listener, reinterpret_cast<const sockaddr*>(&*address), sizeof(*address)) != 0 ||
	    ::chmod(path.c_str(), 0600) != 0 || ::listen(listener, 16) != 0)
	{
		const auto error = errno;
		::close(listener);
		::unlink(path.c_str());
		return {nullptr, false, std::format("Cannot listen on {}: {}", path, std::strerror(error))};
	}

	auto state = std::make_shared<request_state>();
	state->handler = std::move(handler);
	auto receiver = std::make_unique<instance_receiver::impl>(std::move(claim.lock), path, listener, std::move(stop),
	                                                          std::move(state));
	try
	{
		receiver->inner.start();
	}
	catch (const std::system_error& error)
	{
		return {nullptr, false, std::format("Cannot start the instance receiver: {}", error.what())};
	}
	return {instance_receiver_ptr(new instance_receiver(std::move(receiver))), false, {}};
}

platform::instance_request_result platform::send_instance_request(const std::string_view name,
                                                                  const std::span<const core::file_path> files,
                                                                  const std::chrono::milliseconds timeout)
{
	if (!valid_name(name) || files.size() > max_request_files)
		return {instance_request_status::failed, "Invalid instance request name or file count"};

	std::string error;
	const auto request = build_request(files, error);
	if (!request) return {instance_request_status::failed, std::move(error)};

	const auto path = posix_detail::instance_socket_path(name);
	if (path.empty()) return {instance_request_status::failed, "No folder for the instance socket"};

	const auto deadline = steady_clock::now() + std::chrono::milliseconds(detail::backend_ms(timeout));
	auto connection = -1;
	for (;;)
	{
		auto reason = 0;
		connection = connect_socket(path, reason);
		if (connection >= 0) break;
		if (reason != ENOENT && reason != ECONNREFUSED && reason != EAGAIN)
			return {instance_request_status::failed,
			        std::format("Cannot connect to {}: {}", path, std::strerror(reason))};

		// A receiver that is starting has its claim before it has its socket. With no claim held there is none to
		// wait for.
		if (reason != EAGAIN && try_lock_named_instance(claim_name(name)).lock)
			return {instance_request_status::not_running, "No instance receiver is running"};
		if (steady_clock::now() >= deadline)
			return reason == EAGAIN ? instance_request_result{instance_request_status::timed_out,
			                                                  "The running instance is busy with other requests"}
			                        : instance_request_result{instance_request_status::not_running,
			                                                  "No instance receiver became available"};
		std::this_thread::sleep_for(std::min<steady_clock::duration>(retry_interval, deadline - steady_clock::now()));
	}
	const core::scope_exit close_connection([connection] { ::close(connection); });

	if (!peer_is_current_user(connection))
		return {instance_request_status::failed, "The instance socket belongs to another user"};

	auto timed_out = instance_request_result{instance_request_status::timed_out,
	                                         "The running instance did not answer in time"};
	switch (send_all(connection, *request, deadline))
	{
	case io_result::done: break;
	case io_result::timed_out: return timed_out;
	case io_result::closed: return {instance_request_status::failed, "The running instance closed the connection"};
	case io_result::failed:
		return {instance_request_status::failed, std::format("Cannot send to {}: {}", path, std::strerror(errno))};
	}

	uint8_t answer = 0;
	switch (receive_all(connection, &answer, 1, deadline))
	{
	case io_result::done: break;
	case io_result::timed_out: return timed_out;
	case io_result::closed:
		return {instance_request_status::failed, "The running instance closed the connection without an answer"};
	case io_result::failed:
		return {instance_request_status::failed, std::format("Cannot read from {}: {}", path, std::strerror(errno))};
	}
	return {answer != 0 ? instance_request_status::accepted : instance_request_status::declined, {}};
}
