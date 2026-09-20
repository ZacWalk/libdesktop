// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the mailbox. Any thread posts into it - a copy under its lock, the mailbox growing while the loop is held up
// rather than refuse. After events, backend work and agent delivery, the loop takes everything posted and hands
// each item over on its own thread: a post or block to the windows' ui until the one that shows the view it names hears
// it (ui_window_post) - an owned post no window heard to its discard - and what assistive technology asked to the window
// it named.

#include "pf_internal.h"

#include <string.h>

/* The mailbox: outside the run's state, which each run's end clears, so that its lock is never cleared under a thread
   that holds or waits for it. */
static pf_mailbox mailbox;

/* ---- The mailbox ------------------------------------------------------------------------------------------------- */

static void arrays_free(const dd_allocator* alloc, pf_mail_buf* a)
{
	if (alloc != NULL && alloc->free != NULL)
	{
		dd_free(alloc, a->items, (size_t)a->item_cap * sizeof(pf_mail));
		dd_free(alloc, a->bytes, a->byte_cap);
	}
	memset(a, 0, sizeof *a);
}

static dd_status arrays_alloc(const dd_allocator* alloc, pf_mail_buf* a, uint32_t item_cap, uint32_t byte_cap)
{
	memset(a, 0, sizeof *a);
	pf_mail* items = (pf_mail*)dd_alloc(alloc, (size_t)item_cap * sizeof(pf_mail));
	uint8_t* bytes = (uint8_t*)dd_alloc(alloc, byte_cap);
	if (items == NULL || bytes == NULL)
	{
		dd_free(alloc, items, (size_t)item_cap * sizeof(pf_mail));
		dd_free(alloc, bytes, byte_cap);
		return DD_NO_MEMORY;
	}
	a->items = items;
	a->bytes = bytes;
	a->item_cap = item_cap;
	a->byte_cap = byte_cap;
	return DD_OK;
}

dd_status pf_mailbox_open(void)
{
	pf_mailbox* m = &mailbox;
	const dd_allocator alloc = *pf_alloc();
	pf_mail_buf first;
	pf_mail_buf second;
	dd_status status = arrays_alloc(&alloc, &first, PF_MAILBOX_FIRST, PF_MAILBOX_BYTES);
	if (status != DD_OK)
	{
		return status;
	}
	status = arrays_alloc(&alloc, &second, PF_MAILBOX_FIRST, PF_MAILBOX_BYTES);
	if (status != DD_OK)
	{
		arrays_free(&alloc, &first);
		return status;
	}
	sys_mutex_lock_exclusive(&m->lock);
	m->alloc = alloc;
	m->active = first;
	m->spare = second;
	m->count = 0;
	m->bytes_used = 0;
	sys_atomic_store_u32(&m->pending, 0);
	m->open = true;
	sys_mutex_unlock_exclusive(&m->lock);
	return DD_OK;
}

/* An owned post its view did not hear: what the payload owns is given back, by the application's discard. */
static void discard_mail(const pf_mail* mail, dd_view_u8 payload)
{
	if (mail->kind == PF_MAIL_POST && mail->discard != NULL)
	{
		pf_busy_enter();
		mail->discard(mail->discard_ctx, mail->token, payload);
		pf_busy_leave();
	}
}

void pf_mailbox_close(void)
{
	pf_mailbox* m = &mailbox;
	sys_mutex_lock_exclusive(&m->lock);
	m->open = false;
	const dd_allocator alloc = m->alloc;
	const uint32_t count = m->count;
	pf_mail_buf active = m->active;
	pf_mail_buf spare = m->spare;
	memset(&m->active, 0, sizeof m->active);
	memset(&m->spare, 0, sizeof m->spare);
	m->count = 0;
	m->bytes_used = 0;
	sys_atomic_store_u32(&m->pending, 0);
	memset(&m->alloc, 0, sizeof m->alloc);
	sys_mutex_unlock_exclusive(&m->lock);
	/* What was posted and not handed over is the platform's to give back: a block to the run's allocator, an owned
	   post's payload to its discard. Posts made meanwhile are refused: the mailbox is closed. */
	for (uint32_t i = 0; i < count; ++i)
	{
		const pf_mail* mail = &active.items[i];
		if (mail->kind == PF_MAIL_BLOCK)
		{
			dd_block_free(mail->block, &alloc);
		}
		else
		{
			discard_mail(mail, dd_view_u8_make(active.bytes + mail->off, mail->len));
		}
	}
	arrays_free(&alloc, &active);
	arrays_free(&alloc, &spare);
}

/* Whether arrays with this room take one more mail of len bytes after what the mailbox holds. */
static bool mail_fits(const pf_mailbox* m, uint32_t item_cap, uint32_t byte_cap, size_t len)
{
	return m->count < item_cap && m->bytes_used <= byte_cap && len <= (size_t)(byte_cap - m->bytes_used);
}

/* The room the mailbox needs for one more mail of len bytes, each doubled from what it has; false past the most it may
   hold. */
