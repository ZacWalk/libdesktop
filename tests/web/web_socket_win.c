// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the scripted server's sockets over Winsock, for the Windows build of the web tests.

#include "web_tests.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include <limits.h>
#include <string.h>

// 0 before the first start, 1 once Winsock is up, -1 where it could not be.
static int32_t web_socket_state;

static SOCKET web_socket_native(const web_socket s)
{
	return (SOCKET)(uintptr_t)s;
}

static web_socket web_socket_of(const SOCKET s)
{
	return s == INVALID_SOCKET ? WEB_NO_SOCKET : (web_socket)(intptr_t)s;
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

static int32_t web_socket_clamp(const size_t len)
{
	return len > (size_t)INT_MAX ? INT_MAX : (int32_t)len;
}

bool web_socket_start(void)
{
	if (web_socket_state == 0)
	{
		WSADATA data;
		web_socket_state = WSAStartup(MAKEWORD(2, 2), &data) == 0 ? 1 : -1;
	}
	return web_socket_state == 1;
}

web_socket web_socket_listen(uint16_t* port)
{
	const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
	{
		return WEB_NO_SOCKET;
	}
	struct sockaddr_in address = web_socket_loopback(0);
	int32_t length = (int32_t)sizeof address;
	if (bind(s, (const struct sockaddr*)&address, (int32_t)sizeof address) != 0 || listen(s, 64) != 0 ||
	    getsockname(s, (struct sockaddr*)&address, &length) != 0)
	{
		closesocket(s);
		return WEB_NO_SOCKET;
	}
	*port = ntohs(address.sin_port);
	return web_socket_of(s);
}

web_socket web_socket_connect(const uint16_t port)
{
	const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
	{
		return WEB_NO_SOCKET;
	}
	const struct sockaddr_in address = web_socket_loopback(port);
	if (connect(s, (const struct sockaddr*)&address, (int32_t)sizeof address) != 0)
	{
		closesocket(s);
		return WEB_NO_SOCKET;
	}
	return web_socket_of(s);
}

web_socket web_socket_accept(const web_socket listener)
{
	return web_socket_of(accept(web_socket_native(listener), NULL, NULL));
}

void web_socket_stop(const web_socket s)
{
	(void)shutdown(web_socket_native(s), SD_BOTH);
}

void web_socket_close(const web_socket s)
{
	(void)closesocket(web_socket_native(s));
}

void web_socket_timeout(const web_socket s, const uint32_t ms)
{
	const DWORD timeout = ms;
	(void)setsockopt(web_socket_native(s), SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, (int32_t)sizeof timeout);
}

int64_t web_socket_receive(const web_socket s, const dd_slice_u8 out)
{
	return recv(web_socket_native(s), (char*)out.p, web_socket_clamp(out.len), 0);
}

int64_t web_socket_send(const web_socket s, const dd_view_u8 bytes)
{
	return send(web_socket_native(s), (const char*)bytes.p, web_socket_clamp(bytes.len), 0);
}
