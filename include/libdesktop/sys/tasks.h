// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: work that runs off the thread that asks for it. A queue holds work in the order it was posted: a function, its
// context, and a payload of up to SYS_TASK_PAYLOAD bytes that the queue copies in, so a post allocates nothing. A strand
// serves one or more queues, in order, on the threads of a scheduler's pool - never a thread of its own. A strand's work
// runs in batches: with max_concurrency 1 a batch is up to 32 tasks, run in turn by one thread; with more, each batch is
// one task, and up to that many of the strand's tasks run at once, each on its own thread, so a task that blocks holds
// back no other. A batch that has run for a few milliseconds gives the tasks it has not begun back to the front of their
// queue, so a ready strand of higher priority waits no longer than that. A scheduler's ready strands are served by
// priority (interactive first, bulk last), then in turn. replace
// drops what waits and adds the new work; replace_after holds a queue until the delay has passed with nothing newer
// replacing the work, so a burst of requests settles once. A scheduler is one block, and its threads are sys_pool's,
// started with it.

#ifndef LIBDESKTOP_SYS_TASKS_H
#define LIBDESKTOP_SYS_TASKS_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The payload a task carries, copied in at the post.
enum
{
	SYS_TASK_PAYLOAD = 48
};

// Served first: the lower the value, the sooner a ready strand is taken.
typedef enum sys_priority
{
	SYS_PRIORITY_INTERACTIVE,
	SYS_PRIORITY_NORMAL,
	SYS_PRIORITY_BACKGROUND,
	SYS_PRIORITY_BULK,
} sys_priority;

typedef void (*sys_task_fn)(void* ctx, dd_view_u8 payload);

typedef struct sys_task
{
	sys_task_fn fn;
	void* ctx;
	uint32_t len;
	uint8_t payload[SYS_TASK_PAYLOAD];
	sys_task_fn discard;
} sys_task;

typedef struct sys_tasks sys_tasks; // a scheduler: opaque, one block

// The caller's ring of task slots a queue holds its work in.
typedef struct sys_task_slice
{
	sys_task* p;
	size_t len;
} sys_task_slice;

// A queue of tasks in a ring of items the caller gives it. Zeroed is unusable until sys_queue_init. Do not move, free or
// reinitialize the queue or its ring while served by a strand, used by an API call, or holding work (even before a strand
// starts). Unserved work waits for a strand, a replacement, queue close or scheduler stop.
typedef struct sys_queue
{
	sys_tasks* owner;
	sys_task_slice items;
	size_t head;
	size_t count;
	uint64_t held_until; // monotonic nanoseconds, while held
	bool held;
	bool closed;
	struct sys_queue* pending_prev;
	struct sys_queue* pending_next;
	size_t owned;
	size_t retired;
	bool draining;
	uint32_t replaced; // replaces so far, so a batch gives back only what no replace has superseded
} sys_queue;

// Makes a queue of tasks over items, a ring of at least one slot that must outlive the queue.
void sys_queue_init(sys_queue* queue, sys_tasks* tasks, sys_task_slice items);
// Adds a task at the end, copying the payload, for work whose payload owns nothing: a task that waits may be dropped
// without a call, by a replace, a close or a stop. DD_LIMIT when the ring is full, including slots still being
// discarded. DD_INVALID_ARGUMENT for a null fn, an invalid payload, a closed queue or a stopped scheduler.
dd_status sys_queue_post(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload);
// Adds a task whose payload owns something, such as a reference or a block. DD_OK transfers ownership to exactly one of
// fn (taken for a batch) or discard (removed before a batch takes it), which must not be null: no path drops an owned
// task without calling one of them. On refusal neither callback runs and ownership stays with the caller. Both receive
// ctx and the copy, valid for the call only. Discard runs outside the scheduler lock, with no thread affinity. It may
// query or post, but must not wait for scheduler progress or start, replace, close or stop work on the same scheduler.
// The statuses are sys_queue_post's.
dd_status sys_queue_post_owned(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload, sys_task_fn discard);
// Discards waiting work and adds the new task atomically. While another call's discards of this queue still run, the
// work it retires waits behind them, and the new task cannot be taken until they end; DD_LIMIT, leaving the queue
// unchanged, only when every slot would then be waiting for those discards.
dd_status sys_queue_replace(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload);
// sys_queue_replace for a task whose payload owns something, settled as sys_queue_post_owned's.
dd_status sys_queue_replace_owned(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload, sys_task_fn discard);
// Drops what waits, then adds the task, and holds the queue for delay_ms: nothing in it runs until that has passed with no
// newer replace_after, and work posted meanwhile waits with it.
dd_status sys_queue_replace_after(sys_queue* queue, uint32_t delay_ms, sys_task_fn fn, void* ctx, dd_view_u8 payload);
// sys_queue_replace_after for a task whose payload owns something, settled as sys_queue_post_owned's.
dd_status sys_queue_replace_after_owned(sys_queue* queue, uint32_t delay_ms, sys_task_fn fn, void* ctx,
                                        dd_view_u8 payload, sys_task_fn discard);
