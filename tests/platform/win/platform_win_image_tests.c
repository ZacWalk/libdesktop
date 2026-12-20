// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the image service answers on Windows through COM and WIC: a TIFF turned upright by its orientation, a
// compound document's metafile preview rendered - reduced, bounded, cancelled - the codecs' apartments balanced for a
// caller in any apartment, a GIF's first frame, and the extensions WIC's codecs list, bare.

#define COBJMACROS

#include "platform_win.h"

#include "platform_image_fixtures.h"

#include <objbase.h>
#include <ole2.h>
#include <propidl.h>
#include <string.h>

static const pf_image_block* load_with(dd_test* t, dd_view_u8 data, const pf_image_options* options, bool compound)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_image_block* image = NULL;
	const dd_status status = compound ? pf_image_load_compound_preview(data, options, &pack, &scratch, &image)
	                                  : pf_image_load_memory(data, options, &pack, &scratch, &image);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, status))
	{
		return NULL;
	}
	return image;
}

static void release(dd_test* t, const pf_image_block* image)
{
	if (image != NULL)
	{
		dd_block_free(&image->header, t->alloc);
	}
}

static uint32_t pixel_at(const dd_image_view* v, int32_t x, int32_t y)
{
	const uint8_t* p = v->pixels + (ptrdiff_t)y * v->stride + (ptrdiff_t)x * 4;
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | (uint32_t)p[0];
}

static bool sized(const pf_image_block* image, uint32_t width, uint32_t height)
{
	return image != NULL && pf_image_success(image) && image->width == width && image->height == height;
}

/* ---- TIFF ------------------------------------------------------------------------------------------------------- */

static void test_a_tiff_is_turned_upright_by_its_orientation(dd_test* t)
{
	for (uint16_t orientation = 1; orientation <= 8; ++orientation)
	{
		uint8_t bytes[FIXTURE_TIFF_BYTES];
		const dd_view_u8 tiff = fixture_tiff_with_orientation(orientation, bytes);
		const pf_image_block* stored = load_with(t, tiff, NULL, false);
		DD_EXPECT(t, sized(stored, 2, 3));
		DD_EXPECT_EQ_U64(t, orientation, stored != NULL ? stored->stored_orientation : 0);
		release(t, stored);

		pf_image_options upright;
		memset(&upright, 0, sizeof upright);
		upright.apply_orientation = true;
		const pf_image_block* turned = load_with(t, tiff, &upright, false);
		const bool sideways = orientation >= 5;
		const int32_t columns = sideways ? 3 : 2;
		DD_EXPECT(t, sized(turned, (uint32_t)columns, sideways ? 2u : 3u));
		if (turned != NULL && pf_image_success(turned))
		{
			DD_EXPECT_EQ_U64(t, 1, turned->stored_orientation);
			const dd_image_view view = pf_image_view(turned);
			uint32_t wrong = 0;
			for (int32_t i = 0; i < 6; ++i)
			{
				const uint32_t expected = fixture_tiff_colors[fixture_upright_blocks[orientation - 1][i]];
				if (pixel_at(&view, i % columns, i / columns) != expected)
				{
					++wrong;
				}
			}
			DD_EXPECT_EQ_U64(t, 0, wrong);
		}
		release(t, turned);
	}
}

/* ---- A compound document's preview ------------------------------------------------------------------------------ */

/* Releases the COM object, where there is one: every interface begins with IUnknown's. */
static void com_release(void* object)
{
	if (object != NULL)
	{
		IUnknown* unknown = object;
		(void)IUnknown_Release(unknown);
	}
}

/* The metafile thumbnail a compound document carries, a 640 by 480 black metafile, in the test's allocator: its
   clipboard format, then the metafile's bits. Empty where GDI cannot make one. */
