// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the agent's transport. Agent mode is the same loop with its input from a session: a client on the other end
// of the process's standard input and output speaks a protocol of lines, and what it asks of the application is done on
// the loop's thread, between passes, like anything else. The protocol is ui's agent's - its tools, its tiers, its
// answers - and pf_begin serves it where the command line asks (-mcp, -tool:); the transport is this: lines in, lines
// out, and the end of input. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_AGENT_H
#define LIBDESKTOP_PLATFORM_AGENT_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* The longest line the client may write: a mebibyte. A longer one is skipped, and the client answered with a JSON-RPC parse error (-32700, id null); the session goes on. */
	PF_AGENT_LINE_MAX = 1 << 20
};

/* The session's side of the transport. Both are called on the loop's thread, from pf_pump, with no lock held. */
typedef struct pf_agent
{
	void* ctx;
	/* One line of the client's input, without its line end, valid for the call. A tool that works on a window - an
	   input, a screenshot - is run here, or begun here and answered by a later pass once the window has caught up, with
	   pf_agent_write. */
	void (*line)(void* ctx, dd_string line);
	/* The client closed its end: the session is over, and the run ends with it. */
	void (*ended)(void* ctx);
} pf_agent;

/* Claims the process's standard input and output for a session: from here the protocol is all that goes to standard
   output - what anything else prints goes to standard error - and a thread reads standard input a line at a time,
   handing each to agent->line at the next pass. Its two line buffers come from the run's allocator. DD_EXISTS when a
   session is going, DD_NOT_FOUND when no run is, DD_IO for a process with no standard input or output, DD_NO_MEMORY. */
dd_status pf_agent_start(const pf_agent* agent);
/* Claims standard output alone, for a tool called once that only writes: nothing is read. */
dd_status pf_agent_start_output(void);
/* Writes line and a line end to the client and flushes. Any thread; calls take turns. DD_NOT_FOUND when no session is
   going. */
dd_status pf_agent_write(dd_string line);
/* A line for standard error - never protocol - ended with a line end. Any thread. */
void pf_agent_note(dd_string text);
/* Ends the session: the reader stops and standard output is the process's again. pf_end does it for a session still
   going. */
void pf_agent_stop(void);
bool pf_agent_active(void);

#ifdef __cplusplus
}
#endif

#endif
