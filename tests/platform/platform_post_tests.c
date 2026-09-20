// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the mailbox's suite: posts from any thread reach their view as UI_EV_POSTED on the loop's thread, in the
// order they were made, with their token, payload and generation; a post wakes a loop that waits; a view no longer
// shown hears nothing; a packed block is handed over whole and given back to the run's allocator whether it was heard
// or not; the mailbox grows while the loop is held up; and what it refuses.

#include "platform_tests.h"

#include <stdio.h>
#include <string.h>

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static bool posts_reach(pt_fixture* f, void* ctx)
{
	return pt_count(f, UI_EV_POSTED) >= *(const uint32_t*)ctx;
}

/* ---- From other threads ----------------------------------------------------------------------------------------- */

typedef struct poster
{
	ui_view* view;
	uint64_t generation;
	uint32_t index;
	uint32_t failures;
	sys_thread thread;
} poster;

static void post_fifty(void* ctx)
{
	poster* p = (poster*)ctx;
	for (uint32_t i = 0; i < 50; ++i)
	{
		char text[32];
		const int n = snprintf(text, sizeof text, "t%u:%u", (unsigned)p->index, (unsigned)i);
		const dd_status status = pf_post(p->view, (uint64_t)p->index * 1000u + i, p->generation,
		                                 dd_view_u8_make((const uint8_t*)text, (size_t)n));
		if (status != DD_OK)
		{
			++p->failures;
		}
	}
}

static void test_posts_from_other_threads_arrive_in_order(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pt_forget(&f);
	poster posters[4];
	for (uint32_t i = 0; i < 4; ++i)
	{
		memset(&posters[i], 0, sizeof posters[i]);
		posters[i].view = &v->view;
		posters[i].generation = v->view.generation;
		posters[i].index = i;
		DD_EXPECT_OK(t, sys_thread_start(&posters[i].thread, post_fifty, &posters[i], NULL));
	}
	for (uint32_t i = 0; i < 4; ++i)
	{
		sys_thread_join(&posters[i].thread);
		DD_EXPECT_EQ_U64(t, 0, posters[i].failures);
	}
	uint32_t all = 200;
	DD_EXPECT(t, pt_pump_until(&f, posts_reach, &all, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 200, pt_count(&f, UI_EV_POSTED));
	/* Each thread's posts in the order it made them, each with its words and the generation it was asked with. */
	uint32_t next[4] = {0, 0, 0, 0};
	uint32_t out_of_order = 0;
	uint32_t wrong = 0;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		const pt_heard* h = &f.heard[i];
		if (h->type != UI_EV_POSTED)
		{
			continue;
		}
		const uint32_t thread = (uint32_t)(h->token / 1000u);
		const uint32_t index = (uint32_t)(h->token % 1000u);
		if (thread >= 4 || index != next[thread])
		{
			++out_of_order;
			continue;
		}
		++next[thread];
		char expected[32];
		(void)snprintf(expected, sizeof expected, "t%u:%u", (unsigned)thread, (unsigned)index);
		if (strcmp(expected, h->text) != 0 || h->generation != v->view.generation || h->window != PT_MAIN)
		{
			++wrong;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, out_of_order);
	DD_EXPECT_EQ_U64(t, 0, wrong);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

typedef struct late_post
{
	ui_view* view;
	sys_thread thread;
} late_post;

static void post_after_a_while(void* ctx)
{
	late_post* p = (late_post*)ctx;
	sys_sleep_ms(80);
	(void)pf_post(p->view, 300, 0, dd_view_u8_make(NULL, 0));
}

static void test_a_post_wakes_a_waiting_loop(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_settle(&f);
	pt_forget(&f);
	late_post p;
	memset(&p, 0, sizeof p);
	p.view = &pt_view_of(&f, PT_MAIN)->view;
	DD_EXPECT_OK(t, sys_thread_start(&p.thread, post_after_a_while, &p, NULL));
	const uint64_t start = sys_monotonic_ns();
	for (int i = 0; i < 10 && pt_count(&f, UI_EV_POSTED) == 0; ++i)
	{
		(void)pf_pump(3000);
	}
	const uint64_t ms = (sys_monotonic_ns() - start) / 1000000u;
	sys_thread_join(&p.thread);
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_POSTED));
	DD_EXPECT(t, ms < 1500);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- What is dropped -------------------------------------------------------------------------------------------- */

static void test_a_post_to_a_view_no_longer_shown_is_dropped(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(320, 200)));
	ui_view* second = &pt_view_of(&f, 2)->view;
	pt_forget(&f);
	DD_EXPECT_OK(t, pf_post(second, 301, 0, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_OK(t, pf_window_close(2));
	pt_pump_for(&f, 50);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_POSTED));
	/* The block was freed with the window: a pointer to it is still safe to post. */
	DD_EXPECT_OK(t, pf_post(second, 302, 0, dd_view_u8_make(NULL, 0)));
	pt_pump_for(&f, 20);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_POSTED));
	DD_EXPECT(t, pf_window_exists(PT_MAIN));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* The generation is the view's to compare: a view shown again since the work was asked hears the old one, and drops
   it. */
