// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: drag and drop on Windows. A window that accepts drops has an IDropTarget (OLE's RegisterDragDrop): a drag
// over it - files, text or a link - is reported to the loop as it enters, moves and leaves (PF_EV_DRAG), with the
// effects its source allows and the keys held, the effect the window's ui answers being what OLE shows; and its drop as
// one PF_EV_DROP, which the loop packs and hands to the window's ui, whose answer - what the ui says the drop did - the
// source is told. A drag that carries none of those, or whose source allows no effect, is refused, and the ui never
// hears of it. A drag the application starts runs DoDragDrop on the loop's thread, which holds the press's capture: it is
// posted to the sink and run when the loop dispatches it, outside any pass, and a timer runs passes while OLE's loop waits
// for the user, as a system move loop does. Its data is a copy the drag owns; its result is reported on the next pass as
// PF_EV_DRAG_DONE. The COM objects are built from their C interfaces. Their memory is the process heap's, not the run's: OLE decides when they go - a target may hold a drag's data
// after the drag, and after the run. It is fenced: it calls the system.

#define COBJMACROS
#include "win_internal.h"

#include "libdesktop/sys/path.h"

#include <ole2.h>
#include <shlobj.h>
#include <string.h>
#include <wchar.h>

/* ---- Memory OLE holds -------------------------------------------------------------------------------------------- */

static void* heap_alloc(void* ctx, size_t size)
{
	(void)ctx;
	return HeapAlloc(GetProcessHeap(), 0, size != 0 ? size : 1);
}

static void heap_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	(void)size;
	if (p != NULL)
	{
		HeapFree(GetProcessHeap(), 0, p);
	}
}

static const dd_allocator ole_heap = {heap_alloc, heap_free, NULL};

/* ---- Effects ----------------------------------------------------------------------------------------------------- */

static uint32_t pf_effect_of(const DWORD effect)
{
	uint32_t bits = 0;
	if ((effect & DROPEFFECT_COPY) != 0)
	{
		bits |= PF_DROP_COPY;
	}
	if ((effect & DROPEFFECT_MOVE) != 0)
	{
		bits |= PF_DROP_MOVE;
	}
	if ((effect & DROPEFFECT_LINK) != 0)
	{
		bits |= PF_DROP_LINK;
	}
	return bits;
}

/* The one effect the loop answered, as OLE names it. */
static DWORD dropeffect_of(const uint32_t effect)
{
	if (effect == PF_DROP_MOVE)
	{
		return DROPEFFECT_MOVE;
	}
	if (effect == PF_DROP_LINK)
	{
		return DROPEFFECT_LINK;
	}
	return effect == PF_DROP_COPY ? DROPEFFECT_COPY : DROPEFFECT_NONE;
}

/* The keys a drag's messages carry, as the loop's modifiers: what chooses between a copy, a move and a link. */
static uint16_t mods_of(const DWORD keys)
{
	uint16_t mods = 0;
	if ((keys & MK_SHIFT) != 0)
	{
		mods |= PF_MOD_SHIFT;
	}
	if ((keys & MK_CONTROL) != 0)
	{
		mods |= PF_MOD_CTRL;
	}
	if ((keys & MK_ALT) != 0)
	{
		mods |= PF_MOD_ALT;
	}
	return mods;
}

/* ---- The drop target --------------------------------------------------------------------------------------------- */

typedef struct win_drop_target
{
	const IDropTargetVtbl* lpVtbl;
	LONG refs;
	HWND hwnd;
	bool images;
	dd_view_string items; /* the shared read's, while the drag is over this window */
	uint32_t kind;
} win_drop_target;

/* What one drag carries, read once and shared by every window it passes over: a list of 100,000 files is not parsed
   again at each window's edge. It is keyed on the data object, which it holds until a drop, a drag of other data, or
   the run's end. */
static struct
{
	IDataObject* data;
	bool images;
	dd_arena payload;
	dd_view_string items;
	uint32_t kind;
} drop_read;

static void drop_read_forget(void)
{
	if (drop_read.data != NULL)
	{
		dd_arena_free(&drop_read.payload);
		IDataObject_Release(drop_read.data);
	}
	memset(&drop_read, 0, sizeof drop_read);
}

/* The window property a window's drop target is kept under, for the test seam at the end of this section. */
static const wchar_t drop_target_property[] = L"libdesktop.dropTarget";

static void drop_target_release_data(win_drop_target* target)
{
	target->items = (dd_view_string){0};
	target->kind = 0;
}

