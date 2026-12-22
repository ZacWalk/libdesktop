// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what reaches a view from outside its window's thread: the mailbox, which a worker hands its result to. A
// worker never touches a view's block or a record bound to it - it posts, and the view hears the result as a posted
// event (UI_EV_POSTED) on its window's thread, carrying the token and the generation the work was asked for, so that
// stale work is dropped. A post is a token and a small payload, copied, or a packed block handed over whole. A view's
// timers are its window's (ui_view_timer). C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_POST_H
#define LIBDESKTOP_PLATFORM_POST_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The view a post is for: the application's block, named by its address. The platform never reads it: each window's ui
   compares the address with the views it shows as the mail is handed over (ui_window_post), so a view since closed -
   its block freed - is safe to name. */
struct ui_view;

enum
{
	/* The most bytes a post copies. More is a packed block, handed over whole. */
	PF_POST_PAYLOAD = 64,
	/* The most posts the mailbox holds at once. It starts with far fewer and grows while posts wait for a loop held up
	   - a long callback, a native dialog - so that a worker's result is not refused for want of room. */
	PF_MAILBOX_MAX = 1024 * 1024
};

/* Hands view a result: token, which says what it is, generation, the view's generation (ui_view.generation) the work
   was asked for with, and payload, copied (at most PF_POST_PAYLOAD bytes). The view hears it as UI_EV_POSTED on its
   window's thread at the next pass, in the order posts were made, with the payload valid for the call, and the
   generation, which it compares with its own to drop the work of a showing since ended. A view that is not shown by
   then is not told, and the post is dropped: a payload that owns something - a block, a handle - is posted with
   pf_post_owned, which is told. Any thread; it never waits for the loop. DD_INVALID_ARGUMENT for a null view or a
   payload that is too long, DD_LIMIT when the mailbox holds PF_MAILBOX_MAX posts, DD_NO_MEMORY when it cannot grow,
   DD_NOT_FOUND when no run is going. */
dd_status pf_post(struct ui_view* view, uint64_t token, uint64_t generation, dd_view_u8 payload);

/* What gives back what a post's payload owns when its view does not hear it: called with the ctx, the token and the
   copy of the payload the post made, on the loop's thread. */
typedef void pf_post_discard_fn(void* ctx, uint64_t token, dd_view_u8 payload);

/* pf_post for a payload that owns something - a block, a handle, a reference - which the view takes over when it hears
   the post. With DD_OK the payload is the platform's, and is handed over exactly once: the view hears UI_EV_POSTED, or
   discard is called with ctx, the token and the payload's copy - when no window shows the view as the post is handed
   over, or when the run ends with the post not handed over yet. discard is called on the loop's thread, as a callback
   of the application's; pf_post and pf_post_owned refuse there while the run ends. With any other status discard is
   not called and the payload is still the caller's. DD_INVALID_ARGUMENT for a null discard, and pf_post's
   statuses. */
dd_status pf_post_owned(struct ui_view* view, uint64_t token, uint64_t generation, dd_view_u8 payload,
                        pf_post_discard_fn* discard, void* ctx);

/* Hands view a packed block whole: what pf_post does with a payload too large to copy - a folder's listing, a decoded
   picture. The block must come from the run's allocator (pf_allocator). With DD_OK it is the platform's: the view hears
   UI_EV_POSTED with the block's bytes as the payload, valid for the call - it copies what it keeps - and the platform
   gives the block back to the run's allocator after, on the loop's thread, whether the view heard it or not: not shown,
   or the run ending. With any other status it is still the caller's. Any thread. DD_INVALID_ARGUMENT for a null view or
   block, and pf_post's other statuses. */
dd_status pf_post_block(struct ui_view* view, uint64_t token, uint64_t generation, const dd_block* block);

#ifdef __cplusplus
}
#endif

#endif