static dd_slice_u8 thumbnail_fixture(dd_test* t)
{
	dd_slice_u8 out = {NULL, 0};
	const HDC dc = CreateMetaFileW(NULL);
	if (dc == NULL)
	{
		return out;
	}
	RECT rectangle = {0, 0, 640, 480};
	(void)FillRect(dc, &rectangle, (HBRUSH)GetStockObject(BLACK_BRUSH));
	const HMETAFILE metafile = CloseMetaFile(dc);
	if (metafile == NULL)
	{
		return out;
	}
	const UINT metafile_size = GetMetaFileBitsEx(metafile, 0, NULL);
	const size_t size = 12 + (size_t)metafile_size;
	uint8_t* thumbnail = (uint8_t*)dd_alloc(t->alloc, size);
	const UINT copied = thumbnail != NULL ? GetMetaFileBitsEx(metafile, metafile_size, thumbnail + 12) : 0;
	(void)DeleteMetaFile(metafile);
	if (thumbnail == NULL)
	{
		return out;
	}
	if (copied != metafile_size)
	{
		dd_free(t->alloc, thumbnail, size);
		return out;
	}
	memset(thumbnail, 0, 12);
	const DWORD format = CF_METAFILEPICT;
	memcpy(thumbnail, &format, sizeof format);
	out.p = thumbnail;
	out.len = size;
	return out;
}

/* The thumbnail written as PIDSI_THUMBNAIL in the summary-information property set of a docfile on the lock bytes. */
static bool write_thumbnail(ILockBytes* bytes, const dd_slice_u8 thumbnail)
{
	IStorage* storage = NULL;
	IPropertySetStorage* sets = NULL;
	IPropertyStorage* properties = NULL;
	bool written = false;
	if (SUCCEEDED(
			StgCreateDocfileOnILockBytes(bytes, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &storage)) &&
	    SUCCEEDED(IStorage_QueryInterface(storage, &IID_IPropertySetStorage, (void**)&sets)) &&
	    SUCCEEDED(IPropertySetStorage_Create(sets, &FMTID_SummaryInformation, NULL, PROPSETFLAG_DEFAULT,
	                                         STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, &properties)))
	{
		CLIPDATA clip;
		clip.cbSize = (ULONG)(thumbnail.len + sizeof(LONG));
		clip.ulClipFmt = -1;
		clip.pClipData = thumbnail.p;
		PROPVARIANT value;
		PropVariantInit(&value);
		value.vt = VT_CF;
		value.pclipdata = &clip;
		PROPSPEC spec;
		memset(&spec, 0, sizeof spec);
		spec.ulKind = PRSPEC_PROPID;
		spec.propid = PIDSI_THUMBNAIL;
		written = SUCCEEDED(IPropertyStorage_WriteMultiple(properties, 1, &spec, &value, PID_FIRST_USABLE)) &&
		          SUCCEEDED(IPropertyStorage_Commit(properties, STGC_DEFAULT)) &&
		          SUCCEEDED(IStorage_Commit(storage, STGC_DEFAULT));
	}
	com_release(properties);
	com_release(sets);
	com_release(storage);
	return written;
}

