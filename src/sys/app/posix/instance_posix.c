// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a single instance on POSIX (instance.h). The lock is an flock on a file in the session's private folder, and the
// requests travel over a Unix socket beside it, which the first instance serves on a loop of its own, one connection at a
// time, answering each with a byte. Both are named by a hash of the instance's name, so the names are short whatever the name
// is and the folder keeps them to the user. The request's bytes are instance.c's protocol.

#include "app_posix.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/loop.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

enum
{
	SYS_INSTANCE_POSIX_POLL_MS = 100,
	SYS_INSTANCE_POSIX_TRANSFER_MS = 2000,
	SYS_INSTANCE_POSIX_RETRY_MS = 10,
	SYS_INSTANCE_POSIX_BACKLOG = 16,
	// How long a receiver waits for an instance that holds the lock but no longer listens to let go of it.
	SYS_INSTANCE_POSIX_HANDOVER_MS = 1000,
	SYS_INSTANCE_POSIX_HANDOVER_STEP_MS = 20
};

static const uint64_t SYS_INSTANCE_POSIX_NS_PER_MS = UINT64_C(1000000);

// Linux sends without SIGPIPE through MSG_NOSIGNAL; macOS sets SO_NOSIGPIPE on each socket instead.
#if defined(__linux__)
static const int SYS_INSTANCE_POSIX_SEND_FLAGS = MSG_NOSIGNAL;
#else
static const int SYS_INSTANCE_POSIX_SEND_FLAGS = 0;
#endif

// A connection's transfer: its descriptor, and the monotonic instant by which its part must be done (UINT64_MAX for none).
typedef struct instance_wire
{
	int fd;
	uint64_t deadline;
} instance_wire;

// FNV-1a over the name: the lock and the socket are named by it, so a name of any length makes a short file name.
static uint64_t name_hash(dd_string name)
{
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	for (size_t i = 0; i < name.len; ++i)
	{
		hash ^= name.p[i];
		hash *= UINT64_C(0x100000001b3);
	}
	return hash;
}

static uint64_t deadline_in(uint32_t ms)
{
	return sys_monotonic_ns() + (uint64_t)ms * SYS_INSTANCE_POSIX_NS_PER_MS;
}

// The milliseconds left to a deadline, rounded up, for poll: -1 for none, and 0 once it has passed.
static int remaining_ms(uint64_t deadline)
{
	if (deadline == UINT64_MAX)
	{
		return -1;
	}
	const uint64_t now = sys_monotonic_ns();
	if (now >= deadline)
	{
		return 0;
	}
	const uint64_t left = (deadline - now + SYS_INSTANCE_POSIX_NS_PER_MS - 1) / SYS_INSTANCE_POSIX_NS_PER_MS;
	return left > INT_MAX ? INT_MAX : (int)left;
}

// Waits until fd is ready for events: 1 when it is, 0 when the deadline passes first, -1 when the wait fails.
static int wait_for(int fd, short events, uint64_t deadline)
{
	for (;;)
	{
		struct pollfd watch;
		watch.fd = fd;
		watch.events = events;
		watch.revents = 0;
		const int ready = poll(&watch, 1, remaining_ms(deadline));
		if (ready > 0)
		{
			return 1;
		}
		if (ready == 0)
		{
			// poll gives up after at most INT_MAX milliseconds, so a deadline still ahead asks again.
			if (sys_monotonic_ns() >= deadline)
			{
				return 0;
			}
			continue;
		}
		if (errno != EINTR)
		{
			return -1;
		}
	}
}

static size_t socket_capacity(void)
{
	struct sockaddr_un address;
	return sizeof address.sun_path - 1;
}

static bool socket_address(dd_string path, struct sockaddr_un* address)
{
	if (path.len > socket_capacity())
	{
		return false;
	}
	memset(address, 0, sizeof *address);
	address->sun_family = AF_UNIX;
	memcpy(address->sun_path, path.p, path.len);
	return true;
}

// Makes a socket close on exec, non-blocking, and without SIGPIPE where the system sets that per socket.
static bool prepare_socket(int fd)
{
	const int flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0)
	{
		return false;
	}
	if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0)
	{
		return false;
	}
