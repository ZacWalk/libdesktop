// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the GPU's crash guard. A marker in the application's settings - section "crash", name gpu_render_active - is
// set before the GPU is first made and cleared once a frame has presented, so a run that crashes in a driver leaves it
// set. The next start finds it and draws on the CPU for that run alone - a recovery session, which keeps the marker
// until it ends cleanly - and the GPU comes back after. A device lost beyond use fails the guard: the run goes on on
// the CPU and leaves the marker for the next start to find. An agent session is no start of the user's: it neither
// reads what a crashed run left nor writes what the user's next start would find, so it leaves the marker alone. The
// decode guard (hw_decode_active) is the decoder's, through sys_guard_* on pf_settings(); the platform's part in it is
// that a crash while decoding is never taken for the GPU's. Everything here runs on the loop's thread.

#include "pf_internal.h"

#include <string.h>

static void write_marker(bool active)
{
	if (!pf.guard.kept)
	{
		return;
	}
	sys_settings* settings = pf_settings();
	if (settings == NULL)
	{
		return;
	}
	/* A clear that fails is the dangerous direction: the marker stays, the next start believes this run crashed and
	   drops to the CPU, and the cause belongs in the log. */
	if (!sys_guard_set(settings, SYS_GUARD_GPU_RENDER, active) && !active)
	{
		pf_note("pf_guard_set", "Failed to clear crash guard");
	}
}

/* The marker this run set is cleared. A recovery session keeps the one the run before left, and a failed guard keeps
   its own. */
static void clear_marker(void)
{
	pf_guarding* g = &pf.guard;
	if (!g->held || g->suppressed || g->failed)
	{
		return;
	}
	g->held = false;
	write_marker(false);
}

uint32_t pf_guard_begin(uint32_t render, bool session)
{
	pf_guarding* g = &pf.guard;
	memset(g, 0, sizeof *g);
	g->kept = !session;
	/* An unnamed application's settings are held in memory for the run: nothing can have been left in them. */
	if (session || pf.config.name.len == 0)
	{
		return render;
	}
	sys_settings* settings = pf_settings();
	if (settings == NULL || !sys_guard_read(settings, SYS_GUARD_GPU_RENDER))
	{
		return render;
	}
	if (sys_guard_read(settings, SYS_GUARD_HW_VIDEO_DECODE))
	{
		/* The narrowest attribution: a crash while decoding is the decoder's, never the GPU's. The GPU's marker is
		   cleared, as the GPU's own start sets it again. */
		(void)sys_guard_set(settings, SYS_GUARD_GPU_RENDER, false);
		return render;
	}
	/* The marker stays until this run ends cleanly, whether the GPU is set aside or the application asked for the
	   CPU. */
	g->held = true;
	if (render == PF_RENDER_SOFTWARE)
	{
		return render;
	}
	g->suppressed = true;
	sys_guard_suppress(SYS_GUARD_GPU_RENDER, true);
	pf_note("pf_guard_begin", "Previous run lost the GPU device - using software rendering for this recovery session");
	return PF_RENDER_SOFTWARE;
}

void pf_core_gpu_arm(void)
{
	pf_guarding* g = &pf.guard;
	if (g->held || g->suppressed)
	{
		return;
	}
	g->held = true;
	g->confirmed = false;
	write_marker(true);
}

void pf_core_gpu_confirm(void)
{
	if (pf.guard.confirmed)
	{
		return;
	}
	pf.guard.confirmed = true;
	clear_marker();
}

void pf_core_gpu_release(void)
{
	clear_marker();
}

void pf_core_gpu_fail(void)
{
	pf_guarding* g = &pf.guard;
	g->failed = true;
	sys_guard_fail(SYS_GUARD_GPU_RENDER);
	if (!g->held)
	{
		g->held = true;
		write_marker(true);
	}
}

void pf_guard_end(bool clean)
{
	pf_guarding* g = &pf.guard;
	const bool recovery = g->suppressed;
	/* A recovery session that ends cleanly has shown the CPU path sound, and lets the GPU back. */
	if (clean)
	{
		g->suppressed = false;
		clear_marker();
	}
	if (recovery)
	{
		sys_guard_suppress(SYS_GUARD_GPU_RENDER, false);
	}
	memset(g, 0, sizeof *g);
}
