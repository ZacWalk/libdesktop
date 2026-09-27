// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: work queues and strands (tasks.h) served by a scheduler on sys's pool. The scheduler's pool runs one serve loop
// per participant: the dispatching thread and the pool's workers each take a loop as their one task, and serve strands
// until the scheduler stops. Every loop takes exactly one task index, so all participants serve. A loop takes the ready
// strand of the highest priority that has been served least recently, runs a batch of its work outside the lock, and goes
// back to take another; with nothing ready it waits on the work event, timed to the next held queue's release. All the
// queues' state is under one lock.

#include "app_internal.h"

enum
{
	SYS_TASKS_MAGIC = 0x5442534b,
	SYS_TASKS_BATCH = 32,
	SYS_TASKS_SLICE_US = 4000, // a batch that has run this long gives the tasks it has not begun back to their queue
	SYS_TASKS_MAX_THREADS = SYS_POOL_MAX_PARTICIPANTS,
	SYS_PRIORITY_COUNT = 4
};

typedef struct sys_progress_waiter
{
	sys_event event;
	struct sys_progress_waiter* next;
	bool queued;
} sys_progress_waiter;

struct sys_tasks
{
	uint32_t magic;
	size_t size;      // the block's, for destroy
	uint32_t threads; // the participants serving strands
	uint32_t max_strands;
	size_t strand_count;
	sys_strand** strands;  // the registered strands, max_strands slots
	sys_pool pool;         // its workers serve; the dispatching thread is the pool's caller
	sys_thread dispatcher; // runs the pool's dispatch, which returns once every serve loop has ended
	sys_mutex lock;        // guards everything below, and each queue and strand
	sys_event work;        // automatic: a post, a change in what is due or a stop wakes one waiting loop
	sys_progress_waiter* progress_waiters; // waiters in stop/close woken when a batch or drain finishes
	bool stopping;
	uint32_t idle;      // serve loops waiting for work: a post sets the work event only for them
	sys_queue* pending; // queues with waiting work or an active drain
	uint64_t turn;      // counts the batches begun, which orders the strands of one priority
	sys_strand* running[SYS_TASKS_MAX_THREADS]; // the strand a participant runs a batch of
	uint64_t serving[SYS_TASKS_MAX_THREADS];    // the thread a participant's serve loop is on
};

static size_t align8(size_t n)
{
	return (n + 7) & ~(size_t)7;
}

size_t sys_tasks_size(const sys_tasks_config* config)
{
	size_t total = align8(sizeof(sys_tasks));
	size_t strands = 0;
	if (config == NULL || config->threads == 0 || config->threads > SYS_TASKS_MAX_THREADS || config->max_strands == 0 ||
	    !dd_mul_size(config->max_strands, sizeof(sys_strand*), &strands))
	{
		return 0;
	}
	if (!dd_add_size(total, align8(strands), &total))
	{
		return 0;
	}
	return total;
}

static bool sys_queue_valid(const sys_queue* queue)
{
	return queue != NULL && queue->owner != NULL && queue->items.p != NULL && queue->items.len != 0;
}

void sys_queue_init(sys_queue* queue, sys_tasks* tasks, sys_task_slice items)
{
	memset(queue, 0, sizeof *queue);
	queue->owner = tasks;
	queue->items = items;
}

static void strand_finish_ready_stops(sys_tasks* t);

static bool queue_retiring(const sys_queue* q)
{
	return q->retired != 0 || q->draining;
}

static uint64_t now_ns(void)
{
	return sys_monotonic_ns();
}

// Whether the queue has work due now: it has tasks, and is not held by a replace_after that has yet to pass.
static bool queue_due(const sys_queue* q, uint64_t now)
{
	return q->count != 0 && !queue_retiring(q) && (!q->held || now >= q->held_until);
}

// The queue's earliest release, while it holds work behind a replace_after.
static bool queue_release(const sys_queue* q, uint64_t now, uint64_t* at)
{
	if (q->count == 0 || queue_retiring(q) || !q->held || now >= q->held_until)
	{
		return false;
	}
	*at = q->held_until;
	return true;
}