#if defined(SO_NOSIGPIPE)
	const int one = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) != 0)
	{
		return false;
	}
#endif
	return true;
}

// A new stream socket, prepared, or -1 with errno set.
static int open_socket(void)
{
	const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
	{
		return -1;
	}
	if (!prepare_socket(fd))
	{
		const int code = errno;
		(void)close(fd);
		errno = code;
		return -1;
	}
	return fd;
}

// Writes the folder the lock and the socket live in, into storage: the session's private folder where the system has one,
// else the temporary folder's libdesktop-<account>, made private on first use. The account is named by its number, which a
// path can take whatever the account's name holds.
static dd_status instance_folder(dd_slice_u8 storage, dd_string* folder, dd_error* error)
{
	if (app_posix_session_folder(storage, folder))
	{
		return DD_OK;
	}

	uint8_t temp_text[SYS_APP_POSIX_PATH_MAX];
	dd_string temp = {NULL, 0};
	const dd_status status = sys_folder_path(SYS_FOLDER_TEMP, (dd_slice_u8){temp_text, sizeof temp_text}, &temp, error);
	if (status != DD_OK)
	{
		return status;
	}

	// The temporary folder may end in a separator, as macOS's does.
	size_t temp_len = temp.len;
	while (temp_len > 1 && temp.p[temp_len - 1] == '/')
	{
		--temp_len;
	}

	ld_string_buf path = ld_string_buf_make(storage);
	ld_string_buf_add(&path, ld_string_make(temp.p, temp_len));
	ld_string_buf_add(&path, dd_string_cstr("/libdesktop-"));
	ld_string_buf_add_u64(&path, (uint64_t)geteuid());
	if (path.truncated)
	{
		return DD_TOO_SMALL;
	}

	const char* text = (const char*)path.p;
	if (mkdir(text, 0700) != 0 && errno != EEXIST)
	{
		return app_posix_fail(errno, error);
	}
	if (!app_posix_owned_private(text))
	{
		(void)dd_fail(error, DD_ACCESS_DENIED, dd_string_cstr("the instance folder is not private to this user"));
		return DD_ACCESS_DENIED;
	}
	*folder = ld_string_buf_text(&path);
	return DD_OK;
}

// Writes the file named for the instance into storage: libdesktop-<the name's hash><extension>, in folder.
static dd_status instance_file(dd_string folder, dd_string name, const char* extension, dd_slice_u8 storage,
                               dd_string* path)
{
	uint8_t hex[16];
	const uint64_t hash = name_hash(name);
	for (size_t i = 0; i < sizeof hex; ++i)
	{
		hex[sizeof hex - 1 - i] = (uint8_t)"0123456789abcdef"[(hash >> (4 * i)) & 15];
	}

	ld_string_buf out = ld_string_buf_make(storage);
	ld_string_buf_add(&out, folder);
	ld_string_buf_add(&out, dd_string_cstr("/libdesktop-"));
	ld_string_buf_add(&out, ld_string_make(hex, sizeof hex));
	ld_string_buf_add(&out, dd_string_cstr(extension));
	if (out.truncated)
	{
		return DD_TOO_SMALL;
	}
	*path = ld_string_buf_text(&out);
	return DD_OK;
}

// Writes the socket file of the instance into storage. DD_INVALID_ARGUMENT when the path is too long for a socket's address,
// which a long folder can make it, since a socket's address holds a little over a hundred bytes.
static dd_status instance_socket(dd_string name, dd_slice_u8 storage, dd_string* path, dd_error* error)
{
	uint8_t folder_text[SYS_APP_POSIX_PATH_MAX];
	dd_string folder = {NULL, 0};
	dd_status status = instance_folder((dd_slice_u8){folder_text, sizeof folder_text}, &folder, error);
	if (status != DD_OK)
	{
		return status;
	}
	status = instance_file(folder, name, ".sock", storage, path);
	if (status != DD_OK)
	{
		return status;
	}
	if (path->len > socket_capacity())
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the instance socket's path is too long"));
		return DD_INVALID_ARGUMENT;
	}
	return DD_OK;
}