/* A single item of text, copied into arena. */
static dd_status single_text(dd_arena* arena, win_wide text, dd_view_string* out)
{
	dd_string* item = (dd_string*)dd_arena_array(arena, 1, sizeof(dd_string), sizeof(dd_string));
	if (item == NULL)
	{
		return DD_NO_MEMORY;
	}
	item[0] = win_narrow(arena, text);
	out->p = item;
	out->len = 1;
	return DD_OK;
}

static dd_status read_hglobal_text(IDataObject* data, const UINT format, dd_arena* arena, dd_view_string* out)
{
	FORMATETC wanted = {(CLIPFORMAT)format, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
	STGMEDIUM medium;
	memset(&medium, 0, sizeof medium);
	if (FAILED(IDataObject_GetData(data, &wanted, &medium)))
	{
		return DD_NOT_FOUND;
	}
	dd_status status = DD_NOT_FOUND;
	if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal != NULL)
	{
		const wchar_t* wide = (const wchar_t*)GlobalLock(medium.hGlobal);
		if (wide != NULL)
		{
			const size_t units = wcsnlen(wide, GlobalSize(medium.hGlobal) / sizeof(wchar_t));
			if (units != 0)
			{
				status = single_text(arena, (win_wide){wide, units}, out);
			}
			GlobalUnlock(medium.hGlobal);
		}
	}
	ReleaseStgMedium(&medium);
	return status;
}

static dd_status read_drop_files(IDataObject* data, dd_arena* arena, dd_view_string* out)
{
	FORMATETC wanted = {CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
	STGMEDIUM medium;
	memset(&medium, 0, sizeof medium);
	if (FAILED(IDataObject_GetData(data, &wanted, &medium)))
	{
		return DD_NOT_FOUND;
	}
	dd_status status = DD_NOT_FOUND;
	if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal != NULL)
	{
		status = win_hdrop_read(medium.hGlobal, arena, out);
		if (status == DD_OK && out->len == 0)
		{
			status = DD_NOT_FOUND;
		}
	}
	ReleaseStgMedium(&medium);
	return status;
}

enum
{
	WIN_DROP_IMAGE = 100
};

/* Hover only queries formats. GetData may cause the source to render a full-size picture. */
static bool drag_picture(IDataObject* data, dd_arena* arena, dd_image_view* image)
{
	const UINT formats[] = {win_clip_format_id(WIN_CLIP_PNG), CF_DIBV5, CF_DIB};
	for (size_t i = 0; i < sizeof formats / sizeof formats[0]; ++i)
	{
		FORMATETC wanted = {(CLIPFORMAT)formats[i], NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
		if (!formats[i] || IDataObject_QueryGetData(data, &wanted) != S_OK) continue;
		if (image == NULL) return true;
		STGMEDIUM medium = {0};
		if (FAILED(IDataObject_GetData(data, &wanted, &medium))) continue;
		dd_status status = DD_NOT_FOUND;
		if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal != NULL)
		{
			const uint8_t* bytes = GlobalLock(medium.hGlobal);
			if (bytes != NULL)
			{
				dd_view_u8 raw = dd_view_u8_make(bytes, GlobalSize(medium.hGlobal));
				dd_image_slice decoded = {0};
				if (i == 0)
				{
					raw.len = win_png_length(raw);
					if (raw.len != 0) status = win_decode_png(raw, arena, &decoded);
				}
				else status = win_decode_dib(raw, arena, &decoded);
				if (status == DD_OK) *image = dd_image_slice_view(decoded);
				GlobalUnlock(medium.hGlobal);
			}
		}
		ReleaseStgMedium(&medium);
		if (status == DD_OK) return true;
	}
	return false;
}

static bool read_items(IDataObject* data, bool images, dd_arena* arena, uint32_t* kind, dd_view_string* items)
{
	*kind = 0;
	items->p = NULL;
	items->len = 0;
	if (data == NULL)
	{
		return false;
	}
	if (read_drop_files(data, arena, items) == DD_OK)
	{
		*kind = PF_PATHS_FILES;
	}
	else if (images && drag_picture(data, NULL, NULL))
	{
		*kind = WIN_DROP_IMAGE;
	}
	else if (read_hglobal_text(data, RegisterClipboardFormatW(L"UniformResourceLocatorW"), arena, items) == DD_OK)
	{
		*kind = PF_PATHS_URLS;
	}
	else if (read_hglobal_text(data, CF_UNICODETEXT, arena, items) == DD_OK)
	{
		*kind = PF_PATHS_TEXT;
	}
	return *kind != 0;
}

