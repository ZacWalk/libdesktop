// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the scripted server's sockets over POSIX sockets, for the Linux and macOS builds of the web tests.

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "web_tests.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int32_t web_socket_native(const web_socket s)
{
	return (int32_t)s;
}

static struct sockaddr_in web_socket_loopback(const uint16_t port)
{
	struct sockaddr_in address;
	memset(&address, 0, sizeof address);
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons(port);
	return address;
}

bool web_socket_start(void)
{
	// A peer that closes first must not end the run: a send to it fails instead.
	(void)signal(SIGPIPE, SIG_IGN);
	return true;
}

web_socket web_socket_listen(uint16_t* port)
{
	const int32_t s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0)
	{
		return WEB_NO_SOCKET;
	}
	struct sockaddr_in address = web_socket_loopback(0);
	socklen_t length = (socklen_t)sizeof address;
	if (bind(s, (const struct sockaddr*)&address, (socklen_t)sizeof address) != 0 || listen(s, 64) != 0 ||
	    getsockname(s, (struct sockaddr*)&address, &length) != 0)
	{
		(void)close(s);
		return WEB_NO_SOCKET;
	}
	*port = ntohs(address.sin_port);
	return (web_socket)s;
}

web_socket web_socket_connect(const uint16_t port)
{
	const int32_t s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0)
	{
		return WEB_NO_SOCKET;
	}
	const struct sockaddr_in address = web_socket_loopback(port);
	if (connect(s, (const struct sockaddr*)&address, (socklen_t)sizeof address) != 0)
	{
		(void)close(s);
		return WEB_NO_SOCKET;
	}
	return (web_socket)s;
}

web_socket web_socket_accept(const web_socket listener)
{
	const int32_t s = accept(web_socket_native(listener), NULL, NULL);
	return s < 0 ? WEB_NO_SOCKET : (web_socket)s;
}

void web_socket_stop(const web_socket s)
{
	(void)shutdown(web_socket_native(s), SHUT_RDWR);
}

void web_socket_close(const web_socket s)
{
	(void)close(web_socket_native(s));
}

void web_socket_timeout(const web_socket s, const uint32_t ms)
{
	struct timeval timeout;
	memset(&timeout, 0, sizeof timeout);
	timeout.tv_sec = (time_t)(ms / 1000u);
	timeout.tv_usec = (suseconds_t)((ms % 1000u) * 1000u);
	(void)setsockopt(web_socket_native(s), SOL_SOCKET, SO_RCVTIMEO, &timeout, (socklen_t)sizeof timeout);
}

int64_t web_socket_receive(const web_socket s, const dd_slice_u8 out)
{
	return (int64_t)recv(web_socket_native(s), out.p, out.len, 0);
}

int64_t web_socket_send(const web_socket s, const dd_view_u8 bytes)
{
	return (int64_t)send(web_socket_native(s), bytes.p, bytes.len, 0);
}