// Wakes one waiting serve loop. A loop that is serving goes back for more work before it waits, so a post finds none
// to wake while every loop is busy and makes no system call.
static void queue_wake(sys_tasks* t)
{
	if (!t->stopping && t->idle != 0)
	{
		sys_event_set(&t->work);
	}
}

static void queue_link(sys_queue* q)
{
	sys_tasks* t = q->owner;
	if (q->pending_prev == NULL && t->pending != q)
	{
		q->pending_next = t->pending;
		if (t->pending != NULL)
		{
			t->pending->pending_prev = q;
		}
		t->pending = q;
	}
}

static void queue_unlink_if_idle(sys_queue* q)
{
	sys_tasks* t = q->owner;
	if (q->count != 0 || queue_retiring(q) || (q->pending_prev == NULL && t->pending != q))
	{
		return;
	}
	if (q->pending_prev != NULL)
	{
		q->pending_prev->pending_next = q->pending_next;
	}
	else
	{
		t->pending = q->pending_next;
	}
	if (q->pending_next != NULL)
	{
		q->pending_next->pending_prev = q->pending_prev;
	}
	q->pending_prev = NULL;
	q->pending_next = NULL;
}

// Adds a task at the end of the ring, under the scheduler's lock.
static void queue_push(sys_queue* q, sys_task_fn fn, void* ctx, dd_view_u8 payload, sys_task_fn discard)
{
	sys_task* slot = &q->items.p[(q->head + q->retired + q->count) % q->items.len];
	slot->fn = fn;
	slot->ctx = ctx;
	slot->len = (uint32_t)payload.len;
	slot->discard = discard;
	if (payload.len != 0)
	{
		memcpy(slot->payload, payload.p, payload.len);
	}
	++q->count;
	if (discard != NULL)
	{
		++q->owned;
	}
	queue_link(q);
}

// Retired slots are a prefix of the ring; workers never take from a queue until its retirements finish.
static void queue_retire(sys_queue* q)
{
	if (q->owned != 0)
	{
		q->retired += q->count;
	}
	q->count = 0;
	q->owned = 0;
	q->held = false;
	queue_unlink_if_idle(q);
}

static sys_task queue_take_retired(sys_queue* q)
{
	const sys_task item = q->items.p[q->head];
	q->head = (q->head + 1) % q->items.len;
	--q->retired;
	return item;
}

static void signal_progress(sys_tasks* t)
{
	while (t->progress_waiters != NULL)
	{
		sys_progress_waiter* waiter = t->progress_waiters;
		t->progress_waiters = waiter->next;
		waiter->next = NULL;
		waiter->queued = false;
		sys_event_set(&waiter->event);
	}
}

// One caller owns this drain, including while its copy of a retired slot is outside the lock.
static void queue_drain(sys_tasks* t, sys_queue* q, sys_task item)
{
	for (;;)
	{
		sys_mutex_unlock_exclusive(&t->lock);
		if (item.discard != NULL)
		{
			item.discard(item.ctx, (dd_view_u8){item.payload, item.len});
		}
		sys_mutex_lock_exclusive(&t->lock);
		if (q->retired == 0)
		{
			break;
		}
		item = queue_take_retired(q);
	}
	q->draining = false;
	queue_unlink_if_idle(q);
	strand_finish_ready_stops(t);
	signal_progress(t);
	if (q->count != 0)
	{
		queue_wake(t);
	}
}

static bool queue_try_drain(sys_tasks* t, sys_queue* q)
{
	if (q->retired == 0 || q->draining)
	{
		return false;
	}
	q->draining = true;
	queue_drain(t, q, queue_take_retired(q));
	return true;
}