// Removes the socket file at path when it is a socket this user made. Nothing else is removed.
static void remove_socket(dd_string path)
{
	struct stat info;
	const char* text = (const char*)path.p;
	if (lstat(text, &info) == 0 && S_ISSOCK(info.st_mode) && info.st_uid == geteuid())
	{
		(void)unlink(text);
	}
}

dd_status sys_instance_lock_acquire(dd_string name, sys_instance_lock* lock, bool* already_running, dd_error* error)
{
	*lock = (sys_instance_lock){0, 0};
	*already_running = false;
	if (!sys_instance_name_valid(name))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the instance name is not valid"));
		return DD_INVALID_ARGUMENT;
	}

	uint8_t folder_text[SYS_APP_POSIX_PATH_MAX];
	uint8_t path_text[SYS_APP_POSIX_PATH_MAX];
	dd_string folder = {NULL, 0};
	dd_string path = {NULL, 0};
	dd_status status = instance_folder((dd_slice_u8){folder_text, sizeof folder_text}, &folder, error);
	if (status == DD_OK)
	{
		status = instance_file(folder, name, ".lock", (dd_slice_u8){path_text, sizeof path_text}, &path);
	}
	if (status != DD_OK)
	{
		return status;
	}

	const int fd = open((const char*)path.p, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
	{
		return app_posix_fail(errno, error);
	}
	if (flock(fd, LOCK_EX | LOCK_NB) != 0)
	{
		const int code = errno;
		(void)close(fd);
		if (code == EWOULDBLOCK || code == EAGAIN)
		{
			*already_running = true;
			return DD_OK;
		}
		return app_posix_fail(code, error);
	}
	lock->native = (uintptr_t)fd + 1;
	return DD_OK;
}

void sys_instance_unlock(sys_instance_lock* lock)
{
	if (lock->second != 0)
	{
		(void)close((int)lock->second - 1);
	}
	if (lock->native != 0)
	{
		(void)close((int)lock->native - 1); // closing the descriptor releases the flock
	}
	*lock = (sys_instance_lock){0, 0};
}

// ---- Receiving -------------------------------------------------------------------------------------------------------

// Fills bytes from the connection, exactly, by the deadline: the transport a request is read by.
static bool read_exact(void* ctx, dd_slice_u8 bytes)
{
	instance_wire* wire = (instance_wire*)ctx;
	size_t done = 0;
	while (done < bytes.len)
	{
		ssize_t got;
		if (wait_for(wire->fd, POLLIN, wire->deadline) != 1)
		{
			return false;
		}
		got = read(wire->fd, bytes.p + done, bytes.len - done);
		if (got < 0 && (errno == EINTR || errno == EAGAIN))
		{
			continue;
		}
		if (got <= 0)
		{
			return false;
		}
		done += (size_t)got;
	}
	return true;
}