/* The drag's end, where nothing landed: the ui it was over forgets it. */
static void report_leave(pf_native* native)
{
	pf_event event;
	memset(&event, 0, sizeof event);
	event.kind = PF_EV_DRAG;
	event.value = PF_DRAG_LEAVE;
	(void)win_report(native, &event);
}

/* Report the drag's cached payload, position, modifiers and allowed effects; return the UI's answer as OLE names it. A
   drag that may not land, and a drop whose picture cannot be read, are the ui's drag leaving. */
static DWORD report_drag(const win_drop_target* target, const uint32_t kind, const uint32_t phase, const DWORD keys,
                         const POINTL at, const DWORD allowed)
{
	pf_native* native = target->kind != 0 ? win_native_of(target->hwnd) : NULL;
	if (native == NULL)
	{
		return DROPEFFECT_NONE;
	}
	uint32_t effects = pf_effect_of(allowed);
	if (target->kind == WIN_DROP_IMAGE)
	{
		effects &= PF_DROP_COPY;
	}
	if (effects == 0)
	{
		report_leave(native);
		return DROPEFFECT_NONE;
	}
	pf_event event;
	memset(&event, 0, sizeof event);
	event.kind = kind;
	event.value = phase;
	event.effect = effects;
	event.input.mods = mods_of(keys);
	POINT point = {at.x, at.y};
	ScreenToClient(target->hwnd, &point);
	event.at.x = point.x;
	event.at.y = point.y;
	dd_image_view image = {0};
	if (target->kind == WIN_DROP_IMAGE)
	{
		event.image = &image;
		if (kind == PF_EV_DROP)
		{
			dd_arena pixels;
			dd_arena_init_growable(&pixels, &ole_heap, 4096);
			const bool decoded = drag_picture(drop_read.data, &pixels, &image);
			const DWORD done = decoded ? dropeffect_of(win_report(native, &event)) : DROPEFFECT_NONE;
			dd_arena_free(&pixels);
			if (!decoded)
			{
				report_leave(native);
			}
			return done;
		}
	}
	else
	{
		event.paths_kind = target->kind;
		event.items = target->items;
	}
	return dropeffect_of(win_report(native, &event));
}

static void read_target_data(win_drop_target* target, IDataObject* data)
{
	if (drop_read.data != data || drop_read.images != target->images)
	{
		drop_read_forget();
		dd_arena_init_growable(&drop_read.payload, &ole_heap, 4096);
		drop_read.images = target->images;
		if (!read_items(data, target->images, &drop_read.payload, &drop_read.kind, &drop_read.items))
		{
			dd_arena_free(&drop_read.payload);
			memset(&drop_read, 0, sizeof drop_read);
		}
		else
		{
			drop_read.data = data;
			IDataObject_AddRef(data);
		}
	}
	target->items = drop_read.items;
	target->kind = drop_read.kind;
}

static HRESULT STDMETHODCALLTYPE target_query_interface(IDropTarget* self, REFIID iid, void** object)
{
	if (object == NULL)
	{
		return E_POINTER;
	}
	*object = NULL;
	if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDropTarget))
	{
		*object = self;
		IDropTarget_AddRef(self);
		return S_OK;
	}
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE target_add_ref(IDropTarget* self)
{
	win_drop_target* target = (win_drop_target*)self;
	return (ULONG)InterlockedIncrement(&target->refs);
}