static void test_the_generation_is_handed_over(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	const uint64_t asked = v->view.generation;
	DD_EXPECT_OK(t, pt_reshow(&f, PT_MAIN));
	DD_EXPECT(t, v->view.generation > asked);
	pt_forget(&f);
	DD_EXPECT_OK(t, pf_post(&v->view, 7, asked, dd_view_u8_make((const uint8_t*)"stale", 5)));
	DD_EXPECT_OK(t, pf_post(&v->view, 8, v->view.generation, dd_view_u8_make((const uint8_t*)"fresh", 5)));
	uint32_t two = 2;
	DD_EXPECT(t, pt_pump_until(&f, posts_reach, &two, PT_PATIENCE_MS));
	const pt_heard* first = NULL;
	for (uint32_t i = 0; i < f.heard_count && first == NULL; ++i)
	{
		if (f.heard[i].type == UI_EV_POSTED)
		{
			first = &f.heard[i];
		}
	}
	if (DD_EXPECT(t, first != NULL))
	{
		DD_EXPECT_EQ_U64(t, 7, first->token);
		DD_EXPECT_EQ_U64(t, asked, first->generation);
	}
	const pt_heard* last = pt_last(&f, UI_EV_POSTED);
	if (DD_EXPECT(t, last != NULL))
	{
		DD_EXPECT_EQ_U64(t, 8, last->token);
		DD_EXPECT_EQ_U64(t, v->view.generation, last->generation);
		DD_EXPECT_STR(t, "fresh", dd_string_cstr(last->text));
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}
/* Input and posts are handed to the views in the order they came. */
static void test_posts_and_input_keep_their_order(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	ui_view* view = &pt_view_of(&f, PT_MAIN)->view;
	pt_forget(&f);
	DD_EXPECT(t, pt_click(&f, PT_MAIN, PT_ID_BUTTON));
	DD_EXPECT_OK(t, pf_post(view, 310, view->generation, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_OK(t, pf_post(view, 311, view->generation, dd_view_u8_make((const uint8_t*)"with words", 10)));
	uint32_t two = 2;
	DD_EXPECT(t, pt_pump_until(&f, posts_reach, &two, PT_PATIENCE_MS));
	uint32_t order[3] = {0, 0, 0};
	uint32_t n = 0;
	for (uint32_t i = 0; i < f.heard_count && n < 3; ++i)
	{
		if (f.heard[i].type == UI_EV_PRESS)
		{
			order[n++] = 101;
		}
		else if (f.heard[i].type == UI_EV_POSTED)
		{
			order[n++] = (uint32_t)f.heard[i].token;
		}
	}
	DD_EXPECT_EQ_U64(t, 3, n);
	DD_EXPECT_EQ_U64(t, 101, order[0]);
	DD_EXPECT_EQ_U64(t, 310, order[1]);
	DD_EXPECT_EQ_U64(t, 311, order[2]);
	const pt_heard* last = pt_last(&f, UI_EV_POSTED);
	if (DD_EXPECT(t, last != NULL))
	{
		DD_EXPECT_STR(t, "with words", dd_string_cstr(last->text));
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- Blocks handed over whole ----------------------------------------------------------------------------------- */

typedef struct block_check
{
	uint32_t heard;
	uint32_t valid;
	char text[128];
} block_check;

static uint32_t read_the_block(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)window;
	(void)view;
	(void)reply;
	block_check* c = (block_check*)f->user;
	if (e->type == UI_EV_POSTED && e->in.posted.token == 40)
	{
		++c->heard;
		const pf_text_block* block = pf_text_check(e->in.posted.payload);
		if (block != NULL)
		{
			++c->valid;
			const dd_string text = pf_text_string(block);
			(void)snprintf(c->text, sizeof c->text, "%.*s", (int)text.len, (const char*)text.p);
		}
	}
	return UI_DEFAULT;
}

static const pf_text_block* packed_text(const char* text)
{
	dd_pack pack = dd_pack_alloc(pf_allocator());
	const pf_text_block* block = NULL;
	return pf_text_pack(dd_string_cstr(text), &pack, &block) == DD_OK ? block : NULL;
}

static void test_a_block_is_handed_over_whole_and_given_back(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	block_check check;
	memset(&check, 0, sizeof check);
	f.user = &check;
	f.on_event = read_the_block;
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	ui_view* view = &pt_view_of(&f, PT_MAIN)->view;
	const uint64_t live = t->tally.live_count;
	const pf_text_block* block = packed_text("a listing too long to copy into a post's payload, handed over whole");
	if (!DD_EXPECT(t, block != NULL))
	{
		(void)pt_end(&f);
		return;
	}
	DD_EXPECT_OK(t, pf_post_block(view, 40, view->generation, &block->header));
	uint32_t one = 1;
	DD_EXPECT(t, pt_pump_until(&f, posts_reach, &one, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 1, check.heard);
	DD_EXPECT_EQ_U64(t, 1, check.valid);
	DD_EXPECT_STR(t, "a listing too long to copy into a post's payload, handed over whole", dd_string_cstr(check.text));
	/* Given back after the call. */
	DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_block_nobody_hears_is_given_back(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(320, 200)));
	ui_view* second = &pt_view_of(&f, 2)->view;
	DD_EXPECT_OK(t, pf_window_close(2));
	pt_pump_for(&f, 30);
	pt_forget(&f);
	const uint64_t live = t->tally.live_count;
	const pf_text_block* block = packed_text("for a view no longer shown");
	if (DD_EXPECT(t, block != NULL))
	{
		DD_EXPECT_OK(t, pf_post_block(second, 41, 0, &block->header));
	}
	pt_pump_for(&f, 30);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_POSTED));
	DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
	/* One the run's end finds in the mailbox is given back by the end. */
	const pf_text_block* last = packed_text("left in the mailbox");
	if (DD_EXPECT(t, last != NULL))
	{
		DD_EXPECT_OK(t, pf_post_block(&pt_view_of(&f, PT_MAIN)->view, 42, 0, &last->header));
	}
	(void)pt_end(&f);
}
typedef struct owned_tally
{
	uint32_t count;
	uint64_t tokens[4];
	bool on_loop;
} owned_tally;

static void owned_discard(void* ctx, uint64_t token, dd_view_u8 payload)
{
	owned_tally* tally = ctx;
	if (tally->count < 4 && payload.len == 5 && memcmp(payload.p, "owned", 5) == 0)
	{
		tally->tokens[tally->count] = token;
	}
	tally->on_loop = tally->on_loop && pf_is_ui_thread();
	++tally->count;
}

/* An owned post is given back exactly once when no view hears it - a view no longer shown, or the run's end - and not
   at all when its view hears it. */
static void test_an_owned_post_nobody_hears_is_discarded_once(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	owned_tally tally = {.on_loop = true};
	const dd_view_u8 payload = dd_view_u8_make((const uint8_t*)"owned", 5);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(320, 200)));
	ui_view* main_view = &pt_view_of(&f, PT_MAIN)->view;
	ui_view* second = &pt_view_of(&f, 2)->view;
	DD_EXPECT_OK(t, pf_window_close(2));
	pt_pump_for(&f, 30);
	pt_forget(&f);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_post_owned(main_view, 60, 0, payload, NULL, &tally));
	DD_EXPECT_OK(t, pf_post_owned(second, 61, 0, payload, owned_discard, &tally));
	DD_EXPECT_OK(t, pf_post_owned(main_view, 62, main_view->generation, payload, owned_discard, &tally));
	uint32_t one = 1;
	DD_EXPECT(t, pt_pump_until(&f, posts_reach, &one, PT_PATIENCE_MS));
	pt_pump_for(&f, 20);
	DD_EXPECT_EQ_U64(t, 1, tally.count);
	DD_EXPECT_EQ_U64(t, 61, tally.tokens[0]);
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_POSTED));
	/* One the run's end finds in the mailbox is discarded by the end. */
	DD_EXPECT_OK(t, pf_post_owned(main_view, 63, 0, payload, owned_discard, &tally));
	(void)pt_end(&f);
	DD_EXPECT_EQ_U64(t, 2, tally.count);
	DD_EXPECT_EQ_U64(t, 63, tally.tokens[1]);
	DD_EXPECT(t, tally.on_loop);
}

