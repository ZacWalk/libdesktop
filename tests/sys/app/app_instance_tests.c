// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the single instance - the lock a first instance holds and the names it refuses, the requests a second launch
// passes to the first and the answers it gets, and a receiver's release of its name. The receiver and the sender share one
// process here, so each name is unique to the run and every wait is bounded. A receiver reads each request on a thread of
// its own, so it is given sys's heap, which any thread may use; a sender's scratch is the test's own.

#include "app_tests.h"

enum
{
	INSTANCE_BOUND_MS = 5000,
	INSTANCE_ARGS = 8,
	INSTANCE_ARG_BYTES = 64
};

// What the receiver saw: the requests, and the arguments of the first, under a lock since the receiver's thread writes
// them.
typedef struct instance_received
{
	sys_mutex mutex;
	size_t requests;
	size_t arg_count;
	size_t arg_lens[INSTANCE_ARGS];
	uint8_t args[INSTANCE_ARGS][INSTANCE_ARG_BYTES];
	bool accept;
	const char* slow_word;
	uint32_t answer_after_ms;
} instance_received;

static void instance_received_init(instance_received* r)
{
	memset(r, 0, sizeof *r);
	r->accept = true;
}

static bool instance_record(void* ctx, dd_view_string args)
{
	instance_received* r = (instance_received*)ctx;
	if (r->slow_word != NULL && args.len != 0 && dd_string_eq(args.p[0], dd_string_cstr(r->slow_word)))
	{
		sys_sleep_ms(r->answer_after_ms);
	}
	sys_mutex_lock_exclusive(&r->mutex);
	if (r->requests == 0)
	{
		r->arg_count = args.len;
		for (size_t i = 0; i < args.len && i < INSTANCE_ARGS; ++i)
		{
			const size_t n = args.p[i].len < INSTANCE_ARG_BYTES ? args.p[i].len : INSTANCE_ARG_BYTES;
			if (n != 0)
			{
				memcpy(r->args[i], args.p[i].p, n);
			}
			r->arg_lens[i] = n;
		}
	}
	r->requests += 1;
	sys_mutex_unlock_exclusive(&r->mutex);
	return r->accept;
}

static size_t instance_requests(instance_received* r)
{
	size_t n;
	sys_mutex_lock_exclusive(&r->mutex);
	n = r->requests;
	sys_mutex_unlock_exclusive(&r->mutex);
	return n;
}

static dd_status instance_receive(dd_string name, instance_received* r, sys_instance_receiver* receiver,
                                  dd_error* error)
{
	return sys_instance_receive(name, instance_record, r, sys_heap_allocator(), receiver, error);
}

static sys_instance_reply instance_send(dd_test* t, dd_string name, dd_view_string args, uint32_t timeout_ms)
{
	dd_arena scratch;
	sys_instance_reply reply;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	reply = sys_instance_send(name, args, timeout_ms, &scratch, NULL);
	dd_arena_free(&scratch);
	return reply;
}

// A name unique to the run, once the folder its lock and socket go in is the run's own.
static dd_string instance_name(dd_test* t, const char* what, const dd_slice_u8 storage)
{
	if (!app_instance_folder_prepare(t))
	{
		return dd_string_make(NULL, 0);
	}
	return app_unique(what, storage);
}

static void instance_lock_held_once(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "lock", dd_slice_u8_make(name_text, sizeof name_text));
	sys_instance_lock first;
	sys_instance_lock second;
	sys_instance_lock third;
	bool already = true;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_instance_lock_acquire(name, &first, &already, &error)))
	{
		return;
	}
	DD_EXPECT(t, !already);
	DD_EXPECT(t, first.native != 0);
	// A second holder is told the name is held, without an error, and is given no lock.
	DD_EXPECT_OK(t, sys_instance_lock_acquire(name, &second, &already, &error));
	DD_EXPECT(t, already);
	DD_EXPECT(t, second.native == 0 && second.second == 0);
	sys_instance_unlock(&first);
	DD_EXPECT_OK(t, sys_instance_lock_acquire(name, &third, &already, &error));
	DD_EXPECT(t, !already);
	sys_instance_unlock(&third);
}

static void instance_refuses_names(dd_test* t)
{
	char long_name[130];
	const char* names[6];
	sys_instance_lock lock;
	bool already = false;
	dd_error error;
	memset(&error, 0, sizeof error);
	memset(long_name, 'n', 129);
	long_name[129] = 0;
	names[0] = "";
	names[1] = "a/b";
	names[2] = "a\\b";
	names[3] = "with space";
	names[4] = "tab\tname";
	names[5] = long_name;
	// A name that is empty, has a separator or a space, or is too long is refused.
	for (size_t i = 0; i < 6; ++i)
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 sys_instance_lock_acquire(dd_string_cstr(names[i]), &lock, &already, &error));
	}
}