// The tasks waiting, due or not.
size_t sys_queue_size(sys_queue* queue);
// Takes no more posts and settles waiting work before returning. Batches already taken still run.
void sys_queue_close(sys_queue* queue);

typedef void (*sys_hook_fn)(void* ctx);

typedef struct sys_strand_options
{
	sys_priority priority;
	uint32_t max_concurrency; // 0 is 1: strictly serial
	sys_hook_fn after_batch;  // optional: runs on the thread that ran a batch, after it
	void* after_ctx;
} sys_strand_options;

typedef struct sys_queue_list
{
	sys_queue* const* p;
	size_t len;
} sys_queue_list;

// A strand. Zeroed is unstarted. It is registered with its scheduler while it runs, so it must not move until stopped.
typedef struct sys_strand
{
	sys_tasks* tasks;
	sys_queue_list queues;
	sys_strand_options options;
	uint32_t in_flight; // batches running now
	uint64_t served;    // the scheduler's turn when a batch last began, for taking ready strands in turn
	bool stopping;
	bool started;
} sys_strand;

// Serves queues with the scheduler's threads. The queues and the list must outlive the strand. DD_LIMIT when the scheduler
// already serves its maximum number of strands.
dd_status sys_strand_start(sys_tasks* tasks, sys_queue_list queues, const sys_strand_options* options,
                           sys_strand* strand);
// Takes no more work and discards what was waiting in its queues. An external stop waits for disposal and for batches
// in flight, including their hooks. A stop from its own batch does not wait for that batch or another thread's drain.
// A stopped strand may be started again once its stop calls, batches and drains have finished. Its queues stay open.
void sys_strand_stop(sys_strand* strand);

typedef struct sys_tasks_config
{
	uint32_t threads;     // the threads that serve strands, 1 to 64
	uint32_t max_strands; // strands a scheduler serves at once
} sys_tasks_config;

// The block a scheduler with this config takes, aligned to 8; 0 for a config that is not one.
size_t sys_tasks_size(const sys_tasks_config* config);
// Makes a scheduler in block and starts its threads. The block must stay alive until sys_tasks_stop.
dd_status sys_tasks_init(dd_slice_u8 block, const sys_tasks_config* config, sys_tasks** out, dd_error* error);
// Makes a scheduler in one block from alloc, for sys_tasks_destroy to give back.
dd_status sys_tasks_create(const sys_tasks_config* config, const dd_allocator* alloc, sys_tasks** out, dd_error* error);
// Stops admission, discards all waiting work (including unserved queues), and joins the threads after their batches.
// Do not call from a task, batch hook or disposer. The caller serializes stop, destroy and reinitialization with one
// another, and ensures no API calls, workers or disposers are using storage before reinitializing or freeing it.
void sys_tasks_stop(sys_tasks* tasks);
// Stops the scheduler and gives its block back to alloc, the allocator it was made with. Null is ignored.
void sys_tasks_destroy(sys_tasks* tasks, const dd_allocator* alloc);

#ifdef __cplusplus
}
#endif

#endif