static bool room_needed(const pf_mailbox* m, size_t len, uint32_t* item_cap, uint32_t* byte_cap)
{
	const uint64_t items_needed = (uint64_t)m->count + 1u;
	const uint64_t bytes_needed = (uint64_t)m->bytes_used + (uint64_t)len;
	if (items_needed > PF_MAILBOX_MAX || bytes_needed > PF_MAILBOX_MAX_BYTES)
	{
		return false;
	}
	uint64_t items = m->active.item_cap != 0 ? m->active.item_cap : PF_MAILBOX_FIRST;
	while (items < items_needed)
	{
		items *= 2u;
	}
	uint64_t bytes = m->active.byte_cap != 0 ? m->active.byte_cap : PF_MAILBOX_BYTES;
	while (bytes < bytes_needed)
	{
		bytes *= 2u;
	}
	*item_cap = (uint32_t)(items < PF_MAILBOX_MAX ? items : PF_MAILBOX_MAX);
	*byte_cap = (uint32_t)(bytes < PF_MAILBOX_MAX_BYTES ? bytes : PF_MAILBOX_MAX_BYTES);
	return true;
}

/* Moves what the mailbox holds into larger arrays and makes them its own; the arrays it had go to spent. Under its
   lock. */
static void move_into(pf_mailbox* m, pf_mail_buf* grown, pf_mail_buf* spent)
{
	if (m->count != 0)
	{
		memcpy(grown->items, m->active.items, (size_t)m->count * sizeof(pf_mail));
	}
	if (m->bytes_used != 0)
	{
		memcpy(grown->bytes, m->active.bytes, m->bytes_used);
	}
	*spent = m->active;
	m->active = *grown;
	memset(grown, 0, sizeof *grown);
}

/* Puts a mail and its bytes in the mailbox and wakes the loop. A full mailbox grows rather than refuse a worker's
   result while the loop is held up - a long callback, a native dialog: its larger arrays are made outside the lock,
   which then only copies, and the room looked for again, since other posts and the loop's drain may have come
   between. */
static dd_status mailbox_put(const pf_mail* mail, dd_view_u8 bytes)
{
	pf_mailbox* m = &mailbox;
	pf_mail_buf grown;
	memset(&grown, 0, sizeof grown);
	dd_allocator alloc;
	memset(&alloc, 0, sizeof alloc);
	dd_status status = DD_OK;
	for (;;)
	{
		pf_mail_buf spent;
		memset(&spent, 0, sizeof spent);
		uint32_t item_cap = 0;
		uint32_t byte_cap = 0;
		bool grow = false;
		sys_mutex_lock_exclusive(&m->lock);
		if (!m->open)
		{
			status = DD_NOT_FOUND;
		}
		else
		{
			alloc = m->alloc;
			bool fits = mail_fits(m, m->active.item_cap, m->active.byte_cap, bytes.len);
			if (!fits && grown.items != NULL && mail_fits(m, grown.item_cap, grown.byte_cap, bytes.len))
			{
				move_into(m, &grown, &spent);
				fits = true;
			}
			if (fits)
			{
				pf_mail* slot = &m->active.items[m->count];
				*slot = *mail;
				slot->off = m->bytes_used;
				slot->len = (uint32_t)bytes.len;
				if (bytes.len != 0)
				{
					memcpy(m->active.bytes + m->bytes_used, bytes.p, bytes.len);
				}
				m->bytes_used += (uint32_t)bytes.len;
				++m->count;
				sys_atomic_store_u32(&m->pending, m->count);
			}
			else if (room_needed(m, bytes.len, &item_cap, &byte_cap))
			{
				grow = true;
			}
			else
			{
				status = DD_LIMIT;
			}
		}
		sys_mutex_unlock_exclusive(&m->lock);
		arrays_free(&alloc, &spent);
		if (!grow)
		{
			break;
		}
		arrays_free(&alloc, &grown);
		status = arrays_alloc(&alloc, &grown, item_cap, byte_cap);
		if (status != DD_OK)
		{
			break;
		}
	}
	/* Made and not needed: another post grew the mailbox, or the loop drained it, first. */
	arrays_free(&alloc, &grown);
	if (status == DD_OK)
	{
		pf_native_wake();
	}
	return status;
}