static void instance_delivers_arguments(dd_test* t)
{
	static const char* const words[] = {"C:\\photos\\\xE6\x9D\xB1\xE4\xBA\xAC.jpg", "two words", "", "last"};
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "send", dd_slice_u8_make(name_text, sizeof name_text));
	instance_received state;
	sys_instance_receiver receiver;
	dd_string args[4];
	const dd_view_string sent = {args, 4};
	bool same = true;
	dd_error error;
	memset(&receiver, 0, sizeof receiver);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	for (size_t i = 0; i < 4; ++i)
	{
		args[i] = dd_string_cstr(words[i]);
	}
	if (!DD_EXPECT_OK(t, instance_receive(name, &state, &receiver, &error)))
	{
		return;
	}
	DD_EXPECT(t, instance_send(t, name, sent, 5000) == SYS_INSTANCE_ACCEPTED);
	sys_instance_receiver_stop(&receiver);
	// The arguments arrive exactly, with a space, Unicode and an empty one.
	DD_EXPECT_EQ_U64(t, 1, state.requests);
	DD_EXPECT_EQ_U64(t, 4, state.arg_count);
	for (size_t i = 0; i < 4 && i < state.arg_count; ++i)
	{
		same = same && dd_string_eq(dd_string_make(state.args[i], state.arg_lens[i]), args[i]);
	}
	DD_EXPECT(t, same);
}

static void instance_empty_request(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "empty", dd_slice_u8_make(name_text, sizeof name_text));
	const dd_view_string nothing = {NULL, 0};
	instance_received state;
	sys_instance_receiver receiver;
	dd_error error;
	memset(&receiver, 0, sizeof receiver);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	if (!DD_EXPECT_OK(t, instance_receive(name, &state, &receiver, &error)))
	{
		return;
	}
	DD_EXPECT(t, instance_send(t, name, nothing, 5000) == SYS_INSTANCE_ACCEPTED);
	sys_instance_receiver_stop(&receiver);
	// It reaches the handler as an empty list.
	DD_EXPECT(t, state.requests == 1 && state.arg_count == 0);
}

static void instance_declined(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "declined", dd_slice_u8_make(name_text, sizeof name_text));
	const dd_string arg = dd_string_cstr("/tmp/a.jpg");
	const dd_view_string sent = {&arg, 1};
	instance_received state;
	sys_instance_receiver receiver;
	dd_error error;
	memset(&receiver, 0, sizeof receiver);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	state.accept = false;
	if (!DD_EXPECT_OK(t, instance_receive(name, &state, &receiver, &error)))
	{
		return;
	}
	DD_EXPECT(t, instance_send(t, name, sent, 5000) == SYS_INSTANCE_DECLINED);
	sys_instance_receiver_stop(&receiver);
	// The handler still saw the request.
	DD_EXPECT_EQ_U64(t, 1, state.requests);
}

static void instance_no_receiver(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "absent", dd_slice_u8_make(name_text, sizeof name_text));
	const dd_view_string nothing = {NULL, 0};
	const uint64_t before = sys_monotonic_ns();
	DD_EXPECT(t, instance_send(t, name, nothing, 5000) == SYS_INSTANCE_NOT_RUNNING);
	// The sender does not wait out its timeout for one.
	DD_EXPECT(t, sys_monotonic_ns() - before < UINT64_C(2000000000));
}

static void instance_second_receiver(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "second", dd_slice_u8_make(name_text, sizeof name_text));
	instance_received state;
	sys_instance_receiver first;
	sys_instance_receiver second;
	dd_error error;
	memset(&first, 0, sizeof first);
	memset(&second, 0, sizeof second);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	if (!DD_EXPECT_OK(t, instance_receive(name, &state, &first, &error)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_EXISTS, instance_receive(name, &state, &second, &error));
	// A receiver needs a handler, and an allocator to read its requests with.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_instance_receive(name, NULL, &state, sys_heap_allocator(), &second, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_instance_receive(name, instance_record, &state, NULL, &second, &error));
	sys_instance_receiver_stop(&second);
	sys_instance_receiver_stop(&first);
}

static void instance_release_on_stop(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "release", dd_slice_u8_make(name_text, sizeof name_text));
	const dd_string arg = dd_string_cstr("after");
	const dd_view_string sent = {&arg, 1};
	instance_received state;
	sys_instance_receiver first;
	sys_instance_receiver again;
	dd_error error;
	memset(&first, 0, sizeof first);
	memset(&again, 0, sizeof again);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	if (!DD_EXPECT_OK(t, instance_receive(name, &state, &first, &error)))
	{
		return;
	}
	sys_instance_receiver_stop(&first);
	if (!DD_EXPECT_OK(t, instance_receive(name, &state, &again, &error)))
	{
		return;
	}
	// The new receiver takes the released name, and answers.
	DD_EXPECT(t, instance_send(t, name, sent, 5000) == SYS_INSTANCE_ACCEPTED);
	sys_instance_receiver_stop(&again);
}

// Lets go of a lock after a moment, as an instance does at the end of its shutdown.
static void instance_unlock_later(void* ctx)
{
	sys_sleep_ms(200);
	sys_instance_unlock((sys_instance_lock*)ctx);
}