static void test_a_refused_block_stays_the_callers(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	const pf_text_block* block = packed_text("refused");
	if (DD_EXPECT(t, block != NULL))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_post_block(NULL, 1, 0, &block->header));
		dd_block_free(&block->header, pf_allocator());
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_post_block(&pt_view_of(&f, PT_MAIN)->view, 1, 0, NULL));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- What the mailbox holds ------------------------------------------------------------------------------------- */

/* Each post's token is its place in the burst; its payload, the token's bytes and its low byte last. */
typedef struct burst_check
{
	uint32_t heard;
	uint32_t out_of_order;
	uint32_t wrong;
} burst_check;

static uint32_t hear_the_burst(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)window;
	(void)view;
	(void)reply;
	burst_check* c = (burst_check*)f->user;
	if (e->type == UI_EV_POSTED)
	{
		const uint64_t token = e->in.posted.token;
		const dd_view_u8 payload = e->in.posted.payload;
		if (token != c->heard)
		{
			++c->out_of_order;
		}
		uint64_t carried = 0;
		if (payload.len == PF_POST_PAYLOAD)
		{
			memcpy(&carried, payload.p, sizeof carried);
		}
		if (payload.len != 0 &&
		    (payload.len != PF_POST_PAYLOAD || carried != token || payload.p[PF_POST_PAYLOAD - 1] != (uint8_t)token))
		{
			++c->wrong;
		}
		++c->heard;
	}
	return UI_DEFAULT;
}

