// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: whether the machine has a way out, on the POSIX systems: the interfaces the kernel lists, read at once,
// where probing the network would wait on it. An interface that is up and running, is not the loopback, and carries an
// address a packet can leave by counts; so does an interface whose interfaces cannot be listed, which is taken as
// online.

// The interface flags are the BSD and glibc's own, which strict C17 hides unless a feature macro asks for them.
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "web_internal.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>

// Whether any interface in the list is a way out: up and running, not the loopback, and with an address that is neither
// link-local nor unspecified. Exported for the tests, which pass lists made by hand.
bool web_has_online_interface(const struct ifaddrs* interfaces)
{
	const uint32_t required = (uint32_t)(IFF_UP | IFF_RUNNING);

	for (const struct ifaddrs* i = interfaces; i != NULL; i = i->ifa_next)
	{
		const uint32_t flags = (uint32_t)i->ifa_flags;
		if (i->ifa_addr == NULL || (flags & required) != required || (flags & (uint32_t)IFF_LOOPBACK) != 0)
		{
			continue;
		}

		if (i->ifa_addr->sa_family == AF_INET)
		{
			const uint32_t address = ntohl(((const struct sockaddr_in*)i->ifa_addr)->sin_addr.s_addr);
			// 169.254.0.0/16 is where an interface falls back when nothing gave it an address.
			if (address != 0 && (address >> 16) != 0xA9FEu)
			{
				return true;
			}
		}
		else if (i->ifa_addr->sa_family == AF_INET6)
		{
			const struct in6_addr* const address = &((const struct sockaddr_in6*)i->ifa_addr)->sin6_addr;
			if (!IN6_IS_ADDR_LINKLOCAL(address) && !IN6_IS_ADDR_UNSPECIFIED(address) && !IN6_IS_ADDR_LOOPBACK(address))
			{
				return true;
			}
		}
	}

	return false;
}

bool web_backend_is_online(void)
{
	struct ifaddrs* interfaces = NULL;
	if (getifaddrs(&interfaces) != 0)
	{
		return true;
	}

	const bool online = web_has_online_interface(interfaces);
	freeifaddrs(interfaces);
	return online;
}