static void instance_takes_over(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "handover", dd_slice_u8_make(name_text, sizeof name_text));
	const dd_string arg = dd_string_cstr("over");
	const dd_view_string sent = {&arg, 1};
	instance_received state;
	sys_instance_receiver receiver;
	sys_instance_lock held;
	sys_thread thread;
	bool already = false;
	dd_error error;
	memset(&receiver, 0, sizeof receiver);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	if (!DD_EXPECT_OK(t, sys_instance_lock_acquire(name, &held, &already, &error)) ||
	    !DD_EXPECT_OK(t, sys_thread_start(&thread, instance_unlock_later, &held, &error)))
	{
		sys_instance_unlock(&held);
		return;
	}
	// The lock is held but nothing receives, as while an instance shuts down: the receiver waits for it, and takes over.
	if (DD_EXPECT_OK(t, instance_receive(name, &state, &receiver, &error)))
	{
		DD_EXPECT(t, instance_send(t, name, sent, 5000) == SYS_INSTANCE_ACCEPTED);
		sys_instance_receiver_stop(&receiver);
	}
	sys_thread_join(&thread);
}

static void instance_too_many_arguments(dd_test* t)
{
	enum
	{
		MANY = 257
	};
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "many", dd_slice_u8_make(name_text, sizeof name_text));
	dd_string* many = (dd_string*)dd_alloc(t->alloc, MANY * sizeof(dd_string));
	instance_received state;
	sys_instance_receiver receiver;
	dd_error error;
	memset(&receiver, 0, sizeof receiver);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	if (!DD_EXPECT(t, many != NULL) || !DD_EXPECT_OK(t, instance_receive(name, &state, &receiver, &error)))
	{
		dd_free(t->alloc, many, MANY * sizeof(dd_string));
		return;
	}
	for (size_t i = 0; i < MANY; ++i)
	{
		many[i] = dd_string_cstr("x");
	}
	{
		const dd_view_string sent = {many, MANY};
		DD_EXPECT(t, instance_send(t, name, sent, 5000) == SYS_INSTANCE_FAILED);
	}
	sys_instance_receiver_stop(&receiver);
	// It never reaches the application.
	DD_EXPECT_EQ_U64(t, 0, state.requests);
	dd_free(t->alloc, many, MANY * sizeof(dd_string));
}

typedef struct instance_warm
{
	dd_test* t;
	dd_string name;
} instance_warm;

static bool instance_answers_warm(void* ctx)
{
	const instance_warm* warm = (const instance_warm*)ctx;
	const dd_string arg = dd_string_cstr("warm");
	const dd_view_string sent = {&arg, 1};
	return instance_send(warm->t, warm->name, sent, 200) == SYS_INSTANCE_ACCEPTED;
}

static void instance_answer_after_timeout(dd_test* t)
{
	uint8_t name_text[128];
	const dd_string name = instance_name(t, "slow", dd_slice_u8_make(name_text, sizeof name_text));
	const dd_string arg = dd_string_cstr("slow");
	const dd_view_string sent = {&arg, 1};
	instance_received state;
	sys_instance_receiver receiver;
	instance_warm warm;
	uint64_t before;
	dd_error error;
	memset(&receiver, 0, sizeof receiver);
	memset(&error, 0, sizeof error);
	instance_received_init(&state);
	state.slow_word = "slow";
	state.answer_after_ms = 1500;
	if (!DD_EXPECT_OK(t, instance_receive(name, &state, &receiver, &error)))
	{
		return;
	}
	// The receiver listens on a thread of its own: the test waits, bounded, until a quick request is answered, so the
	// timed request below measures only the wait for the answer.
	warm.t = t;
	warm.name = name;
	DD_EXPECT(t, app_wait_for(instance_answers_warm, &warm, INSTANCE_BOUND_MS));
	before = sys_monotonic_ns();
	// A sender waits at most its timeout for the answer, and reports it timed out, without waiting for the receiver.
	DD_EXPECT(t, instance_send(t, name, sent, 200) == SYS_INSTANCE_TIMED_OUT);
	DD_EXPECT(t, sys_monotonic_ns() - before < UINT64_C(1200000000));
	sys_instance_receiver_stop(&receiver);
	(void)instance_requests(&state);
}

static const dd_test_case instance_cases[] = {
	{"lock_held_once", instance_lock_held_once},
	{"refuses_names", instance_refuses_names},
	{"delivers_arguments", instance_delivers_arguments},
	{"empty_request", instance_empty_request},
	{"declined", instance_declined},
	{"no_receiver", instance_no_receiver},
	{"second_receiver", instance_second_receiver},
	{"release_on_stop", instance_release_on_stop},
	{"takes_over", instance_takes_over},
	{"too_many_arguments", instance_too_many_arguments},
	{"answer_after_timeout", instance_answer_after_timeout},
};

const dd_test_suite app_instance_suite = {"instance", instance_cases, sizeof instance_cases / sizeof instance_cases[0]};