static void wait_for_progress(sys_tasks* t)
{
	sys_progress_waiter waiter;
	memset(&waiter, 0, sizeof waiter);
	// An event the system will not make is the one case that polls: the wait still ends, a millisecond at a time.
	if (sys_event_init(&waiter.event, true, false, NULL) != DD_OK)
	{
		sys_mutex_unlock_exclusive(&t->lock);
		sys_sleep_ms(1);
		sys_mutex_lock_exclusive(&t->lock);
		return;
	}
	waiter.next = t->progress_waiters;
	waiter.queued = true;
	t->progress_waiters = &waiter;
	sys_mutex_unlock_exclusive(&t->lock);
	(void)sys_event_wait(&waiter.event, SYS_WAIT_INFINITE);
	sys_mutex_lock_exclusive(&t->lock);
	if (waiter.queued)
	{
		sys_progress_waiter** link = &t->progress_waiters;
		while (*link != NULL)
		{
			if (*link == &waiter)
			{
				*link = waiter.next;
				break;
			}
			link = &(*link)->next;
		}
	}
	sys_event_destroy(&waiter.event);
}

static dd_status queue_add(sys_queue* q, sys_task_fn fn, void* ctx, dd_view_u8 payload, sys_task_fn discard,
                           bool replace, bool hold, uint32_t delay_ms)
{
	if (!sys_queue_valid(q) || fn == NULL || payload.len > SYS_TASK_PAYLOAD || (payload.len != 0 && payload.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	sys_tasks* t = q->owner;
	sys_mutex_lock_exclusive(&t->lock);

	if (q->closed || t->stopping)
	{
		sys_mutex_unlock_exclusive(&t->lock);
		return DD_INVALID_ARGUMENT;
	}
	// A replace retires what waits behind any slots retired already, and a drain that is running discards them after
	// what it has begun; it is refused only when every slot would then wait for that drain.
	const size_t retired_after = q->retired + (q->owned != 0 ? q->count : 0);
	if (replace ? q->draining && retired_after >= q->items.len : q->count + q->retired == q->items.len)
	{
		sys_mutex_unlock_exclusive(&t->lock);
		return DD_LIMIT;
	}
	sys_task first = {0};
	bool drain = false;
	if (replace)
	{
		++q->replaced;
		queue_retire(q);
		if (q->retired != 0 && !q->draining)
		{
			// Make room even when replacing a full, single-slot queue.
			q->draining = true;
			drain = true;
			first = queue_take_retired(q);
		}
	}
	if (hold)
	{
		q->held = true;
		q->held_until = now_ns() + (uint64_t)delay_ms * 1000000u;
	}
	queue_push(q, fn, ctx, payload, discard);
	if (drain)
	{
		queue_drain(t, q, first);
	}
	else
	{
		queue_wake(t);
	}
	sys_mutex_unlock_exclusive(&t->lock);
	return DD_OK;
}

dd_status sys_queue_post(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload)
{
	return queue_add(queue, fn, ctx, payload, NULL, false, false, 0);
}

dd_status sys_queue_post_owned(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload, sys_task_fn discard)
{
	LD_CHECK(discard != NULL);
	return queue_add(queue, fn, ctx, payload, discard, false, false, 0);
}

dd_status sys_queue_replace(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload)
{
	return queue_add(queue, fn, ctx, payload, NULL, true, false, 0);
}

dd_status sys_queue_replace_owned(sys_queue* queue, sys_task_fn fn, void* ctx, dd_view_u8 payload, sys_task_fn discard)
{
	LD_CHECK(discard != NULL);
	return queue_add(queue, fn, ctx, payload, discard, true, false, 0);
}

dd_status sys_queue_replace_after(sys_queue* queue, uint32_t delay_ms, sys_task_fn fn, void* ctx, dd_view_u8 payload)
{
	return queue_add(queue, fn, ctx, payload, NULL, true, true, delay_ms);
}

dd_status sys_queue_replace_after_owned(sys_queue* queue, uint32_t delay_ms, sys_task_fn fn, void* ctx,
                                        dd_view_u8 payload, sys_task_fn discard)
{
	LD_CHECK(discard != NULL);
	return queue_add(queue, fn, ctx, payload, discard, true, true, delay_ms);
}

size_t sys_queue_size(sys_queue* queue)
{
	if (!sys_queue_valid(queue))
	{
		return 0;
	}
	sys_mutex_lock_exclusive(&queue->owner->lock);
	const size_t n = queue->count;
	sys_mutex_unlock_exclusive(&queue->owner->lock);
	return n;
}

void sys_queue_close(sys_queue* queue)
{
	if (!sys_queue_valid(queue))
	{
		return;
	}
	sys_tasks* t = queue->owner;
	sys_mutex_lock_exclusive(&t->lock);
	queue->closed = true;
	queue_retire(queue);
	while (queue_retiring(queue))
	{
		if (!queue_try_drain(t, queue))
		{
			wait_for_progress(t);
		}
	}
	sys_mutex_unlock_exclusive(&t->lock);
}

// ---- Strands ---------------------------------------------------------------------------------------------------------

// Whether a strand may take a batch now: it has due work in one of its queues, and has room for another batch.
static bool strand_ready(const sys_strand* strand, uint64_t now)
{
	if (strand->stopping || strand->in_flight >= strand->options.max_concurrency)
	{
		return false;
	}
	for (size_t i = 0; i < strand->queues.len; ++i)
	{
		if (queue_due(strand->queues.p[i], now))
		{
			return true;
		}
	}
	return false;
}

// The ready strand to serve next: the highest priority, and within it the least recently served. Under the lock. *release
// is the earliest release of any queue held behind a replace_after, when *has_release is true, so a waiting loop wakes
// for it. It walks every strand's queues, which is cheap for the handful of strands and queues an application makes;
// due work kept per strand would be the change if they grew to hundreds.
static sys_strand* pick_strand(sys_tasks* t, uint64_t now, uint64_t* release, bool* has_release)
{
	sys_strand* best = NULL;
	*has_release = false;
	for (size_t i = 0; i < t->strand_count; ++i)
	{
		sys_strand* s = t->strands[i];
		if (best != NULL && (s->options.priority > best->options.priority ||
		                     (s->options.priority == best->options.priority && s->served >= best->served)))
		{
			continue;
		}
		if (strand_ready(s, now))
		{
			best = s;
		}
	}
	if (best != NULL)
	{
		return best;
	}
	for (size_t i = 0; i < t->strand_count; ++i)
	{
		const sys_strand* s = t->strands[i];
		if (s->stopping)
		{
			continue;
		}
		for (size_t k = 0; k < s->queues.len; ++k)
		{
			uint64_t at = 0;
			if (queue_release(s->queues.p[k], now, &at) && (!*has_release || at < *release))
			{
				*release = at;
				*has_release = true;
			}
		}
	}
	return best;
}

// Whether an idle loop has something to do: a strand is ready, or a queue's hold must be waited out, which the loop that
// asks was perhaps the only one doing.
static bool any_waiting(const sys_tasks* t, uint64_t now)
{
	for (size_t i = 0; i < t->strand_count; ++i)
	{
		const sys_strand* s = t->strands[i];
		if (strand_ready(s, now))
		{
			return true;
		}
		for (size_t k = 0; !s->stopping && k < s->queues.len; ++k)
		{
			uint64_t at = 0;
			if (queue_release(s->queues.p[k], now, &at))
			{
				return true;
			}
		}
	}
	return false;
}

// Takes up to limit due tasks of the strand's first due queue into batch, in order, and names that queue in *from. Under
// the lock. Returns the count.
static size_t strand_take(sys_strand* strand, uint64_t now, sys_task* batch, size_t limit, sys_queue** from)
{
	for (size_t i = 0; i < strand->queues.len; ++i)
	{
		sys_queue* q = strand->queues.p[i];
		if (!queue_due(q, now))
		{
			continue;
		}
		*from = q;
		const size_t n = q->count < limit ? q->count : limit;
		for (size_t k = 0; k < n; ++k)
		{
			batch[k] = q->items.p[q->head];
			if (batch[k].discard != NULL)
			{
				--q->owned;
			}
			q->head = (q->head + 1) % q->items.len;
		}
		q->count -= n;
		q->held = false;
		queue_unlink_if_idle(q);
		return n;
	}
	*from = NULL;
	return 0;
}

// Gives the tasks of a batch it has not begun back to the front of their queue, when nothing has replaced, closed or
// stopped that work since it was taken and the ring has room. Under the lock. Returns whether it did; if not, the batch
// runs them, so a task taken is never lost.
static bool strand_give_back(sys_tasks* t, sys_strand* strand, sys_queue* q, uint32_t replaced, const sys_task* rest,
                             size_t n)
{
	if (t->stopping || strand->stopping || q->closed || q->replaced != replaced || queue_retiring(q) ||
	    q->count + n > q->items.len)
	{
		return false;
	}
	q->head = (q->head + q->items.len - n) % q->items.len;
	for (size_t k = 0; k < n; ++k)
	{
		q->items.p[(q->head + k) % q->items.len] = rest[k];
		if (rest[k].discard != NULL)
		{
			++q->owned;
		}
	}
	q->count += n;
	queue_link(q);
	return true;
}

static uint32_t ms_until(uint64_t at, uint64_t now)
{
	if (at <= now)
	{
		return 1;
	}
	const uint64_t ms = (at - now + 999999u) / 1000000u;
	return ms > 60000u ? 60000u : (uint32_t)ms;
}

// A strand remains registered until its final batch (including the hook) has returned. Under the scheduler's lock.
static void strand_finish_stop(sys_tasks* t, sys_strand* strand)
{
	for (size_t i = 0; i < t->strand_count; ++i)
	{
		if (t->strands[i] == strand)
		{
			memmove(&t->strands[i], &t->strands[i + 1], (t->strand_count - i - 1) * sizeof(sys_strand*));
			--t->strand_count;
			break;
		}
	}
	strand->started = false;
}

static bool strand_stop_ready(const sys_strand* strand)
{
	if (!strand->stopping || strand->in_flight != 0)
	{
		return false;
	}
	for (size_t i = 0; i < strand->queues.len; ++i)
	{
		if (queue_retiring(strand->queues.p[i]))
		{
			return false;
		}
	}
	return true;
}

static void strand_finish_ready_stops(sys_tasks* t)
{
	for (size_t i = 0; i < t->strand_count;)
	{
		sys_strand* s = t->strands[i];
		if (strand_stop_ready(s))
		{
			strand_finish_stop(t, s);
		}
		else
		{
			++i;
		}
	}
}

// The serve loop of one participant, under the lock on entry and exit.
static void serve(sys_tasks* t, uint32_t slot)
{
	sys_task batch[SYS_TASKS_BATCH];

	sys_mutex_lock_exclusive(&t->lock);
	t->serving[slot] = sys_thread_id();
	while (!t->stopping)
	{
		const uint64_t now = now_ns();
		uint64_t release = 0;
		bool has_release = false;
		sys_strand* strand = pick_strand(t, now, &release, &has_release);

		if (strand != NULL)
		{
			const size_t limit = strand->options.max_concurrency > 1 ? 1 : SYS_TASKS_BATCH;
			sys_queue* from = NULL;
			const size_t n = strand_take(strand, now, batch, limit, &from);
			const uint32_t replaced = from != NULL ? from->replaced : 0;
			++strand->in_flight;
			strand->served = ++t->turn;
			t->running[slot] = strand;
			if (t->idle != 0 && any_waiting(t, now))
			{
				queue_wake(t);
			}
			sys_mutex_unlock_exclusive(&t->lock);

			for (size_t k = 0; k < n; ++k)
			{
				batch[k].fn(batch[k].ctx, (dd_view_u8){batch[k].payload, batch[k].len});
				if (k + 1 < n && now_ns() - now >= (uint64_t)SYS_TASKS_SLICE_US * 1000u)
				{
					sys_mutex_lock_exclusive(&t->lock);
					const bool gave = strand_give_back(t, strand, from, replaced, &batch[k + 1], n - k - 1);
					sys_mutex_unlock_exclusive(&t->lock);
					if (gave)
					{
						break;
					}
				}
			}
			if (strand->options.after_batch != NULL)
			{
				strand->options.after_batch(strand->options.after_ctx);
			}

			sys_mutex_lock_exclusive(&t->lock);
			--strand->in_flight;
			t->running[slot] = NULL;
			if (strand_stop_ready(strand))
			{
				strand_finish_stop(t, strand);
			}
			signal_progress(t);
			continue;
		}

		const uint32_t timeout = has_release ? ms_until(release, now) : SYS_WAIT_INFINITE;
		++t->idle;
		sys_mutex_unlock_exclusive(&t->lock);
		(void)sys_event_wait(&t->work, timeout);
		sys_mutex_lock_exclusive(&t->lock);
		--t->idle;
	}
	t->serving[slot] = 0;
	sys_event_set(&t->work); // the stop passes from loop to loop
	sys_mutex_unlock_exclusive(&t->lock);
}

static void serve_task(void* ctx, size_t task, uint32_t worker)
{
	(void)task;
	serve((sys_tasks*)ctx, worker);
}

static void dispatch_main(void* ctx)
{
	sys_tasks* t = (sys_tasks*)ctx;
	sys_pool_run(&t->pool, serve_task, t, t->threads);
}

dd_status sys_strand_start(sys_tasks* tasks, sys_queue_list queues, const sys_strand_options* options,
                           sys_strand* strand)
{
	if (tasks == NULL || strand == NULL || queues.p == NULL || queues.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 0; i < queues.len; ++i)
	{
		if (!sys_queue_valid(queues.p[i]) || queues.p[i]->owner != tasks)
		{
			return DD_INVALID_ARGUMENT;
		}
	}

	sys_strand_options opts = options != NULL ? *options : (sys_strand_options){SYS_PRIORITY_NORMAL, 1, NULL, NULL};
	if ((int)opts.priority < 0 || (int)opts.priority >= SYS_PRIORITY_COUNT)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (opts.max_concurrency == 0)
	{
		opts.max_concurrency = 1;
	}

	sys_mutex_lock_exclusive(&tasks->lock);
	if (tasks->magic != SYS_TASKS_MAGIC || tasks->stopping || strand->started)
	{
		sys_mutex_unlock_exclusive(&tasks->lock);
		return DD_INVALID_ARGUMENT;
	}
	if (tasks->strand_count >= tasks->max_strands)
	{
		sys_mutex_unlock_exclusive(&tasks->lock);
		return DD_LIMIT;
	}
	*strand = (sys_strand){tasks, queues, opts, 0, tasks->turn, false, true};
	tasks->strands[tasks->strand_count++] = strand;
	queue_wake(tasks);
	sys_mutex_unlock_exclusive(&tasks->lock);
	return DD_OK;
}

// Whether the calling thread is serving a batch of strand: such a stop must not wait for the batch it is in.
static bool stop_from_batch(const sys_tasks* t, const sys_strand* strand)
{
	const uint64_t self = sys_thread_id();
	for (uint32_t i = 0; i < t->threads && i < SYS_TASKS_MAX_THREADS; ++i)
	{
		if (t->running[i] == strand && t->serving[i] == self)
		{
			return true;
		}
	}
	return false;
}

void sys_strand_stop(sys_strand* strand)
{
	sys_tasks* t = strand != NULL ? strand->tasks : NULL;
	if (t == NULL)
	{
		return;
	}

	sys_mutex_lock_exclusive(&t->lock);
	const bool self = stop_from_batch(t, strand);
	if (strand->started && !strand->stopping)
	{
		strand->stopping = true;
		for (size_t i = 0; i < strand->queues.len; ++i)
		{
			queue_retire(strand->queues.p[i]);
		}
	}
	while (strand->started)
	{
		if (strand_stop_ready(strand))
		{
			strand_finish_stop(t, strand);
			break;
		}
		bool drained = false;
		for (size_t i = 0; i < strand->queues.len; ++i)
		{
			if (queue_try_drain(t, strand->queues.p[i]))
			{
				drained = true;
				break;
			}
		}
		if (!drained)
		{
			if (self)
			{
				break;
			}
			wait_for_progress(t);
		}
	}
	sys_mutex_unlock_exclusive(&t->lock);
}

// ---- The scheduler ---------------------------------------------------------------------------------------------------

dd_status sys_tasks_init(dd_slice_u8 block, const sys_tasks_config* config, sys_tasks** out, dd_error* error)
{
	size_t need;
	sys_tasks* t;
	dd_status status;
	if (config == NULL || out == NULL || config->threads == 0 || config->threads > SYS_TASKS_MAX_THREADS ||
	    config->max_strands == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	need = sys_tasks_size(config);
	if (need == 0 || block.p == NULL || block.len < need || ((uintptr_t)block.p & 7) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	memset(block.p, 0, need);
	t = (sys_tasks*)(void*)block.p;
	t->magic = SYS_TASKS_MAGIC;
	t->size = need;
	t->threads = config->threads;
	t->max_strands = config->max_strands;
	t->strands = (sys_strand**)(void*)(block.p + align8(sizeof(sys_tasks)));

	status = sys_event_init(&t->work, false, false, error);
	if (status == DD_OK)
	{
		status = sys_pool_start(&t->pool, t->threads, error);
	}
	if (status == DD_OK && sys_pool_participants(&t->pool) != t->threads)
	{
		// The pool holds fewer participants than asked for only when it could not start its workers.
		status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the scheduler's threads could not all start"));
	}
	if (status == DD_OK)
	{
		status = sys_thread_start(&t->dispatcher, dispatch_main, t, error);
	}
	if (status != DD_OK)
	{
		sys_pool_stop(&t->pool);
		sys_event_destroy(&t->work);
		t->magic = 0;
		return status;
	}
	*out = t;
	return DD_OK;
}

dd_status sys_tasks_create(const sys_tasks_config* config, const dd_allocator* alloc, sys_tasks** out, dd_error* error)
{
	const size_t size = config != NULL ? sys_tasks_size(config) : 0;
	uint8_t* block;
	dd_status status;
	if (size == 0 || out == NULL || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the scheduler's block was refused"));
	}
	status = sys_tasks_init(dd_slice_u8_make(block, size), config, out, error);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
	}
	return status;
}

void sys_tasks_stop(sys_tasks* t)
{
	if (t == NULL || t->magic != SYS_TASKS_MAGIC)
	{
		return;
	}

	sys_mutex_lock_exclusive(&t->lock);
	t->stopping = true;
	for (size_t i = 0; i < t->strand_count; ++i)
	{
		t->strands[i]->stopping = true;
	}
	for (sys_queue* q = t->pending; q != NULL;)
	{
		sys_queue* next = q->pending_next;
		queue_retire(q);
		q = next;
	}
	sys_event_set(&t->work);
	strand_finish_ready_stops(t);
	signal_progress(t);
	while (t->pending != NULL)
	{
		sys_queue* q = t->pending;
		while (q != NULL && (q->retired == 0 || q->draining))
		{
			q = q->pending_next;
		}
		if (q != NULL)
		{
			(void)queue_try_drain(t, q);
		}
		else
		{
			wait_for_progress(t);
		}
	}
	sys_mutex_unlock_exclusive(&t->lock);

	sys_thread_join(&t->dispatcher); // the dispatch returns once each serve loop has ended, so no batch is in flight
	sys_pool_stop(&t->pool);

	sys_mutex_lock_exclusive(&t->lock);
	LD_CHECK(t->strand_count == 0);
	t->magic = 0;
	sys_mutex_unlock_exclusive(&t->lock);

	sys_event_destroy(&t->work);
}

void sys_tasks_destroy(sys_tasks* t, const dd_allocator* alloc)
{
	size_t size;
	if (t == NULL)
	{
		return;
	}
	size = t->size;
	sys_tasks_stop(t);
	dd_free(alloc, t, size);
}