/* What the lock bytes hold, copied into the test's allocator; empty where it cannot be read. */
static dd_slice_u8 copy_lock_bytes(dd_test* t, ILockBytes* bytes)
{
	dd_slice_u8 out = {NULL, 0};
	STATSTG stat;
	memset(&stat, 0, sizeof stat);
	HGLOBAL memory = NULL;
	if (FAILED(ILockBytes_Stat(bytes, &stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > 64u * 1024u * 1024u ||
	    FAILED(GetHGlobalFromILockBytes(bytes, &memory)))
	{
		return out;
	}
	const uint8_t* input = (const uint8_t*)GlobalLock(memory);
	if (input == NULL)
	{
		return out;
	}
	const size_t length = (size_t)stat.cbSize.QuadPart;
	uint8_t* copy = (uint8_t*)dd_alloc(t->alloc, length);
	if (copy != NULL)
	{
		memcpy(copy, input, length);
		out.p = copy;
		out.len = length;
	}
	(void)GlobalUnlock(memory);
	return out;
}

/* A compound document whose OLE thumbnail is the metafile above, as a compound document carries one: its bytes in
   memory from the test's allocator, or none. */
static dd_slice_u8 compound_fixture(dd_test* t)
{
	dd_slice_u8 result = {NULL, 0};
	ILockBytes* bytes = NULL;
	const dd_slice_u8 thumbnail = thumbnail_fixture(t);
	if (thumbnail.p != NULL && SUCCEEDED(CreateILockBytesOnHGlobal(NULL, TRUE, &bytes)) &&
	    write_thumbnail(bytes, thumbnail))
	{
		result = copy_lock_bytes(t, bytes);
	}
	com_release(bytes);
	if (thumbnail.p != NULL)
	{
		dd_free(t->alloc, thumbnail.p, thumbnail.len);
	}
	return result;
}

static bool cancel_now(void* ctx)
{
	(void)ctx;
	return true;
}

static void test_a_compound_documents_preview_is_rendered(dd_test* t)
{
	const HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	DD_EXPECT(t, SUCCEEDED(com) || com == RPC_E_CHANGED_MODE);
	const dd_slice_u8 fixture = compound_fixture(t);
	if (DD_EXPECT(t, fixture.p != NULL))
	{
		const dd_view_u8 bytes = dd_slice_u8_view(fixture);
		const pf_image_block* decoded = load_with(t, bytes, NULL, true);
		DD_EXPECT(t, sized(decoded, 640, 480));
		DD_EXPECT_EQ_U64(t, 640, decoded != NULL ? decoded->source_width : 0);
		DD_EXPECT_EQ_U64(t, 480, decoded != NULL ? decoded->source_height : 0);
		release(t, decoded);

		pf_image_options limited;
		memset(&limited, 0, sizeof limited);
		limited.max_decoded_bytes = 640u * 480u * 4u - 1u;
		const pf_image_block* refused = load_with(t, bytes, &limited, true);
		DD_EXPECT_EQ_U64(t, PF_IMAGE_TOO_LARGE, refused != NULL ? pf_image_failure(refused) : PF_IMAGE_NONE);
		release(t, refused);

		pf_image_options thumbnail;
		memset(&thumbnail, 0, sizeof thumbnail);
		thumbnail.target_width = 64;
		thumbnail.target_height = 64;
		thumbnail.thumbnail = true;
		const pf_image_block* thumb = load_with(t, bytes, &thumbnail, true);
		DD_EXPECT(t, sized(thumb, 64, 48));
		release(t, thumb);

		pf_image_options stopped;
		memset(&stopped, 0, sizeof stopped);
		stopped.cancelled = cancel_now;
		const pf_image_block* cancelled = load_with(t, bytes, &stopped, true);
		DD_EXPECT_EQ_U64(t, PF_IMAGE_CANCELLED, cancelled != NULL ? pf_image_failure(cancelled) : PF_IMAGE_NONE);
		release(t, cancelled);
		dd_free(t->alloc, fixture.p, fixture.len);
	}
	const pf_image_block* empty = load_with(t, dd_view_u8_make(NULL, 0), NULL, true);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_INVALID_DATA, empty != NULL ? pf_image_failure(empty) : PF_IMAGE_NONE);
	release(t, empty);
	if (SUCCEEDED(com))
	{
		CoUninitialize();
	}
}

/* ---- The codecs' apartments ------------------------------------------------------------------------------------- */

/* The apartment a thread joins before its load. COINIT_MULTITHREADED is 0, so none is said apart from it. */
typedef enum apartment
{
	APARTMENT_NONE,
	APARTMENT_SINGLE,
	APARTMENT_MULTI
} apartment;

/* A load on a thread of its own, in an apartment it joined first - or in none - and what COM says of the thread
   after. */
typedef struct apartment_job
{
	dd_test* t;
	apartment joins;
	bool loaded;
	bool joined;   /* the thread is in an apartment it joined, after the load */
	bool implicit; /* the thread is in the process's implicit MTA, which a thread that joined none may be */
} apartment_job;

static HRESULT apartment_join(apartment joins)
{
	switch (joins)
	{
	case APARTMENT_NONE: return E_FAIL;
	case APARTMENT_SINGLE: return CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	case APARTMENT_MULTI: return CoInitializeEx(NULL, COINIT_MULTITHREADED);
	}
	return E_FAIL;
}

static void apartment_thread(void* ctx)
{
	apartment_job* job = (apartment_job*)ctx;
	const HRESULT com = apartment_join(job->joins);
	uint8_t bytes[FIXTURE_TIFF_BYTES];
	const pf_image_block* image = load_with(job->t, fixture_tiff_with_orientation(1, bytes), NULL, false);
	job->loaded = image != NULL && pf_image_success(image);
	release(job->t, image);
	APTTYPE type;
	APTTYPEQUALIFIER qualifier;
	const HRESULT found = CoGetApartmentType(&type, &qualifier);
	job->joined = SUCCEEDED(found) && qualifier != APTTYPEQUALIFIER_IMPLICIT_MTA;
	job->implicit = SUCCEEDED(found) && qualifier == APTTYPEQUALIFIER_IMPLICIT_MTA;
	if (SUCCEEDED(com))
	{
		CoUninitialize();
	}
}

static apartment_job run_in(dd_test* t, apartment joins)
{
	apartment_job job;
	memset(&job, 0, sizeof job);
	job.t = t;
	job.joins = joins;
	sys_thread thread;
	memset(&thread, 0, sizeof thread);
	if (DD_EXPECT_OK(t, sys_thread_start(&thread, apartment_thread, &job, NULL)))
	{
		sys_thread_join(&thread);
	}
	return job;
}

/* The image service runs on whatever thread asks, in whichever apartment it is: a thread that joined none it leaves in
   none, and a thread in a single-threaded or a multithreaded apartment it leaves as it found it. The caller is blocked
   in the join while the thread uses the test's allocator. */
static void test_the_codecs_apartments_are_balanced(dd_test* t)
{
	const apartment_job fresh = run_in(t, APARTMENT_NONE);
	DD_EXPECT(t, fresh.loaded);
	DD_EXPECT(t, !fresh.joined);
	const apartment_job single = run_in(t, APARTMENT_SINGLE);
	DD_EXPECT(t, single.loaded && single.joined);
	const apartment_job multi = run_in(t, APARTMENT_MULTI);
	DD_EXPECT(t, multi.loaded && multi.joined);
}

/* ---- GIF and the extensions ------------------------------------------------------------------------------------- */

static void test_a_gifs_first_frame_is_decoded(dd_test* t)
{
	const dd_view_u8 gif = dd_view_u8_make(fixture_gif_two_frames, sizeof fixture_gif_two_frames);
	const pf_image_block* loaded = load_with(t, gif, NULL, false);
	DD_EXPECT(t, sized(loaded, 2, 2));
	release(t, loaded);
	pf_image_probe probe;
	memset(&probe, 0, sizeof probe);
	DD_EXPECT_OK(t, pf_image_probe_memory(gif, &probe));
	DD_EXPECT(t, strcmp(probe.container, "gif") == 0);
	DD_EXPECT_EQ_U64(t, 2, probe.frame_count);
}

static bool listed(const pf_paths_block* list, const char* extension)
{
	for (size_t i = 0; i < pf_paths_count(list); ++i)
	{
		if (pt_is(pf_paths_at(list, i), extension))
		{
			return true;
		}
	}
	return false;
}

static void test_the_codecs_extensions_are_bare(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_paths_block* list = NULL;
	const dd_status status = pf_image_installed_extensions(&pack, &scratch, &list);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, status) || list == NULL)
	{
		return;
	}
	static const char* const decoded[] = {".bmp", ".gif", ".jpg", ".png", ".tif"};
	for (size_t i = 0; i < sizeof decoded / sizeof decoded[0]; ++i)
	{
		DD_EXPECT(t, listed(list, decoded[i]));
	}
	uint32_t not_bare = 0;
	for (size_t i = 0; i < pf_paths_count(list); ++i)
	{
		const dd_string name = pf_paths_at(list, i);
		bool bare = name.len >= 2 && name.p[0] == '.';
		for (size_t c = 0; c < name.len; ++c)
		{
			if (name.p[c] == '*' || name.p[c] == ' ' || name.p[c] == 0)
			{
				bare = false;
			}
		}
		not_bare += bare ? 0u : 1u;
	}
	DD_EXPECT_EQ_U64(t, 0, not_bare);
	dd_block_free(&list->header, t->alloc);
}

static const dd_test_case cases[] = {
	{"tiff_orientation", test_a_tiff_is_turned_upright_by_its_orientation},
	{"compound_preview", test_a_compound_documents_preview_is_rendered},
	{"com_apartments", test_the_codecs_apartments_are_balanced},
	{"gif_first_frame", test_a_gifs_first_frame_is_decoded},
	{"extensions", test_the_codecs_extensions_are_bare},
};

const dd_test_suite pt_backend_image_suite = {"platform_win_image", cases, sizeof cases / sizeof cases[0]};