// Sends all of bytes by the deadline: 1 when they are sent, 0 when the deadline passes first, -1 when the send fails.
static int send_all(instance_wire* wire, const uint8_t* bytes, size_t n)
{
	while (n != 0)
	{
		const int ready = wait_for(wire->fd, POLLOUT, wire->deadline);
		if (ready != 1)
		{
			return ready;
		}
		const ssize_t sent = send(wire->fd, bytes, n, SYS_INSTANCE_POSIX_SEND_FLAGS);
		if (sent < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
		{
			continue;
		}
		if (sent <= 0)
		{
			return -1;
		}
		bytes += sent;
		n -= (size_t)sent;
	}
	return 1;
}

// Serves one connection: its request is read, handed to the handler, and answered with a byte.
static void serve_connection(sys_instance_receiver* r, int connection)
{
	instance_wire wire = {connection, deadline_in(SYS_INSTANCE_POSIX_TRANSFER_MS)};
	dd_arena arena;
	dd_view_string args = {NULL, 0};
	dd_arena_init_growable(&arena, r->alloc, 16 * 1024);
	const dd_status status = sys_instance_read_request(read_exact, &wire, &arena, &args);
	const bool accepted = status == DD_OK && r->handler(r->ctx, args);
	const uint8_t reply = sys_instance_reply_byte(accepted);
	wire.deadline = deadline_in(SYS_INSTANCE_POSIX_TRANSFER_MS);
	(void)send_all(&wire, &reply, 1);
	dd_arena_free(&arena);
}

#if UINTPTR_MAX == UINT64_MAX
static uintptr_t pack_wake_pipe(int read_fd, int write_fd)
{
	return (uintptr_t)(uint32_t)(read_fd + 1) | ((uintptr_t)(uint32_t)(write_fd + 1) << 32);
}

static int wake_pipe_read(uintptr_t packed)
{
	return packed != 0 ? (int)(uint32_t)(packed & UINT32_MAX) - 1 : -1;
}

static int wake_pipe_write(uintptr_t packed)
{
	return packed != 0 ? (int)(uint32_t)(packed >> 32) - 1 : -1;
}

static bool set_nonblock(int fd)
{
	const int flags = fcntl(fd, F_GETFL);
	return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

static void close_wake_pipe(sys_instance_receiver* receiver, const bool writer_open)
{
#if UINTPTR_MAX == UINT64_MAX
	const int read_fd = wake_pipe_read(receiver->listener);
	const int write_fd = wake_pipe_write(receiver->listener);
	if (read_fd >= 0)
	{
		(void)close(read_fd);
	}
	if (writer_open && write_fd >= 0)
	{
		(void)close(write_fd);
	}
#else
	(void)writer_open;
#endif
	receiver->listener = 0;
}

// The receiver blocks on the listener and wakes when closing the stop pipe's writer produces POLLHUP.
static void receive_main(sys_loop* loop, void* ctx)
{
	sys_instance_receiver* r = (sys_instance_receiver*)ctx;
	const int listener = (int)r->lock.second - 1;
#if UINTPTR_MAX == UINT64_MAX
	const int wake_read = wake_pipe_read(r->listener);
#else
	const int wake_read = -1;
#endif
	while (!sys_loop_stopping(loop))
	{
		struct pollfd watches[2];
		nfds_t count = 1;
		int timeout = SYS_INSTANCE_POSIX_POLL_MS;
		watches[0].fd = listener;
		watches[0].events = POLLIN;
		watches[0].revents = 0;
		if (wake_read >= 0)
		{
			watches[1].fd = wake_read;
			// Darwin registers a read watch only when requested, even when the wake is EOF.
			watches[1].events = POLLIN;
			watches[1].revents = 0;
			count = 2;
			timeout = -1;
		}
		const int ready = poll(watches, count, timeout);
		if (ready < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			sys_sleep_ms(SYS_INSTANCE_POSIX_RETRY_MS);
			continue;
		}
		if (ready == 0)
		{
			continue;
		}
		if (wake_read >= 0 && (watches[1].revents & (POLLIN | POLLHUP)) != 0)
		{
			break;
		}
		if ((watches[0].revents & POLLIN) == 0)
		{
			continue;
		}
		const int connection = accept(listener, NULL, NULL);
		if (connection < 0)
		{
			if (errno != EINTR && errno != ECONNABORTED)
			{
				// Out of descriptors, say: the connection still waits, so the next poll would return at once.
				sys_sleep_ms(SYS_INSTANCE_POSIX_RETRY_MS);
			}
			continue;
		}
		if (prepare_socket(connection))
		{
			serve_connection(r, connection);
		}
		(void)close(connection);
	}
}

dd_status sys_instance_receive(dd_string name, sys_instance_handler handler, void* ctx, const dd_allocator* alloc,
                               sys_instance_receiver* receiver, dd_error* error)
{
	if (receiver == NULL || handler == NULL || alloc == NULL || receiver->started)
	{
		return DD_INVALID_ARGUMENT;
	}
	bool already = false;
	sys_instance_lock lock = {0, 0};
	uint8_t socket_text[SYS_APP_POSIX_PATH_MAX];
	dd_string socket = {NULL, 0};
	dd_status status = instance_socket(name, (dd_slice_u8){socket_text, sizeof socket_text}, &socket, error);
	if (status == DD_OK)
	{
		status = sys_instance_lock_acquire(name, &lock, &already, error);
	}
	// An instance that holds the lock but has removed its socket is shutting down (or just starting): it is given a
	// moment to let go, so a launch in that window becomes the receiver rather than running alone.
	for (uint32_t waited = 0; status == DD_OK && already && waited < SYS_INSTANCE_POSIX_HANDOVER_MS;
	     waited += SYS_INSTANCE_POSIX_HANDOVER_STEP_MS)
	{
		struct stat info;
		if (lstat((const char*)socket.p, &info) == 0)
		{
			break;
		}
		sys_sleep_ms(SYS_INSTANCE_POSIX_HANDOVER_STEP_MS);
		status = sys_instance_lock_acquire(name, &lock, &already, error);
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (already)
	{
		return DD_EXISTS;
	}

	// The lock is held, so nothing else listens at the socket's path: a socket there is one a dead instance left.
	remove_socket(socket);

	struct sockaddr_un address;
	if (!socket_address(socket, &address))
	{
		sys_instance_unlock(&lock);
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the instance socket's path is too long"));
		return DD_INVALID_ARGUMENT;
	}
	const int listener = open_socket();
	if (listener < 0)
	{
		const int code = errno;
		sys_instance_unlock(&lock);
		return app_posix_fail(code, error);
	}
	if (bind(listener, (const struct sockaddr*)&address, sizeof address) != 0 ||
	    chmod((const char*)socket.p, 0600) != 0 || listen(listener, SYS_INSTANCE_POSIX_BACKLOG) != 0)
	{
		const int code = errno;
		(void)close(listener);
		remove_socket(socket);
		sys_instance_unlock(&lock);
		return app_posix_fail(code, error);
	}

	*receiver = (sys_instance_receiver){0};
	lock.second = (uintptr_t)listener + 1;
	receiver->lock = lock;
	receiver->handler = handler;
	receiver->ctx = ctx;
	receiver->alloc = alloc;
	receiver->name_len = name.len;
	memcpy(receiver->name, name.p, name.len);
#if UINTPTR_MAX == UINT64_MAX
	int wake_fds[2];
	if (app_posix_pipe(wake_fds) != 0)
	{
		const int code = errno;
		remove_socket(socket);
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		return app_posix_fail(code, error);
	}
	if (!set_nonblock(wake_fds[0]) || !set_nonblock(wake_fds[1]))
	{
		const int code = errno;
		(void)close(wake_fds[0]);
		(void)close(wake_fds[1]);
		remove_socket(socket);
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		return app_posix_fail(code, error);
	}
	receiver->listener = pack_wake_pipe(wake_fds[0], wake_fds[1]);
#endif
	status = sys_loop_start(&receiver->loop, receive_main, receiver, error);
	if (status != DD_OK)
	{
		close_wake_pipe(receiver, true);
		remove_socket(socket);
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		return status;
	}
	receiver->started = true;
	return DD_OK;
}

void sys_instance_receiver_stop(sys_instance_receiver* receiver)
{
	if (!receiver->started)
	{
		return;
	}

	// The socket goes first, while the lock is still held: a launch from here on finds the lock without a socket and waits
	// for the handover instead of connecting to a listener that is about to close.
	uint8_t socket_text[SYS_APP_POSIX_PATH_MAX];

	dd_string socket = {NULL, 0};

	const dd_string name = ld_string_make(receiver->name, receiver->name_len);

	if (instance_socket(name, (dd_slice_u8){socket_text, sizeof socket_text}, &socket, NULL) == DD_OK)

	{

		remove_socket(socket);
	}

	sys_loop_request_stop(&receiver->loop);
#if UINTPTR_MAX == UINT64_MAX
	const int wake_write = wake_pipe_write(receiver->listener);
	if (wake_write >= 0)
	{
		(void)close(wake_write);
	}
#endif
	sys_loop_stop(&receiver->loop);
	close_wake_pipe(receiver, false);
	if (receiver->lock.second != 0)
	{
		(void)close((int)receiver->lock.second - 1);
	}
	receiver->lock.second = 0;

	sys_instance_unlock(&receiver->lock);
	receiver->started = false;
}

// ---- Sending ---------------------------------------------------------------------------------------------------------

// Connects to the instance's listener, waiting while it is busy, until the deadline. True with the connection in fd;
// otherwise reply says why not.
static bool connect_to(const struct sockaddr_un* address, uint64_t deadline, int* fd, sys_instance_reply* reply,
                       dd_error* error)
{
	for (;;)
	{
		const int connection = open_socket();
		if (connection < 0)
		{
			const int code = errno;
			*reply = SYS_INSTANCE_FAILED;
			(void)app_posix_fail(code, error);
			return false;
		}
		if (connect(connection, (const struct sockaddr*)address, sizeof *address) == 0)
		{
			*fd = connection;
			return true;
		}

		const int code = errno;
		(void)close(connection);
		if (code == ENOENT || code == ECONNREFUSED)
		{
			// No socket, or one a dead instance left: no instance receives the name.
			*reply = SYS_INSTANCE_NOT_RUNNING;
			return false;
		}
		if (code != EAGAIN && code != EWOULDBLOCK && code != EINTR)
		{
			*reply = SYS_INSTANCE_FAILED;
			(void)app_posix_fail(code, error);
			return false;
		}
		if (deadline != UINT64_MAX && sys_monotonic_ns() >= deadline)
		{
			*reply = SYS_INSTANCE_TIMED_OUT;
			return false;
		}
		sys_sleep_ms(SYS_INSTANCE_POSIX_RETRY_MS);
	}
}

// Sends the request over a connected socket and takes the answer byte, all by the deadline.
static sys_instance_reply exchange(instance_wire* wire, dd_view_u8 request, dd_error* error)
{
	const int sent = send_all(wire, request.p, request.len);
	if (sent == 0)
	{
		return SYS_INSTANCE_TIMED_OUT;
	}
	if (sent < 0)
	{
		(void)dd_fail(error, DD_IO, dd_string_cstr("the instance did not take the request"));
		return SYS_INSTANCE_FAILED;
	}

	const int ready = wait_for(wire->fd, POLLIN, wire->deadline);
	if (ready == 0)
	{
		return SYS_INSTANCE_TIMED_OUT;
	}
	uint8_t answer = 0;
	ssize_t got = -1;
	if (ready == 1)
	{
		do
		{
			got = read(wire->fd, &answer, 1);
		} while (got < 0 && errno == EINTR);
	}
	if (got != 1)
	{
		(void)dd_fail(error, DD_IO, dd_string_cstr("the instance closed the connection without an answer"));
		return SYS_INSTANCE_FAILED;
	}
	return sys_instance_reply_of(answer);
}

sys_instance_reply sys_instance_send(dd_string name, dd_view_string args, uint32_t timeout_ms, dd_arena* scratch,
                                     dd_error* error)
{
	if (scratch == NULL)
	{
		(void)sys_no_scratch(error);
		return SYS_INSTANCE_FAILED;
	}
	if (!sys_instance_name_valid(name))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the instance name is not valid"));
		return SYS_INSTANCE_FAILED;
	}
	uint8_t socket_text[SYS_APP_POSIX_PATH_MAX];
	dd_string socket = {NULL, 0};
	if (instance_socket(name, (dd_slice_u8){socket_text, sizeof socket_text}, &socket, error) != DD_OK)
	{
		return SYS_INSTANCE_FAILED;
	}
	struct sockaddr_un address;
	if (!socket_address(socket, &address))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the instance socket's path is too long"));
		return SYS_INSTANCE_FAILED;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_u8 request = {NULL, 0};
	if (sys_instance_encode(args, scratch, &request) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the arguments cannot be passed"));
		return SYS_INSTANCE_FAILED;
	}

	const uint64_t deadline = timeout_ms == SYS_WAIT_INFINITE ? UINT64_MAX : deadline_in(timeout_ms);
	int fd = -1;
	sys_instance_reply reply = SYS_INSTANCE_FAILED;
	if (connect_to(&address, deadline, &fd, &reply, error))
	{
		instance_wire wire = {fd, deadline};
		reply = exchange(&wire, request, error);
		(void)close(fd);
	}
	dd_arena_restore(scratch, mark);
	return reply;
}
