// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the packed results sys returns - a folder's listing, the environment and a process's captured output - their
// layouts, and the typed accessors that read them back through the checked block resolvers.

#include "sys_internal.h"

#include <stddef.h>

// Each result begins with its dd_block header, as the first member of its own struct.
typedef struct sys_listing_root
{
	dd_block block;
	dd_span entries; // sys_dir_record
} sys_listing_root;

typedef struct sys_environment_root
{
	dd_block block;
	dd_span vars; // sys_env_var
} sys_environment_root;

typedef struct sys_capture_root
{
	dd_block block;
	dd_ref out;
	dd_ref err;
	uint32_t exit_code;
	uint32_t zero; // padding: zero
} sys_capture_root;

_Static_assert(sizeof(sys_dir_record) == 48, "sys_dir_record must hold no padding");
_Static_assert(sizeof(sys_env_var) == 16, "sys_env_var must hold no padding");
_Static_assert(sizeof(sys_listing_root) == 24, "a listing's root is 24 bytes");
_Static_assert(sizeof(sys_environment_root) == 24, "an environment's root is 24 bytes");
_Static_assert(sizeof(sys_capture_root) == 40, "a capture's root is 40 bytes");

static void sys_layout_listing(dd_packer* p, const void* draft)
{
	const sys_draft_entries* entries = (const sys_draft_entries*)draft;
	const dd_ref root = dd_pack_space(p, sizeof(sys_listing_root), _Alignof(sys_listing_root));
	const dd_span array = dd_pack_array(p, entries->len, sizeof(sys_dir_record), _Alignof(sys_dir_record));
	sys_dir_record* records = (sys_dir_record*)dd_packer_records(p, array);
	sys_listing_root* head;
	for (size_t i = 0; i < entries->len; ++i)
	{
		const dd_ref name = dd_pack_string(p, entries->p[i].name);
		if (records == NULL)
		{
			continue;
		}
		records[i].size = entries->p[i].info.size;
		records[i].created = entries->p[i].info.created;
		records[i].modified = entries->p[i].info.modified;
		records[i].accessed = entries->p[i].info.accessed;
		records[i].name = name;
		records[i].kind = (uint32_t)entries->p[i].info.kind;
		records[i].attributes = entries->p[i].info.attributes;
	}
	head = (sys_listing_root*)dd_packer_at(p, root);
	if (head != NULL)
	{
		head->entries = array;
	}
}

dd_status sys_pack_listing(sys_draft_entries entries, dd_pack* pack, const dd_block** out, dd_error* error)
{
	return sys_pack_result(sys_layout_listing, &entries, SYS_DIR_LIST_MAGIC, SYS_DIR_LIST_VERSION, pack, out, error);
}

static void sys_layout_environment(dd_packer* p, const void* draft)
{
	const sys_draft_vars* vars = (const sys_draft_vars*)draft;
	const dd_ref root = dd_pack_space(p, sizeof(sys_environment_root), _Alignof(sys_environment_root));
	const dd_span array = dd_pack_array(p, vars->len, sizeof(sys_env_var), _Alignof(sys_env_var));
	sys_env_var* records = (sys_env_var*)dd_packer_records(p, array);
	sys_environment_root* head;
	for (size_t i = 0; i < vars->len; ++i)
	{
		const dd_ref name = dd_pack_string(p, vars->p[i].name);
		const dd_ref value = dd_pack_string(p, vars->p[i].value);
		if (records == NULL)
		{
			continue;
		}
		records[i].name = name;
		records[i].value = value;
	}
	head = (sys_environment_root*)dd_packer_at(p, root);
	if (head != NULL)
	{
		head->vars = array;
	}
}

dd_status sys_pack_environment(sys_draft_vars vars, dd_pack* pack, const dd_block** out, dd_error* error)
{
	return sys_pack_result(sys_layout_environment, &vars, SYS_ENVIRONMENT_MAGIC, SYS_ENVIRONMENT_VERSION, pack, out,
	                       error);
}

typedef struct sys_capture_draft
{
	uint32_t exit_code;
	dd_view_u8 out;
	dd_view_u8 err;
} sys_capture_draft;

static void sys_layout_capture(dd_packer* p, const void* draft)
{
	const sys_capture_draft* d = (const sys_capture_draft*)draft;
	const dd_ref root = dd_pack_space(p, sizeof(sys_capture_root), _Alignof(sys_capture_root));
	const dd_ref out = dd_pack_bytes(p, d->out);
	const dd_ref err = dd_pack_bytes(p, d->err);
	sys_capture_root* head = (sys_capture_root*)dd_packer_at(p, root);
	if (head == NULL)
	{
		return;
	}
	head->out = out;
	head->err = err;
	head->exit_code = d->exit_code;
	head->zero = 0;
}

dd_status sys_pack_capture(uint32_t exit_code, dd_view_u8 out, dd_view_u8 err, dd_pack* pack, const dd_block** block,
                           dd_error* error)
{
	sys_capture_draft draft;
	draft.exit_code = exit_code;
	draft.out = out;
	draft.err = err;
	return sys_pack_result(sys_layout_capture, &draft, SYS_CAPTURE_MAGIC, SYS_CAPTURE_VERSION, pack, block, error);
}

const sys_dir_record* sys_dir_list_entries(const dd_block* listing, size_t* count)
{
	const sys_listing_root* root = (const sys_listing_root*)sys_block_root(listing, SYS_DIR_LIST_MAGIC,
	                                                                       SYS_DIR_LIST_VERSION,
	                                                                       sizeof(sys_listing_root));
	*count = 0;
	if (root == NULL)
	{
		return NULL;
	}
	return (const sys_dir_record*)dd_block_array(listing, root->entries, sizeof(sys_dir_record),
	                                             _Alignof(sys_dir_record), count);
}

const sys_env_var* sys_environment_vars(const dd_block* environment, size_t* count)
{
	const sys_environment_root* root = (const sys_environment_root*)sys_block_root(environment, SYS_ENVIRONMENT_MAGIC,
	                                                                               SYS_ENVIRONMENT_VERSION,
	                                                                               sizeof(sys_environment_root));
	*count = 0;
	if (root == NULL)
	{
		return NULL;
	}
	return (const sys_env_var*)dd_block_array(environment, root->vars, sizeof(sys_env_var), _Alignof(sys_env_var),
	                                          count);
}

static const sys_capture_root* sys_capture_root_of(const dd_block* capture)
{
	return (const sys_capture_root*)sys_block_root(capture, SYS_CAPTURE_MAGIC, SYS_CAPTURE_VERSION,
	                                               sizeof(sys_capture_root));
}

uint32_t sys_capture_exit_code(const dd_block* capture)
{
	const sys_capture_root* root = sys_capture_root_of(capture);
	return root != NULL ? root->exit_code : 0;
}

dd_view_u8 sys_capture_out(const dd_block* capture)
{
	const sys_capture_root* root = sys_capture_root_of(capture);
	return root != NULL ? dd_block_bytes(capture, root->out) : dd_view_u8_make(NULL, 0);
}

dd_view_u8 sys_capture_err(const dd_block* capture)
{
	const sys_capture_root* root = sys_capture_root_of(capture);
	return root != NULL ? dd_block_bytes(capture, root->err) : dd_view_u8_make(NULL, 0);
}
