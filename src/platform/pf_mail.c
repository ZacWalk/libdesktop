// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the mailbox. Any thread posts into it - a copy under its lock, the mailbox growing while the loop is held up
// rather than refuse. After events, backend work and agent delivery, the loop takes everything posted and hands
// each item over on its own thread: a post or block to every window's ui, which compares the view it names with those it shows
// (ui_window_post), and what assistive technology asked to the window it named.

#include "pf_internal.h"

#include <string.h>

/* ---- The mailbox ------------------------------------------------------------------------------------------------- */

/* The mailbox's arrays: its posts, and their payloads' and texts' bytes, with the room each has. */
typedef struct mail_arrays
{
	pf_mail* items;
	uint8_t* bytes;
	uint32_t item_cap;
	uint32_t byte_cap;
} mail_arrays;

static void arrays_free(mail_arrays* a)
{
	dd_free(pf_alloc(), a->items, (size_t)a->item_cap * sizeof(pf_mail));
	dd_free(pf_alloc(), a->bytes, a->byte_cap);
	memset(a, 0, sizeof *a);
}

static dd_status arrays_alloc(mail_arrays* a, uint32_t item_cap, uint32_t byte_cap)
{
	memset(a, 0, sizeof *a);
	pf_mail* items = (pf_mail*)dd_alloc(pf_alloc(), (size_t)item_cap * sizeof(pf_mail));
	uint8_t* bytes = (uint8_t*)dd_alloc(pf_alloc(), byte_cap);
	if (items == NULL || bytes == NULL)
	{
		dd_free(pf_alloc(), items, (size_t)item_cap * sizeof(pf_mail));
		dd_free(pf_alloc(), bytes, byte_cap);
		return DD_NO_MEMORY;
	}
	a->items = items;
	a->bytes = bytes;
	a->item_cap = item_cap;
	a->byte_cap = byte_cap;
	return DD_OK;
}

/* Takes the mailbox's arrays and what they hold, leaving it none. Under its lock. */
static mail_arrays take_arrays(pf_mailbox* m)
{
	mail_arrays a;
	a.items = m->items;
	a.bytes = m->bytes;
	a.item_cap = m->item_cap;
	a.byte_cap = m->byte_cap;
	m->items = NULL;
	m->bytes = NULL;
	m->item_cap = 0;
	m->byte_cap = 0;
	m->count = 0;
	m->bytes_used = 0;
	return a;
}

dd_status pf_mailbox_open(void)
{
	pf_mailbox* m = &pf.mailbox;
	mail_arrays first;
	const dd_status status = arrays_alloc(&first, PF_MAILBOX_FIRST, PF_MAILBOX_BYTES);
	if (status != DD_OK)
	{
		return status;
	}
	sys_mutex_lock_exclusive(&m->lock);
	m->items = first.items;
	m->bytes = first.bytes;
	m->item_cap = first.item_cap;
	m->byte_cap = first.byte_cap;
	m->count = 0;
	m->bytes_used = 0;
	m->open = true;
	sys_mutex_unlock_exclusive(&m->lock);
	return DD_OK;
}