static bool burst_heard(pt_fixture* f, void* ctx)
{
	return ((const burst_check*)f->user)->heard >= *(const uint32_t*)ctx;
}

static dd_status post_burst_mail(ui_view* view, uint32_t token)
{
	uint8_t payload[PF_POST_PAYLOAD];
	memset(payload, 0x5A, sizeof payload);
	const uint64_t wide = token;
	memcpy(payload, &wide, sizeof wide);
	payload[PF_POST_PAYLOAD - 1] = (uint8_t)token;
	return pf_post(view, token, view->generation, dd_view_u8_make(payload, sizeof payload));
}

static void test_the_mailbox_grows_while_the_loop_is_held_up(dd_test* t)
{
	enum
	{
		/* Far more posts, and payload bytes, than the mailbox starts with room for. */
		BURST = 20000
	};
	pt_fixture f;
	pt_init(&f, t);
	burst_check check;
	memset(&check, 0, sizeof check);
	f.user = &check;
	f.on_event = hear_the_burst;
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	ui_view* view = &pt_view_of(&f, PT_MAIN)->view;
	/* Posted while the loop does not run: none is refused. */
	uint32_t refused = 0;
	for (uint32_t i = 0; i < BURST; ++i)
	{
		if (post_burst_mail(view, i) != DD_OK)
		{
			++refused;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, refused);
	uint32_t all = BURST;
	DD_EXPECT(t, pt_pump_until(&f, burst_heard, &all, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, BURST, check.heard);
	DD_EXPECT_EQ_U64(t, 0, check.out_of_order);
	DD_EXPECT_EQ_U64(t, 0, check.wrong);
	/* Its grown arrays taken by the pass that drained them, the mailbox starts again and takes more. */
	DD_EXPECT_OK(t, post_burst_mail(view, BURST));
	all = BURST + 1;
	DD_EXPECT(t, pt_pump_until(&f, burst_heard, &all, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 0, check.out_of_order);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_mailbox_that_cannot_grow_says_so(dd_test* t)
{
	enum
	{
		/* Bound to reach the first growth long before. */
		ENOUGH = 100000
	};
	pt_fixture f;
	pt_init(&f, t);
	burst_check check;
	memset(&check, 0, sizeof check);
	f.user = &check;
	f.on_event = hear_the_burst;
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	ui_view* view = &pt_view_of(&f, PT_MAIN)->view;
	/* Nothing else allocates while the loop does not run: the allocation refused is the mailbox's growth. */
	dd_tally_refuse_nth(&t->tally, 1);
	uint32_t taken = 0;
	dd_status status = DD_OK;
	while (status == DD_OK && taken < ENOUGH)
	{
		status = pf_post(view, taken, view->generation, dd_view_u8_make(NULL, 0));
		if (status == DD_OK)
		{
			++taken;
		}
	}
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, status);
	DD_EXPECT_EQ_U64(t, 1, t->tally.refused);
	DD_EXPECT(t, taken != 0);
	/* Every post the mailbox took is handed over, in order; then it grows and takes more. */
	DD_EXPECT(t, pt_pump_until(&f, burst_heard, &taken, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, taken, check.heard);
	DD_EXPECT_EQ_U64(t, 0, check.out_of_order);
	DD_EXPECT_OK(t, pf_post(view, taken, view->generation, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_payload_is_copied(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	ui_view* view = &pt_view_of(&f, PT_MAIN)->view;
	pt_forget(&f);
	uint8_t payload[PF_POST_PAYLOAD];
	for (size_t i = 0; i < sizeof payload; ++i)
	{
		payload[i] = (uint8_t)('a' + (i % 26));
	}
	DD_EXPECT_OK(t, pf_post(view, 50, 0, dd_view_u8_make(payload, sizeof payload)));
	/* What the caller does with its bytes afterwards is not what the view hears. */
	memset(payload, 'z', sizeof payload);
	uint32_t one = 1;
	DD_EXPECT(t, pt_pump_until(&f, posts_reach, &one, PT_PATIENCE_MS));
	const pt_heard* h = pt_last(&f, UI_EV_POSTED);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, PF_POST_PAYLOAD, h->text_len);
		DD_EXPECT(t, h->text[0] == 'a' && h->text[25] == 'z' && h->text[26] == 'a');
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static const dd_test_case cases[] = {
	{"from_other_threads", test_posts_from_other_threads_arrive_in_order},
	{"wakes_the_loop", test_a_post_wakes_a_waiting_loop},
	{"view_no_longer_shown", test_a_post_to_a_view_no_longer_shown_is_dropped},
	{"generation_handed_over", test_the_generation_is_handed_over},
	{"order_with_input", test_posts_and_input_keep_their_order},
	{"block_handed_over", test_a_block_is_handed_over_whole_and_given_back},
	{"block_unheard", test_a_block_nobody_hears_is_given_back},
	{"block_refused", test_a_refused_block_stays_the_callers},
	{"owned_unheard_discarded", test_an_owned_post_nobody_hears_is_discarded_once},
	{"mailbox_grows", test_the_mailbox_grows_while_the_loop_is_held_up},
	{"mailbox_cannot_grow", test_a_mailbox_that_cannot_grow_says_so},
	{"payload_copied", test_a_payload_is_copied},
};

const dd_test_suite pt_post_suite = {"platform_post", cases, sizeof cases / sizeof cases[0]};