dd_status pf_post(struct ui_view* view, uint64_t token, uint64_t generation, dd_view_u8 payload)
{
	if (view == NULL || payload.len > PF_POST_PAYLOAD || (payload.len != 0 && payload.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_mail mail;
	memset(&mail, 0, sizeof mail);
	mail.kind = PF_MAIL_POST;
	mail.view = view;
	mail.token = token;
	mail.generation = generation;
	return mailbox_put(&mail, payload);
}

dd_status pf_post_owned(struct ui_view* view, uint64_t token, uint64_t generation, dd_view_u8 payload,
                        pf_post_discard_fn* discard, void* ctx)
{
	if (view == NULL || discard == NULL || payload.len > PF_POST_PAYLOAD || (payload.len != 0 && payload.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_mail mail;
	memset(&mail, 0, sizeof mail);
	mail.kind = PF_MAIL_POST;
	mail.view = view;
	mail.discard = discard;
	mail.discard_ctx = ctx;
	mail.token = token;
	mail.generation = generation;
	return mailbox_put(&mail, payload);
}

dd_status pf_post_block(struct ui_view* view, uint64_t token, uint64_t generation, const dd_block* block)
{
	if (view == NULL || block == NULL || block->size < sizeof(dd_block))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_mail mail;
	memset(&mail, 0, sizeof mail);
	mail.kind = PF_MAIL_BLOCK;
	mail.view = view;
	mail.block = block;
	mail.token = token;
	mail.generation = generation;
	return mailbox_put(&mail, dd_view_u8_make(NULL, 0));
}

dd_status pf_access_post(uint64_t window, const ui_action* action)
{
	if (window == PF_NO_WINDOW || action == NULL || action->kind < UI_DO_PRESS || action->kind > UI_DO_CONTEXT ||
	    (action->text.len != 0 && action->text.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	const dd_string text = action->text;
	size_t len = text.len < PF_ACCESS_TEXT_MAX ? text.len : PF_ACCESS_TEXT_MAX;
	/* Never in the middle of a UTF-8 sequence: back over its continuation bytes. */
	while (len < text.len && len > 0 && (text.p[len] & 0xC0u) == 0x80u)
	{
		--len;
	}
	pf_mail mail;
	memset(&mail, 0, sizeof mail);
	mail.kind = PF_MAIL_ACCESS;
	mail.window = window;
	mail.action = *action;
	mail.action.text = dd_string_make(NULL, 0);
	return mailbox_put(&mail, dd_view_u8_make(text.p, len));
}

bool pf_mailbox_pending(void)
{
	/* Read without the lock: a post that lands just after is followed by its own wake. */
	return sys_atomic_load_u32(&mailbox.pending) != 0;
}

/* A post or a block for a view: the windows' ui are offered it until one shows it. A block is given back after, heard
   or not; an owned post that no window heard is given to its discard. */
static void deliver_to_view(const pf_mail* mail, dd_view_u8 payload)
{
	const bool heard = pf_ui_post(mail->view, mail->token, mail->generation, payload);
	if (mail->kind == PF_MAIL_BLOCK)
	{
		dd_block_free(mail->block, pf_alloc());
	}
	else if (!heard)
	{
		discard_mail(mail, payload);
	}
}

void pf_mailbox_drain(void)
{
	pf_mailbox* m = &mailbox;
	pf_mail_buf drained;
	memset(&drained, 0, sizeof drained);
	dd_allocator alloc;
	memset(&alloc, 0, sizeof alloc);

	/* O(1) pointer swap under m->lock: zero allocations and zero copies while holding the lock. */
	sys_mutex_lock_exclusive(&m->lock);
	const uint32_t count = m->count;
	if (count != 0)
	{
		alloc = m->alloc;
		drained = m->active;
		m->active = m->spare;
		memset(&m->spare, 0, sizeof m->spare);
		m->count = 0;
		m->bytes_used = 0;
		sys_atomic_store_u32(&m->pending, 0);
	}
	sys_mutex_unlock_exclusive(&m->lock);
	if (count == 0)
	{
		return;
	}

	for (uint32_t i = 0; i < count; ++i)
	{
		const pf_mail* mail = &drained.items[i];
		const dd_view_u8 payload = dd_view_u8_make(drained.bytes + mail->off, mail->len);
		switch ((pf_mail_kind)mail->kind)
		{
		case PF_MAIL_POST: deliver_to_view(mail, payload); break;
		case PF_MAIL_BLOCK:
			deliver_to_view(mail, dd_view_u8_make((const uint8_t*)mail->block, mail->block->size));
			break;
		case PF_MAIL_ACCESS:
		{
			pf_window* w = pf_window_find(mail->window);
			if (w != NULL && !w->closing && w->ui != NULL)
			{
				ui_action action = mail->action;
				action.text = dd_string_of_bytes(payload);
				pf_ui_act(w, &action);
			}
			break;
		}
		}
	}

	/* If this buffer grew for a burst, release it and keep a small spare instead. */
	if (drained.item_cap > PF_MAILBOX_FIRST || drained.byte_cap > PF_MAILBOX_BYTES)
	{
		arrays_free(&alloc, &drained);
		(void)arrays_alloc(&alloc, &drained, PF_MAILBOX_FIRST, PF_MAILBOX_BYTES);
	}
	sys_mutex_lock_exclusive(&m->lock);
	if (m->open && m->spare.items == NULL && drained.items != NULL)
	{
		m->spare = drained;
		memset(&drained, 0, sizeof drained);
	}
	sys_mutex_unlock_exclusive(&m->lock);
	arrays_free(&alloc, &drained);
}