void pf_mailbox_close(void)
{
	pf_mailbox* m = &pf.mailbox;
	sys_mutex_lock_exclusive(&m->lock);
	m->open = false;
	const uint32_t count = m->count;
	mail_arrays held = take_arrays(m);
	sys_mutex_unlock_exclusive(&m->lock);
	/* A block posted and not handed over is the platform's to give back. */
	for (uint32_t i = 0; i < count; ++i)
	{
		if (held.items[i].kind == PF_MAIL_BLOCK)
		{
			dd_block_free(held.items[i].block, pf_alloc());
		}
	}
	arrays_free(&held);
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
	uint64_t items = m->item_cap != 0 ? m->item_cap : PF_MAILBOX_FIRST;
	while (items < items_needed)
	{
		items *= 2u;
	}
	uint64_t bytes = m->byte_cap != 0 ? m->byte_cap : PF_MAILBOX_BYTES;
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
static void move_into(pf_mailbox* m, mail_arrays* grown, mail_arrays* spent)
{
	if (m->count != 0)
	{
		memcpy(grown->items, m->items, (size_t)m->count * sizeof(pf_mail));
	}
	if (m->bytes_used != 0)
	{
		memcpy(grown->bytes, m->bytes, m->bytes_used);
	}
	spent->items = m->items;
	spent->bytes = m->bytes;
	spent->item_cap = m->item_cap;
	spent->byte_cap = m->byte_cap;
	m->items = grown->items;
	m->bytes = grown->bytes;
	m->item_cap = grown->item_cap;
	m->byte_cap = grown->byte_cap;
	memset(grown, 0, sizeof *grown);
}

/* Puts a mail and its bytes in the mailbox and wakes the loop. A full mailbox grows rather than refuse a worker's
   result while the loop is held up - a long callback, a native dialog: its larger arrays are made outside the lock,
   which then only copies, and the room looked for again, since other posts and the loop's drain may have come
   between. */
static dd_status mailbox_put(const pf_mail* mail, dd_view_u8 bytes)
{
	pf_mailbox* m = &pf.mailbox;
	mail_arrays grown;
	memset(&grown, 0, sizeof grown);
	dd_status status = DD_OK;
	for (;;)
	{
		mail_arrays spent;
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
			bool fits = mail_fits(m, m->item_cap, m->byte_cap, bytes.len);
			if (!fits && grown.items != NULL && mail_fits(m, grown.item_cap, grown.byte_cap, bytes.len))
			{
				move_into(m, &grown, &spent);
				fits = true;
			}
			if (fits)
			{
				pf_mail* slot = &m->items[m->count];
				*slot = *mail;
				slot->off = m->bytes_used;
				slot->len = (uint32_t)bytes.len;
				if (bytes.len != 0)
				{
					memcpy(m->bytes + m->bytes_used, bytes.p, bytes.len);
				}
				m->bytes_used += (uint32_t)bytes.len;
				++m->count;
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
		arrays_free(&spent);
		if (!grow)
		{
			break;
		}
		arrays_free(&grown);
		status = arrays_alloc(&grown, item_cap, byte_cap);
		if (status != DD_OK)
		{
			break;
		}
	}
	/* Made and not needed: another post grew the mailbox, or the loop drained it, first. */
	arrays_free(&grown);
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
	sys_mutex_lock_exclusive(&pf.mailbox.lock);
	const bool pending = pf.mailbox.count != 0;
	sys_mutex_unlock_exclusive(&pf.mailbox.lock);
	return pending;
}

/* A post or a block for a view: every window's ui is offered it, and the one that shows it hears it. A block is given
   back after, heard or not. */
static void deliver_to_view(const pf_mail* mail, dd_view_u8 payload)
{
	pf_ui_post(mail->view, mail->token, mail->generation, payload);
	if (mail->kind == PF_MAIL_BLOCK)
	{
		dd_block_free(mail->block, pf_alloc());
	}
}
void pf_mailbox_drain(void)
{
	pf_mailbox* m = &pf.mailbox;
	pf_mail* mails = NULL;
	uint8_t* bytes = NULL;
	uint32_t count = 0;
	mail_arrays taken;
	memset(&taken, 0, sizeof taken);

	sys_mutex_lock_exclusive(&m->lock);
	count = m->count;
	if (m->item_cap > PF_MAILBOX_FIRST || m->byte_cap > PF_MAILBOX_BYTES)
	{
		/* Grown for a burst: the pass takes the arrays themselves, not a copy, and gives them back after, so that the
		   next post starts the mailbox small again. */
		taken = take_arrays(m);
		mails = taken.items;
		bytes = taken.bytes;
	}
	else if (count != 0)
	{
		mails = (pf_mail*)dd_arena_array(&pf.pass, count, sizeof(pf_mail), 8);
		bytes = (uint8_t*)dd_arena_alloc_uninit(&pf.pass, m->bytes_used != 0 ? m->bytes_used : 1, 8);
		if (mails != NULL && bytes != NULL)
		{
			memcpy(mails, m->items, (size_t)count * sizeof(pf_mail));
			if (m->bytes_used != 0)
			{
				memcpy(bytes, m->bytes, m->bytes_used);
			}
			m->count = 0;
			m->bytes_used = 0;
		}
		else
		{
			/* The pass's scratch refused: the mail waits for the next pass, which has its memory back. */
			count = 0;
		}
	}
	sys_mutex_unlock_exclusive(&m->lock);

	for (uint32_t i = 0; i < count; ++i)
	{
		const pf_mail* mail = &mails[i];
		const dd_view_u8 payload = dd_view_u8_make(bytes + mail->off, mail->len);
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
	arrays_free(&taken);
}