static ULONG STDMETHODCALLTYPE target_release(IDropTarget* self)
{
	win_drop_target* target = (win_drop_target*)self;
	const LONG refs = InterlockedDecrement(&target->refs);
	if (refs == 0)
	{
		drop_target_release_data(target);
		dd_free(&ole_heap, target, sizeof *target);
	}
	return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE target_drag_over(IDropTarget* self, DWORD keys, POINTL at, DWORD* effect)
{
	win_drop_target* target = (win_drop_target*)self;
	if (effect == NULL)
	{
		return E_INVALIDARG;
	}
	*effect = report_drag(target, PF_EV_DRAG, PF_DRAG_OVER, keys, at, *effect);
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_drag_enter(IDropTarget* self, IDataObject* data, DWORD keys, POINTL at,
                                                   DWORD* effect)
{
	win_drop_target* target = (win_drop_target*)self;
	drop_target_release_data(target);
	if (effect == NULL)
	{
		return E_INVALIDARG;
	}
	const DWORD allowed = *effect;
	*effect = DROPEFFECT_NONE;
	if (data == NULL || pf_effect_of(allowed) == 0)
	{
		return S_OK;
	}
	read_target_data(target, data);
	*effect = report_drag(target, PF_EV_DRAG, PF_DRAG_ENTER, keys, at, allowed);
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_drag_leave(IDropTarget* self)
{
	win_drop_target* target = (win_drop_target*)self;
	const POINTL nowhere = {0, 0};
	(void)report_drag(target, PF_EV_DRAG, PF_DRAG_LEAVE, 0, nowhere, DROPEFFECT_NONE);
	drop_target_release_data(target);
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_drop(IDropTarget* self, IDataObject* data, DWORD keys, POINTL at, DWORD* effect)
{
	win_drop_target* target = (win_drop_target*)self;
	const DWORD allowed = effect != NULL ? *effect : DROPEFFECT_COPY;
	/* The drop ends the drag: the window's ui hears it, and the source is told what it did. */
	if (data != NULL && (target->kind == 0 || data != drop_read.data))
	{
		read_target_data(target, data);
	}
	const DWORD done = data != NULL ? report_drag(target, PF_EV_DROP, 0, keys, at, allowed) : DROPEFFECT_NONE;
	if (data == NULL)
	{
		const POINTL nowhere = {0, 0};
		(void)report_drag(target, PF_EV_DRAG, PF_DRAG_LEAVE, 0, nowhere, DROPEFFECT_NONE);
	}
	if (effect != NULL)
	{
		*effect = done;
	}
	drop_target_release_data(target);
	drop_read_forget();
	return S_OK;
}

static const IDropTargetVtbl drop_target_vtbl =
	{target_query_interface, target_add_ref,    target_release, target_drag_enter,
     target_drag_over,       target_drag_leave, target_drop};

static void forget_drag_window(HWND hwnd);

void win_drag_attach(pf_native* native)
{
	if (!win.com_up || native->hwnd == NULL)
	{
		return;
	}
	win_drop_target* target = (win_drop_target*)dd_alloc(&ole_heap, sizeof *target);
	if (target == NULL)
	{
		return;
	}
	memset(target, 0, sizeof *target);
	target->lpVtbl = &drop_target_vtbl;
	target->refs = 1;
	target->hwnd = native->hwnd;
	target->images = (native->flags & PF_WINDOW_DROP_IMAGES) != 0;
	/* OLE keeps a reference of its own until RevokeDragDrop, so our one is given up here. */
	const HRESULT registered = RegisterDragDrop(native->hwnd, (IDropTarget*)target);
	if (SUCCEEDED(registered))
	{
		(void)SetPropW(native->hwnd, drop_target_property, target);
	}
	IDropTarget_Release((IDropTarget*)target);
	if (FAILED(registered))
	{
		win_log_failure("win_drag_attach", "RegisterDragDrop", (DWORD)registered);
	}
}

void win_drag_detach(pf_native* native)
{
	/* The target is freed by the last release, which RevokeDragDrop makes. A window that never took one is not an
	   error. */
	if (!win.com_up || native->hwnd == NULL)
	{
		return;
	}
	forget_drag_window(native->hwnd);
	win_drop_target* target = (win_drop_target*)RemovePropW(native->hwnd, drop_target_property);
	if (target != NULL)
	{
		drop_target_release_data(target);
	}
	(void)RevokeDragDrop(native->hwnd);
}

/* The drop target a window was registered with, for the tests that drive it as OLE drives it (drag_win.c's
   property). */
void* win_drag_test_target(HWND hwnd)
{
	return (void*)GetPropW(hwnd, drop_target_property);
}

uint32_t win_drag_caps(void)
{
	return win.com_up ? (PF_CAP_DRAG_IN | PF_CAP_DRAG_OUT) : 0;
}

/* ---- The drag the application starts ----------------------------------------------------------------------------- */

/* The drag's data: copies of what the application gave, in an arena the object owns, so it lives as long as anything
   keeps it. */
typedef struct win_drag_object
{
	const IDataObjectVtbl* lpVtbl;
	LONG refs;
	dd_arena arena;
	pf_clip_data data;
	bool offered[WIN_CLIP_COUNT];
} win_drag_object;

static HRESULT STDMETHODCALLTYPE object_query_interface(IDataObject* self, REFIID iid, void** object)
{
	if (object == NULL)
	{
		return E_POINTER;
	}
	*object = NULL;
	if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDataObject))
	{
		*object = self;
		IDataObject_AddRef(self);
		return S_OK;
	}
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE object_add_ref(IDataObject* self)
{
	win_drag_object* object = (win_drag_object*)self;
	return (ULONG)InterlockedIncrement(&object->refs);
}

static ULONG STDMETHODCALLTYPE object_release(IDataObject* self)
{
	win_drag_object* object = (win_drag_object*)self;
	const LONG refs = InterlockedDecrement(&object->refs);
	if (refs == 0)
	{
		dd_arena_free(&object->arena);
		dd_free(&ole_heap, object, sizeof *object);
	}
	return (ULONG)refs;
}

/* The kind a format names among those the drag offers. */
static bool offered_kind(const win_drag_object* object, const UINT format, win_clip_kind* kind)
{
	for (int k = 0; k < WIN_CLIP_COUNT; ++k)
	{
		if (!object->offered[k] || win_clip_format_id((win_clip_kind)k) != format)
		{
			continue;
		}
		*kind = (win_clip_kind)k;
		return true;
	}
	return false;
}

static HRESULT STDMETHODCALLTYPE object_get_data(IDataObject* self, FORMATETC* format, STGMEDIUM* medium)
{
	win_drag_object* object = (win_drag_object*)self;
	if (format == NULL || medium == NULL)
	{
		return E_POINTER;
	}
	memset(medium, 0, sizeof *medium);
	/* tymed is a mask of the media a target takes: any that includes HGLOBAL is answered in HGLOBAL. */
	if ((format->tymed & TYMED_HGLOBAL) == 0 || format->dwAspect != DVASPECT_CONTENT)
	{
		return DV_E_FORMATETC;
	}
	win_clip_kind kind = WIN_CLIP_TEXT;
	if (!offered_kind(object, format->cfFormat, &kind))
	{
		return DV_E_FORMATETC;
	}
	/* Each receiver takes memory of its own, which it releases: the formats are built again for each, on whatever
	   thread OLE asks from. */
	dd_arena scratch;
	dd_arena_init_growable(&scratch, &ole_heap, 16384);
	HGLOBAL memory = win_clip_make(kind, &object->data, &scratch);
	dd_arena_free(&scratch);
	if (memory == NULL)
	{
		return E_OUTOFMEMORY;
	}
	medium->tymed = TYMED_HGLOBAL;
	medium->hGlobal = memory;
	medium->pUnkForRelease = NULL;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE object_get_data_here(IDataObject* self, FORMATETC* format, STGMEDIUM* medium)
{
	(void)self;
	(void)format;
	(void)medium;
	return DATA_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE object_query_get_data(IDataObject* self, FORMATETC* format)
{
	win_drag_object* object = (win_drag_object*)self;
	if (format == NULL)
	{
		return E_POINTER;
	}
	/* tymed is a mask of the media a target takes: any that includes HGLOBAL is answered in HGLOBAL. */
	if ((format->tymed & TYMED_HGLOBAL) == 0 || format->dwAspect != DVASPECT_CONTENT)
	{
		return DV_E_FORMATETC;
	}
	win_clip_kind kind = WIN_CLIP_TEXT;
	return offered_kind(object, format->cfFormat, &kind) ? S_OK : DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE object_get_canonical(IDataObject* self, FORMATETC* in, FORMATETC* out)
{
	(void)self;
	(void)in;
	if (out == NULL)
	{
		return E_POINTER;
	}
	out->ptd = NULL;
	return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE object_set_data(IDataObject* self, FORMATETC* format, STGMEDIUM* medium, BOOL release)
{
	(void)self;
	(void)format;
	(void)medium;
	(void)release;
	return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE object_enum_format_etc(IDataObject* self, DWORD direction, IEnumFORMATETC** result)
{
	win_drag_object* object = (win_drag_object*)self;
	if (result == NULL)
	{
		return E_POINTER;
	}
	*result = NULL;
	if (direction != DATADIR_GET)
	{
		return E_NOTIMPL;
	}
	FORMATETC formats[WIN_CLIP_COUNT];
	UINT count = 0;
	for (int k = 0; k < WIN_CLIP_COUNT; ++k)
	{
		if (!object->offered[k])
		{
			continue;
		}
		formats[count].cfFormat = (CLIPFORMAT)win_clip_format_id((win_clip_kind)k);
		formats[count].ptd = NULL;
		formats[count].dwAspect = DVASPECT_CONTENT;
		formats[count].lindex = -1;
		formats[count].tymed = TYMED_HGLOBAL;
		++count;
	}
	return SHCreateStdEnumFmtEtc(count, formats, result);
}

static HRESULT STDMETHODCALLTYPE object_advise(IDataObject* self, FORMATETC* format, DWORD flags, IAdviseSink* sink,
                                               DWORD* connection)
{
	(void)self;
	(void)format;
	(void)flags;
	(void)sink;
	(void)connection;
	return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE object_unadvise(IDataObject* self, DWORD connection)
{
	(void)self;
	(void)connection;
	return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE object_enum_advise(IDataObject* self, IEnumSTATDATA** result)
{
	(void)self;
	if (result != NULL)
	{
		*result = NULL;
	}
	return OLE_E_ADVISENOTSUPPORTED;
}

static const IDataObjectVtbl drag_object_vtbl = {object_query_interface, object_add_ref,       object_release,
                                                 object_get_data,        object_get_data_here, object_query_get_data,
                                                 object_get_canonical,   object_set_data,      object_enum_format_etc,
                                                 object_advise,          object_unadvise,      object_enum_advise};

static dd_status copy_text(dd_arena* arena, const dd_string text, dd_string* out)
{
	if (text.len == 0)
	{
		return DD_OK;
	}
	*out = dd_arena_string(arena, text);
	return out->p != NULL ? DD_OK : DD_NO_MEMORY;
}

/* A copy of what the application gave the drag, into the object's arena. */
static bool copy_data(dd_arena* arena, const pf_clip_data* source, win_drag_object* object)
{
	pf_clip_data* data = &object->data;
	if (copy_text(arena, source->text, &data->text) != DD_OK)
	{
		return false;
	}
	if (source->files.len != 0)
	{
		dd_string* files = (dd_string*)dd_arena_array(arena, source->files.len, sizeof(dd_string), sizeof(dd_string));
		if (files == NULL)
		{
			return false;
		}
		for (size_t i = 0; i < source->files.len; ++i)
		{
			if (copy_text(arena, source->files.p[i], &files[i]) != DD_OK)
			{
				return false;
			}
		}
		data->files.p = files;
		data->files.len = source->files.len;
	}
	data->move = source->move;
	if (source->png.len != 0)
	{
		uint8_t* png = (uint8_t*)dd_arena_alloc_uninit(arena, source->png.len, 1);
		if (png == NULL)
		{
			return false;
		}
		memcpy(png, source->png.p, source->png.len);
		data->png.p = png;
		data->png.len = source->png.len;
	}
	if (source->image.pixels != NULL && source->image.width > 0 && source->image.height > 0)
	{
		const dd_image_view* image = &source->image;
		size_t stride = 0;
		size_t size = 0;
		if (!dd_image_layout(image->format, image->width, image->height, &stride, &size) ||
		    dd_pixel_is_planar(image->format))
		{
			return false;
		}
		uint8_t* pixels = (uint8_t*)dd_arena_alloc_uninit(arena, size, 16);
		if (pixels == NULL)
		{
			return false;
		}
		for (int32_t y = 0; y < image->height; ++y)
		{
			memcpy(pixels + (size_t)y * stride, image->pixels + (ptrdiff_t)y * image->stride, stride);
		}
		data->image = *image;
		data->image.pixels = pixels;
		data->image.stride = (ptrdiff_t)stride;
	}
	return copy_text(arena, source->html, &data->html) == DD_OK;
}

static win_drag_object* object_make(const pf_clip_data* source)
{
	win_drag_object* object = (win_drag_object*)dd_alloc(&ole_heap, sizeof *object);
	if (object == NULL)
	{
		return NULL;
	}
	memset(object, 0, sizeof *object);
	object->lpVtbl = &drag_object_vtbl;
	object->refs = 1;
	dd_arena_init_growable(&object->arena, &ole_heap, 16384);
	if (!copy_data(&object->arena, source, object))
	{
		dd_arena_free(&object->arena);
		dd_free(&ole_heap, object, sizeof *object);
		return NULL;
	}
	for (int k = 0; k < WIN_CLIP_COUNT; ++k)
	{
		object->offered[k] = win_clip_has((win_clip_kind)k, &object->data);
	}
	return object;
}

typedef struct win_drag_source
{
	IDropSource iface;
	HWND badge;
	int badge_width;
} win_drag_source;

/* The drag's source lives on the drag thread's stack, for the duration of DoDragDrop. */
static HRESULT STDMETHODCALLTYPE source_query_interface(IDropSource* self, REFIID iid, void** object)
{
	(void)self;
	if (object == NULL)
	{
		return E_POINTER;
	}
	*object = NULL;
	if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDropSource))
	{
		*object = self;
		return S_OK;
	}
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE source_add_ref(IDropSource* self)
{
	(void)self;
	return 1;
}

static ULONG STDMETHODCALLTYPE source_release(IDropSource* self)
{
	(void)self;
	return 1;
}

static HRESULT STDMETHODCALLTYPE source_query_continue_drag(IDropSource* self, BOOL escape, DWORD keys)
{
	(void)self;
	if (escape)
	{
		return DRAGDROP_S_CANCEL;
	}
	if ((keys & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) == 0)
	{
		return DRAGDROP_S_DROP;
	}
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE source_give_feedback(IDropSource* self, DWORD effect)
{
	(void)effect;
	const win_drag_source* source = (const win_drag_source*)self;
	POINT cursor;
	if (source->badge != NULL && GetCursorPos(&cursor))
	{
		SetWindowPos(source->badge, HWND_TOPMOST, cursor.x + 18, cursor.y + 20, source->badge_width, 24,
		             SWP_NOACTIVATE | SWP_SHOWWINDOW);
	}
	return DRAGDROP_S_USEDEFAULTCURSORS;
}

static IDropSourceVtbl drag_source_vtbl = {source_query_interface, source_add_ref, source_release,
                                           source_query_continue_drag, source_give_feedback};

static void source_make_badge(win_drag_source* source, const pf_clip_data* data)
{
	if (data->files.len == 0)
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, &ole_heap, 1024);
	wchar_t count[48];
	const wchar_t* label;
	if (data->files.len == 1)
	{
		label = win_widen(&scratch, sys_path_file_name(data->files.p[0]));
	}
	else
	{
		label = swprintf(count, sizeof count / sizeof count[0], L"%zu items", data->files.len) > 0 ? count : NULL;
	}
	if (label != NULL && label[0] != L'\0')
	{
		source->badge = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
		                                L"STATIC", label,
		                                WS_POPUP | WS_BORDER | SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX |
		                                    SS_ENDELLIPSIS,
		                                0, 0, 0, 0, NULL, NULL, GetModuleHandleW(NULL), NULL);
		if (source->badge != NULL)
		{
			SetLayeredWindowAttributes(source->badge, 0, 240, LWA_ALPHA);
			const HGDIOBJ font = GetStockObject(DEFAULT_GUI_FONT);
			SendMessageW(source->badge, WM_SETFONT, (WPARAM)font, 0);
			HDC dc = GetDC(source->badge);
			source->badge_width = 200;
			if (dc != NULL)
			{
				const HGDIOBJ old_font = SelectObject(dc, font);
				SIZE size;
				if (GetTextExtentPoint32W(dc, label, lstrlenW(label), &size) && size.cx < 180)
				{
					source->badge_width = size.cx + 20;
				}
				SelectObject(dc, old_font);
				ReleaseDC(source->badge, dc);
			}
		}
	}
	dd_arena_free(&scratch);
}

typedef struct win_drag_job
{
	uint32_t state;
	win_drag_object* object;
	/* Only the loop touches the source HWND; closing the window clears it before Windows can reuse it. */
	HWND window;
	DWORD effects;
	bool show_badge;
	HRESULT result;
	uint32_t performed;
} win_drag_job;

enum
{
	DRAG_POSTED,   /* waiting for the sink's message, dispatched outside any pass */
	DRAG_RUNNING,  /* DoDragDrop is on the loop's stack */
	DRAG_FINISHED, /* the next pass reports it */
	DRAG_ABANDONED /* the run ended under DoDragDrop: the drag's own frame frees the job */
};

static win_drag_job* active_drag;
static bool drag_stand_in;

static void forget_drag_window(HWND hwnd)
{
	if (active_drag != NULL && active_drag->window == hwnd)
	{
		active_drag->window = NULL;
	}
}

static void finish(win_drag_job* job, DWORD performed)
{
	/* The target may have kept the data a little longer: the object is freed by the last release. */
	IDataObject_Release((IDataObject*)job->object);
	job->object = NULL;
	job->performed = job->result == DRAGDROP_S_DROP ? pf_effect_of(performed) : 0;
	job->state = DRAG_FINISHED;
}

/* DoDragDrop runs on the loop's thread, where the press's capture is, from the sink's message - outside any pass, so
   the timer it leaves keeps passes running while OLE's own loop waits for the user, as a system move loop does. */
static void run_drag(void)
{
	win_drag_job* job = active_drag;
	if (job == NULL || job->state != DRAG_POSTED)
	{
		return;
	}
	job->state = DRAG_RUNNING;
	DWORD performed = DROPEFFECT_NONE;
	win_drag_source source = {{&drag_source_vtbl}, NULL, 0};
	if (job->show_badge)
	{
		source_make_badge(&source, &job->object->data);
	}
	const bool ticking = SetTimer(win.sink, WIN_TIMER_ITERATE, WIN_ITERATE_MS, NULL) != 0;
	job->result = DoDragDrop((IDataObject*)job->object, &source.iface, job->effects, &performed);
	/* A cancelled drag drops nowhere: what the last window it was over read of its data goes with it. */
	drop_read_forget();
	if (ticking)
	{
		KillTimer(win.sink, WIN_TIMER_ITERATE);
	}
	if (source.badge != NULL)
	{
		DestroyWindow(source.badge);
	}
	if (job->state == DRAG_ABANDONED)
	{
		IDataObject_Release((IDataObject*)job->object);
		dd_free(&ole_heap, job, sizeof *job);
		return;
	}
	finish(job, performed);
}

bool win_drag_message(UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result)
{
	(void)lparam;
	if (message == WIN_WM_DRAG)
	{
		run_drag();
		*result = 0;
		return true;
	}
	if (message == WM_TIMER && wparam == WIN_TIMER_ITERATE)
	{
		pf_core_iterate();
		*result = 0;
		return true;
	}
	return false;
}

void win_drag_pass(void)
{
	if (active_drag == NULL || active_drag->state != DRAG_FINISHED)
	{
		return;
	}
	win_drag_job* job = active_drag;
	active_drag = NULL;
	if (FAILED(job->result))
	{
		win_log_failure("pf_drag_start", "DoDragDrop", (DWORD)job->result);
	}
	/* End the press first, as OLE consumed its release. Dispatch locally so no queued message can be refused. */
	if (job->window != NULL)
	{
		(void)SendMessageW(job->window, WM_LBUTTONUP, 0, 0);
	}
	pf_native* native = job->window != NULL ? win_native_of(job->window) : NULL;
	if (native != NULL)
	{
		pf_event event;
		memset(&event, 0, sizeof event);
		event.kind = PF_EV_DRAG_DONE;
		event.effect = job->performed;
		(void)win_report(native, &event);
	}
	dd_free(&ole_heap, job, sizeof *job);
}

void win_drag_end(void)
{
	drop_read_forget();
	win_drag_job* job = active_drag;
	active_drag = NULL;
	if (job == NULL)
	{
		return;
	}
	if (job->state == DRAG_RUNNING)
	{
		job->state = DRAG_ABANDONED;
		return;
	}
	if (job->object != NULL)
	{
		IDataObject_Release((IDataObject*)job->object);
	}
	dd_free(&ole_heap, job, sizeof *job);
}
void* win_drag_test_object(const pf_clip_data* data)
{
	return object_make(data);
}

void win_drag_test_stand_in(bool on)
{
	drag_stand_in = on;
}

static bool has_data(const pf_clip_data* data)
{
	for (int k = 0; k < WIN_CLIP_COUNT; ++k)
	{
		if (win_clip_has((win_clip_kind)k, data))
		{
			return true;
		}
	}
	return false;
}

dd_status pf_drag_start(uint64_t window, const pf_clip_data* data, uint32_t effects)
{
	if (data == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!pf_window_exists(window))
	{
		return DD_NOT_FOUND;
	}
	if (!win.com_up)
	{
		return DD_UNSUPPORTED;
	}
	if (!has_data(data))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (active_drag != NULL)
	{
		return DD_EXISTS;
	}
	win_drag_object* object = object_make(data);
	if (object == NULL)
	{
		return DD_NO_MEMORY;
	}
	win_drag_job* job = (win_drag_job*)dd_alloc(&ole_heap, sizeof *job);
	if (job == NULL)
	{
		IDataObject_Release((IDataObject*)object);
		return DD_NO_MEMORY;
	}
	memset(job, 0, sizeof *job);
	job->object = object;
	job->window = (HWND)pf_window_native(window);
	job->show_badge = IsWindowVisible(job->window) != FALSE;
	if ((effects & PF_DROP_COPY) != 0)
	{
		job->effects |= DROPEFFECT_COPY;
	}
	if ((effects & PF_DROP_MOVE) != 0)
	{
		job->effects |= DROPEFFECT_MOVE;
	}
	if ((effects & PF_DROP_LINK) != 0)
	{
		job->effects |= DROPEFFECT_LINK;
	}
	if (job->effects == 0)
	{
		job->effects = DROPEFFECT_COPY;
	}
	active_drag = job;
	if (drag_stand_in)
	{
		job->result = DRAGDROP_S_CANCEL;
		finish(job, DROPEFFECT_NONE);
		return DD_OK;
	}
	if (!PostMessageW(win.sink, WIN_WM_DRAG, 0, 0))
	{
		win_log_failure("pf_drag_start", "PostMessageW", GetLastError());
		active_drag = NULL;
		IDataObject_Release((IDataObject*)object);
		dd_free(&ole_heap, job, sizeof *job);
		return DD_IO;
	}
	return DD_OK;
}
