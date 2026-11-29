// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows platform abstraction layer. Provides OS-specific implementations for
// file system, threading, networking, and shell integration.

#include "libdesktop/platform.h"

#include "libdesktop/platform/win32.h"

using namespace std::literals;
#include "os.h"
#include "../agent.h"
#include "../threads_internal.h"
#include "primitives.h"
#include "libdesktop/core/cpu_features.h"

#include <psapi.h>
#include <Shlwapi.h>
#include <VersionHelpers.h>
#include <commdlg.h>
#include <wia.h>
#include <Thumbcache.h>
#include <shobjidl.h>    // SHGetPropertyStoreFromParsingName, etc
#include <propkey.h>     // PKEY_Keywords, PKEY_Title, PKEY_Rating
#include <propvarutil.h> // InitPropVariantFromStringVector
#include <lm.h>
#include <Shellapi.h>
#include <Softpub.h>
#include <WinInet.h>
#include <ShlObj.h>
#include <wincodec.h>

#include "libdesktop/core/util.h"
#include "libdesktop/core/strings.h"

// Test seam definition (see platform.h). Default (empty) means real cloud detection.
std::function<bool(const core::file_path&)> platform::test_offline_predicate;
// Test seam definition (see platform.h). Default (empty) means asking the file system.
std::function<platform::file_presence(const core::file_path&)> platform::test_replace_destination_presence;

#pragma comment(lib, "Wininet")
#pragma comment(lib, "mfuuid")
#pragma comment(lib, "dsound")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "Psapi")
#pragma comment(lib, "Msimg32")
#pragma comment(lib, "UxTheme")
#pragma comment(lib, "PortableDeviceGUIDs")
#pragma comment(lib, "Crypt32")
#pragma comment(lib, "Bcrypt")
#pragma comment(lib, "Wintrust")
#pragma comment(lib, "Imm32")
#pragma comment(lib, "wiaguid")
#pragma comment(lib, "Propsys")
#pragma comment(lib, "Dwmapi")
#pragma comment(lib, "Netapi32")
#pragma comment(lib, "Advapi32")

core::thread_event platform::detail::event_exit(true, false);

static platform::file_op_result file_operation_result(const os::file_operation& operation)
{
	platform::file_op_result result{static_cast<platform::file_op_result_code>(operation.code), operation.diagnostic};
	result.error = {static_cast<int>(operation.error), std::system_category()};
	return result;
}

df_assert_pod(platform::file_info);
df_assert_pod(platform::folder_info);
df_assert_move_only(platform::folder_contents);

struct clipboard_formats
{
	static uint32_t PREFERREDDROPEFFECT;
	static uint32_t SHELLIDLIST;
	// The registered format browsers, Office and the Snipping Tool exchange pictures in: a PNG file's bytes.
	static uint32_t PNG;

	static FORMATETC Bitmap;
	static FORMATETC Dib;
	static FORMATETC Png;
	static FORMATETC PDE;
	static FORMATETC Drop;
	static FORMATETC DropShellItems;
};

std::string win32_to_string(const IID& iid)
{
	LPOLESTR sz = nullptr;
	auto result = "?"s;

	if (SUCCEEDED(StringFromIID(iid, &sz)))
	{
		result = core::utf16_to_utf8(sz);
		CoTaskMemFree(sz);
	}

	return result;
}

static void flip_buffer_vertically(uint32_t* buffer, const unsigned width, const unsigned height)
{
	if (!buffer || width == 0 || height <= 1)
	{
		return; // Nothing to flip or invalid parameters
	}

	// Check for potential overflow before computing stride
	if (width > SIZE_MAX / sizeof(uint32_t))
	{
		return; // Avoid overflow in stride calculation
	}

	const auto rows = height / 2;
	const auto stride = width * sizeof(uint32_t);

	const auto temp_row = core::unique_alloc<uint32_t*>(stride);

	if (temp_row)
	{
		for (uint32_t i = 0; i < rows; i++)
		{
			auto* const top = buffer + static_cast<size_t>(i) * width;
			auto* const bottom = buffer + static_cast<size_t>(height - i - 1) * width;
			memcpy(temp_row.get(), top, stride);
			memcpy(top, bottom, stride);
			memcpy(bottom, temp_row.get(), stride);
		}
	}
}

// The picture as a bottom-up 32-bit DIB in global memory, as clipboard and drag targets take it.
static HGLOBAL image_to_handle(const platform::clipboard_image& image)
{
	const auto dimensions = image.dimensions();

	// Validate dimensions to prevent integer overflow
	if (dimensions.cx <= 0 || dimensions.cy <= 0 || dimensions.cx > 65536 || dimensions.cy > 65536)
	{
		core::log(__FUNCTION__, "Invalid image dimensions");
		throw std::invalid_argument("Invalid image dimensions");
	}

	BITMAPINFOHEADER bi{};
	bi.biSize = sizeof(BITMAPINFOHEADER);
	bi.biWidth = dimensions.cx;
	bi.biHeight = dimensions.cy;
	bi.biPlanes = 1;
	bi.biBitCount = 32;
	bi.biCompression = BI_RGB;

	const size_t pixel_count = static_cast<size_t>(dimensions.cx) * dimensions.cy;
	if (pixel_count > MAXDWORD / sizeof(uint32_t))
	{
		core::log(__FUNCTION__, "Image exceeds the DIB size limit");
		throw std::invalid_argument("Image too large");
	}

	bi.biSizeImage = static_cast<DWORD>(pixel_count * sizeof(uint32_t));

	const auto alloc_size = sizeof(bi) + bi.biSizeImage;
	// Zeroed: the rows below copy only min(source stride, destination stride) bytes, so a narrower
	// source leaves the tail of every row untouched, and a decode that produced nothing leaves the
	// whole pixel area untouched. Without this the clipboard would carry whatever that memory last
	// held.
	auto* const h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE | GMEM_ZEROINIT, alloc_size);

	if (h == nullptr)
	{
		core::log(__FUNCTION__, "GlobalAlloc failed");
		throw std::bad_alloc();
	}

	auto* const buffer_out = static_cast<uint8_t*>(GlobalLock(h));

	if (buffer_out == nullptr)
	{
		core::log(__FUNCTION__, "GlobalLock failed");
		GlobalFree(h);
		throw std::bad_alloc();
	}

	memcpy_s(buffer_out, alloc_size, &bi, sizeof(bi));

	{
		auto* const pixels_out = buffer_out + sizeof(bi);

		try
		{
			image.write_pixels({pixels_out, bi.biSizeImage});
		}
		catch (...)
		{
			GlobalUnlock(h);
			GlobalFree(h);
			throw;
		}

		flip_buffer_vertically(reinterpret_cast<uint32_t*>(pixels_out), dimensions.cx, dimensions.cy);
	}

	GlobalUnlock(h);

	return h;
}

static CLSID wic_encoder_clsid(const std::string_view format)
{
	CLSID result = {};

	static const core::hash_map<std::string_view, CLSID, core::ihash, core::ieq> extensions{
		{".jpg", GUID_ContainerFormatJpeg}, {".jpeg", GUID_ContainerFormatJpeg}, {".jpe", GUID_ContainerFormatJpeg},
		{".png", GUID_ContainerFormatPng},  {".tiff", GUID_ContainerFormatTiff}, {".tif", GUID_ContainerFormatTiff},
		{".gif", GUID_ContainerFormatGif},  {".bmp", GUID_ContainerFormatBmp},   {".webp", GUID_ContainerFormatWebp},
		{"jpg", GUID_ContainerFormatJpeg},  {"jpeg", GUID_ContainerFormatJpeg},  {"jpe", GUID_ContainerFormatJpeg},
		{"png", GUID_ContainerFormatPng},   {"tiff", GUID_ContainerFormatTiff},  {"tif", GUID_ContainerFormatTiff},
		{"gif", GUID_ContainerFormatGif},   {"bmp", GUID_ContainerFormatBmp},    {"webp", GUID_ContainerFormatWebp},
		{"heic", GUID_ContainerFormatHeif},
	};

	// A bare extension such as "jpg" has no dot for find_ext to find, so the whole text is the
	// extension. Taking the empty remainder instead fell back to PNG, and a ".jpg" file got PNG bytes.
	const auto ext_pos = core::find_ext(format);
	const auto found = extensions.find(ext_pos == format.size() ? format : format.substr(ext_pos));
	return found == extensions.end() ? GUID_ContainerFormatPng : found->second;
}

// A pasted or dropped picture is written under a name of its own - name, then name2, name3 - through a stage in the
// same folder, published only once write has filled it, so a write that fails leaves nothing behind.
static platform::file_op_result save_pasted_picture(const core::folder_path folder, const std::string_view name,
                                                    const std::string_view ext,
                                                    const std::function<bool(core::file_path stage)>& write)
{
	platform::file_op_result result;
	constexpr int max_file_name = 100;

	// Validate path creation to prevent infinite loops
	if (name.empty())
	{
		result.error_message = "Invalid filename";
		return result;
	}

	auto i = 2;
	core::file_path path(folder, name, ext);

	while (platform::exists(path) && i < max_file_name)
	{
		path = core::file_path(folder, std::format("{}{}", name, i++), ext);
	}

	if (i >= max_file_name)
	{
		result.error_message = "Unable to create unique filename after 100 attempts";
		return result;
	}

	auto stage_path = platform::temp_file(ext, folder);
	if (stage_path.is_empty())
	{
		result.error_message = platform::text().error_save_image;
		return result;
	}

	{
		const auto stage_w = platform::to_file_system_path(stage_path);
		const auto stage_handle = CreateFileW(stage_w.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
		                                      FILE_ATTRIBUTE_NORMAL, nullptr);
		if (stage_handle == INVALID_HANDLE_VALUE)
		{
			result.error_message = platform::last_os_error();
			return result;
		}
		CloseHandle(stage_handle);
	}

	if (write(stage_path))
	{
		result = platform::move_file(stage_path, path, true);
		if (result.success())
		{
			result.created_files.files.emplace_back(path);
		}
	}

	if (!result.success() && platform::exists(stage_path))
	{
		platform::delete_file(stage_path);
	}

	if (result.failed())
	{
		result.error_message = platform::text().error_save_image;
	}

	return result;
}

platform::file_op_result save_bitmap_info(const core::folder_path save_path, const std::string_view name,
                                          const bool as_png, const HBITMAP image_buffer_in)
{
	ComPtr<IWICImagingFactory> wic;
	ComPtr<IWICBitmap> decoder;

	auto created = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

	if (SUCCEEDED(created))
	{
		created = wic->CreateBitmapFromHBITMAP(image_buffer_in, nullptr, WICBitmapIgnoreAlpha, &decoder);
	}

	if (FAILED(created))
	{
		platform::file_op_result result;
		result.error_message = platform::text().error_save_image;
		return result;
	}

	const auto ext = as_png ? "png" : "jpg";
	const auto encoder_format = wic_encoder_clsid(ext);

	return save_pasted_picture(save_path, name, ext, [&wic, &decoder, encoder_format](const core::file_path stage_path)
	{
		ComPtr<IWICStream> piFileStream;
		auto hr = wic->CreateStream(&piFileStream);

		if (SUCCEEDED(hr))
		{
			const auto w = platform::to_file_system_path(stage_path);
			hr = piFileStream->InitializeFromFilename(w.c_str(), GENERIC_WRITE);
		}

		ComPtr<IWICBitmapEncoder> piEncoder;

		if (SUCCEEDED(hr))
		{
			hr = wic->CreateEncoder(encoder_format, nullptr, &piEncoder);
		}

		if (SUCCEEDED(hr))
		{
			hr = piEncoder->Initialize(piFileStream.Get(), WICBitmapEncoderNoCache);
		}

		WICPixelFormatGUID pixelFormat = {0};
		UINT width = 0, height = 0;
		ComPtr<IWICBitmapFrameEncode> piFrameEncode;

		if (SUCCEEDED(hr))
		{
			hr = piEncoder->CreateNewFrame(&piFrameEncode, nullptr);
		}

		if (SUCCEEDED(hr))
		{
			hr = piFrameEncode->Initialize(nullptr);
		}
		if (SUCCEEDED(hr))
		{
			hr = decoder->GetSize(&width, &height);
		}
		if (SUCCEEDED(hr))
		{
			hr = piFrameEncode->SetSize(width, height);
		}
		if (SUCCEEDED(hr))
		{
			double dpiX, dpiY = 0.0;
			const auto hr2 = decoder->GetResolution(&dpiX, &dpiY);

			if (SUCCEEDED(hr2) && dpiX > 0.0)
			{
				hr = piFrameEncode->SetResolution(dpiX, dpiY);
			}
		}

		if (SUCCEEDED(hr))
		{
			hr = decoder->GetPixelFormat(&pixelFormat);
		}
		if (SUCCEEDED(hr))
		{
			hr = piFrameEncode->SetPixelFormat(&pixelFormat);
		}

		if (SUCCEEDED(hr))
		{
			hr = piFrameEncode->WriteSource(decoder.Get(), nullptr);
		}

		if (SUCCEEDED(hr))
		{
			hr = piFrameEncode->Commit();
		}

		piFrameEncode.Reset();

		if (SUCCEEDED(hr))
		{
			hr = piEncoder->Commit();
		}

		if (SUCCEEDED(hr))
		{
			hr = piFileStream->Commit(STGC_DEFAULT);
		}

		return SUCCEEDED(hr);
	});
}

// The length of the PNG file at the start of bytes, through its IEND chunk: a clipboard's memory can run past the file
// it holds. None when the bytes are not a PNG file's.
static size_t png_file_size(const std::span<const uint8_t> bytes)
{
	static constexpr uint8_t signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
	if (bytes.size() < sizeof(signature) || !std::equal(std::begin(signature), std::end(signature), bytes.begin()))
		return 0;

	size_t at = sizeof(signature);

	while (bytes.size() - at >= 12)
	{
		const auto length = static_cast<size_t>(bytes[at]) << 24 | static_cast<size_t>(bytes[at + 1]) << 16 |
		                    static_cast<size_t>(bytes[at + 2]) << 8 | bytes[at + 3];
		if (length > bytes.size() - at - 12) return 0;

		const auto is_end = std::equal(bytes.begin() + at + 4, bytes.begin() + at + 8, "IEND");
		at += 12 + length;
		if (is_end) return at;
	}

	return 0;
}
class items_data_object final : public IDataObject, core::no_copy
{
protected:
	// Information remembered for dataobject
	std::vector<core::file_path> _files;
	std::vector<core::folder_path> _folders;

	std::atomic_int _refs = 0;

	bool _is_move = false;
	platform::clipboard_image_ptr _image;
	bool _has_preferred_drop = false;

public:
	items_data_object() = default;
	~items_data_object() override = default;

	void cache(platform::clipboard_image_ptr image);
	void set_for_move(bool is_move);
	void cache(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders);

	STDMETHOD(QueryInterface)(_In_ REFIID iid, _Deref_out_ void** ppvObject) noexcept override
	{
		core::trace(std::format("items_data_object::QueryInterface {}", win32_to_string(iid)));

		if (IsEqualGUID(iid, IID_IDataObject))
		{
			*ppvObject = static_cast<IDataObject*>(this);
			AddRef();
			return S_OK;
		}

		if (IsEqualGUID(iid, IID_IUnknown))
		{
			*ppvObject = static_cast<IUnknown*>(this);
			AddRef();
			return S_OK;
		}

		return E_NOINTERFACE;
	}

	STDMETHOD_(ULONG, AddRef)() noexcept override { return _refs.fetch_add(1) + 1; }

	STDMETHOD_(ULONG, Release)() noexcept override
	{
		const auto n = _refs.fetch_sub(1) - 1;
		if (n <= 0)
		{
			core::trace("items_data::release - delete");
			delete this;
		}
		return n;
	}

	// IDataObject
	STDMETHOD(GetData)(FORMATETC* pformatetcIn, STGMEDIUM* pmedium) override;
	STDMETHOD(GetDataHere)(FORMATETC* /* pformatetc */, STGMEDIUM* /* pmedium */) override;
	STDMETHOD(QueryGetData)(FORMATETC* /* pformatetc */) override;
	STDMETHOD(GetCanonicalFormatEtc)(FORMATETC* /* pformatectIn */, FORMATETC* /* pformatetcOut */) override;
	STDMETHOD(SetData)(FORMATETC* /* pformatetc */, STGMEDIUM* /* pmedium */, BOOL /* fRelease */) override;
	STDMETHOD(EnumFormatEtc)(DWORD /* dwDirection */, IEnumFORMATETC** /* ppenumFormatEtc */) override;
	STDMETHOD(DAdvise)(FORMATETC* pformatetc, DWORD advf, IAdviseSink* pAdvSink, DWORD* pdwConnection) override;
	STDMETHOD(DUnadvise)(DWORD dwConnection) override;
	STDMETHOD(EnumDAdvise)(IEnumSTATDATA** ppenumAdvise) override;
};

class items_drop_source final : public IDropSource, core::no_copy
{
	std::atomic_int _refs = 0;

public:
	using DROPEFFECT = DWORD;

	STDMETHOD(QueryInterface)(_In_ REFIID iid, _Deref_out_ void** ppvObject) noexcept override
	{
		core::trace(std::format("items_drop_source::QueryInterface {}", win32_to_string(iid)));

		if (IsEqualGUID(iid, IID_IDropSource))
		{
			*ppvObject = static_cast<IDropSource*>(this);
			AddRef();
			return S_OK;
		}

		if (IsEqualGUID(iid, IID_IUnknown))
		{
			*ppvObject = static_cast<IUnknown*>(this);
			AddRef();
			return S_OK;
		}

		return E_NOINTERFACE;
	}

	STDMETHOD_(ULONG, AddRef)() noexcept override { return _refs.fetch_add(1) + 1; }

	STDMETHOD_(ULONG, Release)() noexcept override
	{
		const auto n = _refs.fetch_sub(1) - 1;
		if (n <= 0)
		{
			core::trace("items_drop_source::release - delete");
			delete this;
		}
		return n;
	}

	STDMETHODIMP QueryContinueDrag(const BOOL bEscapePressed, const DWORD dwKeyState) override
	{
		if (bEscapePressed || (dwKeyState & MK_RBUTTON) != 0)
		{
			return DRAGDROP_S_CANCEL;
		}

		if ((dwKeyState & MK_LBUTTON) == 0)
		{
			return DRAGDROP_S_DROP;
		}

		return S_OK;
	}

	STDMETHODIMP GiveFeedback(DROPEFFECT /*dropEffect*/) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

//////////////////////////////////////////////////////////////////////

using FORMATETCLIST = std::vector<FORMATETC>;

uint32_t clipboard_formats::PREFERREDDROPEFFECT = RegisterClipboardFormat(CFSTR_PREFERREDDROPEFFECT);
uint32_t clipboard_formats::SHELLIDLIST = RegisterClipboardFormat(CFSTR_SHELLIDLIST);
uint32_t clipboard_formats::PNG = RegisterClipboardFormat(L"PNG");

FORMATETC clipboard_formats::Bitmap = {CF_BITMAP, nullptr, DVASPECT_CONTENT, -1, TYMED_GDI};
FORMATETC clipboard_formats::Dib = {CF_DIB, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
FORMATETC clipboard_formats::Png = {static_cast<CLIPFORMAT>(PNG), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
FORMATETC clipboard_formats::PDE = {static_cast<CLIPFORMAT>(PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1,
                                    TYMED_HGLOBAL};
FORMATETC clipboard_formats::Drop = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
FORMATETC clipboard_formats::DropShellItems = {static_cast<CLIPFORMAT>(SHELLIDLIST), nullptr, DVASPECT_CONTENT, -1,
                                               TYMED_HGLOBAL};

class CEnumFORMATETCImpl final : public IEnumFORMATETC, core::no_copy
{
	FORMATETCLIST _formats;
	size_t _cur = 0;
	std::atomic_int _refs = 1;

public:
	CEnumFORMATETCImpl(FORMATETCLIST ArrFE) : _formats(std::move(ArrFE)) {}

	~CEnumFORMATETCImpl() override {}

	STDMETHOD(QueryInterface)(_In_ REFIID iid, _Deref_out_ void** ppvObject) noexcept override
	{
		core::trace(std::format("CEnumFORMATETCImpl::QueryInterface {}", win32_to_string(iid)));

		if (IsEqualGUID(iid, IID_IEnumFORMATETC))
		{
			*ppvObject = static_cast<IEnumFORMATETC*>(this);
			AddRef();
			return S_OK;
		}

		if (IsEqualGUID(iid, IID_IUnknown))
		{
			*ppvObject = static_cast<IUnknown*>(this);
			AddRef();
			return S_OK;
		}

		return E_NOINTERFACE;
	}

	STDMETHOD_(ULONG, AddRef)() noexcept override { return _refs.fetch_add(1) + 1; }

	STDMETHOD_(ULONG, Release)() noexcept override
	{
		const auto n = _refs.fetch_sub(1) - 1;
		if (n <= 0)
		{
			core::trace("CEnumFORMATETCImpl::release - delete");
			delete this;
		}
		return n;
	}

	void Add(const FORMATETC& fmtetc) { _formats.emplace_back(fmtetc); }

	// IEnumFORMATETC members
	STDMETHOD(Next)(ULONG, LPFORMATETC, ULONG*) override;
	STDMETHOD(Skip)(ULONG) override;
	STDMETHOD(Reset)() override;
	STDMETHOD(Clone)(IEnumFORMATETC**) override;
};

STDMETHODIMP CEnumFORMATETCImpl::Next(const ULONG celt, LPFORMATETC lpFormatEtc, ULONG* pceltFetched)
{
	core::trace(__FUNCTION__);
	if (pceltFetched != nullptr) *pceltFetched = 0;

	auto cReturn = celt;

	if (celt <= 0 || lpFormatEtc == nullptr || _cur >= _formats.size()) return S_FALSE;

	if (pceltFetched == nullptr && celt != 1) // pceltFetched can be nullptr only for 1 item request
		return S_FALSE;

	while (_cur < _formats.size() && cReturn > 0)
	{
		*lpFormatEtc++ = _formats[_cur++];
		--cReturn;
	}
	if (pceltFetched != nullptr) *pceltFetched = celt - cReturn;

	return cReturn == 0 ? S_OK : S_FALSE;
}

STDMETHODIMP CEnumFORMATETCImpl::Skip(const ULONG celt)
{
	core::trace(__FUNCTION__);
	const auto skipped = std::min(static_cast<size_t>(celt), _formats.size() - _cur);
	_cur += skipped;
	return skipped == celt ? S_OK : S_FALSE;
}

STDMETHODIMP CEnumFORMATETCImpl::Reset()
{
	core::trace(__FUNCTION__);
	_cur = 0;
	return S_OK;
}

STDMETHODIMP CEnumFORMATETCImpl::Clone(IEnumFORMATETC FAR * FAR * ppCloneEnumFormatEtc)
{
	core::trace(__FUNCTION__);
	if (ppCloneEnumFormatEtc == nullptr) return E_POINTER;

	*ppCloneEnumFormatEtc = nullptr;
	try
	{
		auto* const clone = new CEnumFORMATETCImpl(_formats);
		clone->_cur = _cur;
		*ppCloneEnumFormatEtc = clone;
		return S_OK;
	}
	catch (const std::bad_alloc&)
	{
		return E_OUTOFMEMORY;
	}
}

//////////////////////////////////////////////////////////////////////

std::string platform::utf16_to_utf8(const std::wstring_view text)
{
	if (text.empty()) return {};

	const auto len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
	                                     nullptr);
	if (len <= 0) return {};

	std::string result(len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), len, nullptr, nullptr);
	return core::utf8_cast2(result);
}

std::wstring platform::utf8_to_utf16(const std::string_view text)
{
	if (text.empty()) return {};

	const auto len = MultiByteToWideChar(CP_UTF8, 0, std::bit_cast<const char*>(text.data()),
	                                     static_cast<int>(text.size()), nullptr, 0);
	if (len <= 0) return {};

	std::wstring result(len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, std::bit_cast<const char*>(text.data()), static_cast<int>(text.size()),
	                    result.data(), len);
	return result;
}

std::string platform::normalize_nfc(const std::string_view text)
{
	// ASCII is already NFC - avoid the conversion round-trip entirely.
	if (core::is_ascii(text)) return std::string(text);

	const auto w = utf8_to_utf16(text);
	if (w.empty()) return std::string(text);

	// First call estimates the required buffer (documented to be an upper bound).
	const auto est = NormalizeString(NormalizationC, w.c_str(), static_cast<int>(w.size()), nullptr, 0);
	if (est <= 0) return std::string(text); // error - leave text unchanged

	std::wstring out(static_cast<size_t>(est), L'\0');
	const auto len = NormalizeString(NormalizationC, w.c_str(), static_cast<int>(w.size()), out.data(), est);
	if (len <= 0) return std::string(text);

	out.resize(static_cast<size_t>(len));
	return core::utf16_to_utf8(out);
}

std::string platform::utf8_to_a(const std::string_view utf8)
{
	if (utf8.empty()) return {};

	const auto length = MultiByteToWideChar(CP_UTF8, 0, std::bit_cast<LPCSTR>(utf8.data()),
	                                        static_cast<uint32_t>(utf8.size()), nullptr, 0);

	if (length <= 0) return {};

	// Measured and converted with the same explicit length: the view carries no terminator, so -1
	// here would both over-read it and ask for a buffer one wider than the measurement allowed,
	// which fails the conversion and answers a string of NULs for every ordinary path.
	std::wstring wide(static_cast<size_t>(length), L'\0');
	const auto converted = MultiByteToWideChar(CP_UTF8, 0, std::bit_cast<LPCSTR>(utf8.data()),
	                                           static_cast<uint32_t>(utf8.size()), wide.data(), length);

	if (converted <= 0) return {};

	wide.resize(static_cast<size_t>(converted));

	// Measured rather than estimated from the wide length. The process runs with a UTF-8 C locale
	// (set at startup), where one UTF-16 unit can need three bytes, so a fixed multiple truncated
	// any name mostly made of CJK characters - and a truncated conversion answers empty.
	size_t required = 0;

	if (wcstombs_s(&required, nullptr, 0, wide.c_str(), 0) != 0 || required == 0) return {};

	std::string result(required, '\0');
	size_t converted_chars = 0;

	if (wcstombs_s(&converted_chars, result.data(), result.size(), wide.c_str(), _TRUNCATE) != 0) return {};

	// converted_chars counts the terminator wcstombs_s wrote.
	result.resize(converted_chars > 0 ? converted_chars - 1 : 0);
	return result;
}

static bool is_folder(const DWORD attributes)
{
	return attributes != INVALID_FILE_ATTRIBUTES && attributes & FILE_ATTRIBUTE_DIRECTORY;
}

static bool is_offline_attribute(const DWORD attributes)
{
	// Onedrive and GVFS use file attributes to denote files or directories that
	// may not be locally present and are only available "online". These files are applied one of
	// the two file attributes: FILE_ATTRIBUTE_RECALL_ON_OPEN or FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS.
	// FILE_ATTRIBUTE_RECALL_ON_OPEN means nothing is present locally; FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
	// may be partially present. Both are still enumerated and indexed, then read through the shell
	// rather than opened, because opening one hydrates (downloads) it.
	//
	// https://stackoverflow.com/questions/49301958/how-to-detect-onedrive-online-only-files
	//
	constexpr auto offline_mask = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN |
	                              FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_VIRTUAL;

	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & offline_mask) != 0;
}

static bool is_dots(const wchar_t* name)
{
	const auto* p = name;
	while (*p)
	{
		if (*p != '.') return false;
		p += 1;
	}

	return !core::is_empty(name);
}

static bool can_show_file(const wchar_t* name, const DWORD attributes, const bool show_hidden)
{
	if (core::is_empty(name)) return false;
	if (attributes == INVALID_FILE_ATTRIBUTES) return false;
	if (!show_hidden && (attributes & FILE_ATTRIBUTE_HIDDEN) != 0) return false;
	return !is_folder(attributes) && !is_dots(name);
}

static bool can_show_folder(const wchar_t* name, const DWORD attributes, const bool show_hidden)
{
	if (core::is_empty(name)) return false;
	if (attributes == INVALID_FILE_ATTRIBUTES) return false;
	if (!show_hidden && (attributes & FILE_ATTRIBUTE_HIDDEN) != 0) return false;
	return is_folder(attributes) && !is_dots(name);
}

static bool can_show_file_or_folder(const wchar_t* name, const DWORD attributes, const bool show_hidden)
{
	if (is_folder(attributes))
	{
		return can_show_folder(name, attributes, show_hidden);
	}
	return can_show_file(name, attributes, show_hidden);
}

// Junctions and symlinks are still listed, but descending into one can point back at an ancestor and
// turn a recursive scan into an unbounded walk of the disk.
static bool can_descend_into_folder(const wchar_t* name, const DWORD attributes, const bool show_hidden)
{
	return can_show_folder(name, attributes, show_hidden) && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

static uint32_t file_attributes(const core::file_path path)
{
	const auto w = platform::to_file_system_path(path);
	return ::GetFileAttributes(w.c_str());
}

static uint32_t file_attributes(const core::folder_path path)
{
	const auto w = platform::to_file_system_path(path);
	return ::GetFileAttributes(w.c_str());
}

// Gives a path of from characters or more the \\?\ form: from MAX_PATH, or sooner for a call that
// refuses sooner.
static void make_extended_path(std::wstring& path, const size_t from = MAX_PATH)
{
	if (path.size() < from || path.starts_with(L"\\\\?\\")) return;

	if (path.starts_with(L"\\\\"))
	{
		path.replace(0, 2, L"\\\\?\\UNC\\");
	}
	else
	{
		path.insert(0, L"\\\\?\\");
	}
}

std::wstring platform::to_file_system_path(const core::file_path path)
{
	auto result = core::utf8_to_utf16(path.pack());
	make_extended_path(result);
	return result;
};

std::string platform::to_utf8_file_system_path(const core::file_path path)
{
	return core::utf16_to_utf8(to_file_system_path(path));
}

std::wstring platform::to_shell_path(const core::file_path path)
{
	return core::utf8_to_utf16(path.pack());
}

static std::wstring parse_special_path(const std::string_view sv)
{
	std::wstring result;

	PIDLIST_ABSOLUTE pidl = nullptr;
	constexpr SFGAOF stSFGAOFIn = 0;
	SFGAOF stSFGAOFOut = 0;

	const auto guid = core::utf8_to_utf16(sv);
	wchar_t path[MAX_PATH];

	if (SUCCEEDED(SHParseDisplayName(guid.c_str(), nullptr, &pidl, stSFGAOFIn, &stSFGAOFOut)))
	{
		if (SHGetPathFromIDList(pidl, path))
		{
			result = path;
		}

		CoTaskMemFree(pidl);
	}

	return result;
}

std::wstring platform::to_file_system_path(const core::folder_path path)
{
	auto result = to_shell_path(path);
	make_extended_path(result);
	return result;
}

std::filesystem::path platform::to_stream_path(const core::file_path path)
{
	return {to_file_system_path(path)};
}

std::filesystem::path platform::to_stream_path(const core::folder_path path)
{
	return {to_file_system_path(path)};
}

std::wstring platform::to_shell_path(const core::folder_path path)
{
	if (core::folder_path::is_guid_path(path.text()))
	{
		return parse_special_path(path.text());
	}

	return core::utf8_to_utf16(path.text());
}

void items_data_object::cache(platform::clipboard_image_ptr image)
{
	_image = std::move(image);
}

void items_data_object::cache(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
{
	_files = files;
	_folders = folders;
}

void items_data_object::set_for_move(const bool is_move)
{
	_is_move = is_move;
	_has_preferred_drop = true;
}

static HGLOBAL create_shell_id_list(const std::vector<core::file_path>& files,
                                    const std::vector<core::folder_path>& folders)
{
	std::vector<PUIDLIST_RELATIVE> paths;
	paths.reserve(files.size() + folders.size());
	size_t total_pidl_len = 0;

	for (const auto& path : files)
	{
		paths.emplace_back(ILCreateFromPath(platform::to_shell_path(path).c_str()));
	}

	for (const auto& path : folders)
	{
		paths.emplace_back(ILCreateFromPath(platform::to_shell_path(path).c_str()));
	}

	for (const auto& i : paths)
	{
		total_pidl_len += ILGetSize(i);
	}

	const auto cida_len = sizeof(CIDA) + (paths.size() + 1) * sizeof(uint32_t);

	// TYMED_HGLOBAL requires moveable memory, matching the CF_HDROP medium built below.
	auto* const hGlobal = GlobalAlloc(GHND, static_cast<DWORD>(cida_len + total_pidl_len + sizeof(uint32_t) + 1));

	if (!hGlobal)
	{
		for (const auto& i : paths)
		{
			ILFree(i);
		}

		return nullptr;
	}

	if (auto* pData = static_cast<LPIDA>(GlobalLock(hGlobal)))
	{
		auto index = 0;
		auto pos = static_cast<uint32_t>(cida_len);

		pData->cidl = static_cast<uint32_t>(paths.size());
		pData->aoffset[index] = pos;

		// parent folder
		*std::bit_cast<uint32_t*>(std::bit_cast<uint8_t*>(pData) + pos) = 0;

		pos += static_cast<uint32_t>(sizeof(uint32_t));
		index += 1;

		for (const auto& i : paths)
		{
			const auto cbPidl = ILGetSize(i);
			pData->aoffset[index] = pos;
			CopyMemory(std::bit_cast<uint8_t*>(pData) + pos, i, cbPidl);
			pos += cbPidl;
			index += 1;
		}

		GlobalUnlock(hGlobal);
	}

	for (const auto& i : paths)
	{
		ILFree(i);
	}

	return hGlobal;
}

static std::wstring all_file_system_paths(const std::vector<core::file_path>& files,
                                          const std::vector<core::folder_path>& folders)
{
	std::wstring result;
	constexpr wchar_t delim = 0;

	for (const auto& path : folders)
	{
		result += platform::to_shell_path(path);
		result += delim;
	}

	for (const auto& path : files)
	{
		result += platform::to_shell_path(path);
		result += delim;
	}

	result += delim;
	return result;
}

static HBITMAP dib_to_bitmap(const HGLOBAL dib)
{
	if (!dib) return nullptr;

	auto* const info = static_cast<const BITMAPINFOHEADER*>(GlobalLock(dib));
	if (!info) return nullptr;

	HBITMAP result = nullptr;
	const core::scope_exit unlock([dib] { GlobalUnlock(dib); });

	if (info->biSize >= sizeof(BITMAPINFOHEADER) && info->biBitCount == 32 && info->biCompression == BI_RGB &&
	    info->biWidth > 0 && info->biHeight != 0)
	{
		const auto* const bits = std::bit_cast<const uint8_t*>(info) + info->biSize;
		const auto hdc = GetDC(nullptr);
		if (hdc)
		{
			result = CreateDIBitmap(hdc, info, CBM_INIT, bits, std::bit_cast<const BITMAPINFO*>(info), DIB_RGB_COLORS);
			ReleaseDC(nullptr, hdc);
		}
	}

	return result;
}

static core::sizei bitmap_dimensions(const HBITMAP bitmap)
{
	BITMAP info{};
	if (bitmap && GetObject(bitmap, sizeof(info), &info) == sizeof(info))
	{
		return {info.bmWidth, info.bmHeight};
	}
	return {};
}

static core::sizei dib_dimensions(const HGLOBAL dib)
{
	if (!dib) return {};
	auto* const info = static_cast<const BITMAPINFOHEADER*>(GlobalLock(dib));
	if (!info) return {};
	const core::scope_exit unlock([dib] { GlobalUnlock(dib); });
	return {info->biWidth, std::abs(info->biHeight)};
}

STDMETHODIMP items_data_object::GetData(FORMATETC* pformatetcIn, STGMEDIUM* pmedium)
{
	core::trace(__FUNCTION__);

	if (!pformatetcIn || !pmedium)
	{
		return E_INVALIDARG;
	}
	const auto available = QueryGetData(pformatetcIn);
	if (FAILED(available)) return available;

	try
	{
		const auto has_paths = !_files.empty() || !_folders.empty();

		if (pformatetcIn->cfFormat == CF_DIB || pformatetcIn->cfFormat == CF_BITMAP)
		{
			if (_image)
			{
				const auto dib = image_to_handle(*_image);

				if (pformatetcIn->cfFormat == CF_BITMAP)
				{
					const auto bitmap = dib_to_bitmap(dib);
					GlobalFree(dib);
					if (!bitmap) return E_OUTOFMEMORY;
					pmedium->tymed = TYMED_GDI;
					pmedium->hBitmap = bitmap;
				}
				else
				{
					pmedium->tymed = TYMED_HGLOBAL;
					pmedium->hGlobal = dib;
				}

				pmedium->pUnkForRelease = nullptr;
				return S_OK;
			}
		}

		if (pformatetcIn->cfFormat == clipboard_formats::PNG && _image)
		{
			const auto png = _image->png();
			if (png.empty()) return E_UNEXPECTED;

			auto* const h = GlobalAlloc(GMEM_MOVEABLE, png.size());
			if (!h) return E_OUTOFMEMORY;

			auto* const p = GlobalLock(h);
			if (!p)
			{
				GlobalFree(h);
				return E_OUTOFMEMORY;
			}

			memcpy(p, png.data(), png.size());
			GlobalUnlock(h);

			pmedium->tymed = TYMED_HGLOBAL;
			pmedium->hGlobal = h;
			pmedium->pUnkForRelease = nullptr;
			return S_OK;
		}

		if (_has_preferred_drop && pformatetcIn->cfFormat == clipboard_formats::PREFERREDDROPEFFECT)
		{
			auto* const h = GlobalAlloc(GMEM_ZEROINIT | GMEM_MOVEABLE | GMEM_DDESHARE, sizeof(DWORD));

			if (h)
			{
				auto* const p = static_cast<DWORD*>(GlobalLock(h));
				if (p)
				{
					*p = _is_move ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
					GlobalUnlock(h);

					pmedium->tymed = TYMED_HGLOBAL;
					pmedium->hGlobal = h;
					pmedium->pUnkForRelease = nullptr;

					return S_OK;
				}
				GlobalFree(h);
			}
			else
			{
				return E_OUTOFMEMORY;
			}
		}

		if (pformatetcIn->cfFormat == clipboard_formats::SHELLIDLIST && has_paths)
		{
			pmedium->hGlobal = create_shell_id_list(_files, _folders);
			if (pmedium->hGlobal == nullptr) return E_OUTOFMEMORY;
			pmedium->tymed = TYMED_HGLOBAL;
			pmedium->pUnkForRelease = nullptr;
			return S_OK;
		}

		if (pformatetcIn->cfFormat == CF_HDROP && has_paths)
		{
			const auto paths = all_file_system_paths(_files, _folders);

			// must be double null terminated
			core::assert_true(paths[paths.size() - 1] == 0);
			core::assert_true(paths[paths.size() - 2] == 0);

			const auto len = paths.size();

			// Check for potential integer overflow
			if (len > SIZE_MAX / sizeof(wchar_t) || len * sizeof(wchar_t) > SIZE_MAX - sizeof(DROPFILES))
			{
				core::log(__FUNCTION__, "Path data too large, potential overflow");
				return E_OUTOFMEMORY;
			}

			const auto text_alloc_len = len * sizeof(wchar_t);
			const auto allocLen = sizeof(DROPFILES) + text_alloc_len;

			auto* const h = GlobalAlloc(GMEM_ZEROINIT | GMEM_MOVEABLE | GMEM_DDESHARE, allocLen);

			if (h)
			{
				auto* const p = static_cast<DROPFILES*>(GlobalLock(h));

				if (p)
				{
					p->pFiles = sizeof(DROPFILES);
					p->fWide = 1;

					auto* const fileData = std::bit_cast<wchar_t*>(std::bit_cast<uint8_t*>(p) + sizeof(DROPFILES));
					memcpy_s(fileData, text_alloc_len, paths.data(), text_alloc_len);
					GlobalUnlock(h);

					pmedium->tymed = TYMED_HGLOBAL;
					pmedium->hGlobal = h;
					pmedium->pUnkForRelease = nullptr;
					return S_OK;
				}

				GlobalFree(h);
			}

			return E_OUTOFMEMORY;
		}
	}
	catch (const std::exception& e)
	{
		core::log(__FUNCTION__, e.what());
		return E_UNEXPECTED;
	}

	return DV_E_FORMATETC;
}

STDMETHODIMP items_data_object::GetDataHere(FORMATETC* /*pformatetc*/, STGMEDIUM* /*pmedium*/)
{
	core::trace(__FUNCTION__);
	return E_NOTIMPL;
}

STDMETHODIMP items_data_object::QueryGetData(FORMATETC* pformatetc)
{
	core::trace(__FUNCTION__);
	if (!pformatetc) return E_INVALIDARG;
	if (pformatetc->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
	if (pformatetc->lindex != -1) return DV_E_LINDEX;

	const auto has_paths = !_files.empty() || !_folders.empty();
	const auto format = pformatetc->cfFormat;
	const auto available = ((format == CF_DIB || format == CF_BITMAP) && _image) ||
	                       (format == clipboard_formats::PNG && _image && _image->offers_png()) ||
	                       ((format == CF_HDROP || format == clipboard_formats::SHELLIDLIST) && has_paths) ||
	                       (format == clipboard_formats::PREFERREDDROPEFFECT && _has_preferred_drop);
	if (!available) return DV_E_FORMATETC;
	const auto medium = format == CF_BITMAP ? TYMED_GDI : TYMED_HGLOBAL;
	return (pformatetc->tymed & medium) != 0 ? S_OK : DV_E_TYMED;
}

STDMETHODIMP items_data_object::GetCanonicalFormatEtc(FORMATETC* /*pformatectIn*/, FORMATETC* /*pformatetcOut*/)
{
	core::trace(__FUNCTION__);
	return E_NOTIMPL;
}

STDMETHODIMP items_data_object::SetData(FORMATETC* /*pformatetc*/, STGMEDIUM* /*pmedium*/, BOOL /*fRelease*/)
{
	core::trace(__FUNCTION__);
	return E_NOTIMPL;
}

STDMETHODIMP items_data_object::EnumFormatEtc(const DWORD dwDirection, IEnumFORMATETC** ppenumFormatEtc)
{
	core::trace(__FUNCTION__);
	const auto has_paths = !_files.empty() || !_folders.empty();
	std::vector<FORMATETC> vfmtetc;

	if (ppenumFormatEtc == nullptr) return E_POINTER;

	vfmtetc.clear();

	if (_image)
	{
		vfmtetc.emplace_back(clipboard_formats::Bitmap);
		vfmtetc.emplace_back(clipboard_formats::Dib);
		if (_image->offers_png()) vfmtetc.emplace_back(clipboard_formats::Png);
	}

	if (_has_preferred_drop && _is_move)
	{
		vfmtetc.emplace_back(clipboard_formats::PDE);
	}

	if (has_paths)
	{
		vfmtetc.emplace_back(clipboard_formats::Drop);
		vfmtetc.emplace_back(clipboard_formats::DropShellItems);
	}

#ifdef _DEBUG

	for (auto it = vfmtetc.cbegin(); it != vfmtetc.cend(); ++it)
	{
		wchar_t szBuf[MAX_PATH];

		if (GetClipboardFormatNameW(it->cfFormat, szBuf, MAX_PATH))
		{
			// remaining entries read from "fmt" members
			core::log(__FUNCTION__, std::format("EnumFormatEtc ", core::utf16_to_utf8(szBuf)));
		}
		else
		{
			core::log(__FUNCTION__, "EnumFormatEtc (Unknown)");
		}
	}

#endif //_DEBUG

	*ppenumFormatEtc = nullptr;
	switch (dwDirection)
	{
	case DATADIR_GET: *ppenumFormatEtc = new CEnumFORMATETCImpl(vfmtetc); break;

	case DATADIR_SET:
	default: return E_NOTIMPL;
	}

	return S_OK;
}

STDMETHODIMP items_data_object::DAdvise(FORMATETC* /*pformatetc*/, DWORD /*advf*/, IAdviseSink* /*pAdvSink*/,
                                        DWORD* /*pdwConnection*/)
{
	core::trace(__FUNCTION__);
	return E_NOTIMPL;
}

STDMETHODIMP items_data_object::DUnadvise(DWORD /*dwConnection*/)
{
	core::trace(__FUNCTION__);
	return E_NOTIMPL;
}

STDMETHODIMP items_data_object::EnumDAdvise(IEnumSTATDATA** /*ppenumAdvise*/)
{
	core::trace(__FUNCTION__);
	return E_NOTIMPL;
}

data_object_client::data_object_client(IDataObject* pData) : _pData(pData)
{
}

class clipboard_bitmap_medium final : public platform::clipboard_bitmap
{
	STGMEDIUM _medium{};

public:
	explicit clipboard_bitmap_medium(STGMEDIUM medium) : _medium(medium) {}

	~clipboard_bitmap_medium() override { ReleaseStgMedium(&_medium); }

	clipboard_bitmap_medium(const clipboard_bitmap_medium&) = delete;
	clipboard_bitmap_medium& operator=(const clipboard_bitmap_medium&) = delete;

	platform::file_op_result save(const core::folder_path save_path, const std::string_view name,
	                              const bool as_png) override
	{
		return save_bitmap_info(save_path, name, as_png, _medium.hBitmap);
	}

	// GDI's bitmap holds no alpha of its own, so the picture is opaque.
	core::surface_ptr image() const override
	{
		BITMAP info{};
		if (!_medium.hBitmap || GetObjectW(_medium.hBitmap, sizeof(info), &info) != sizeof(info) ||
		    info.bmWidth <= 0 || info.bmHeight == 0)
			return nullptr;

		const auto width = info.bmWidth;
		const auto height = std::abs(info.bmHeight);
		BITMAPINFO format{};
		format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		format.bmiHeader.biWidth = width;
		format.bmiHeader.biHeight = -height;
		format.bmiHeader.biPlanes = 1;
		format.bmiHeader.biBitCount = 32;
		format.bmiHeader.biCompression = BI_RGB;
		std::vector<uint32_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
		const auto dc = GetDC(nullptr);
		if (!dc) return nullptr;
		const auto rows = GetDIBits(dc, _medium.hBitmap, 0, static_cast<UINT>(height), pixels.data(), &format,
		                            DIB_RGB_COLORS);
		ReleaseDC(nullptr, dc);
		if (rows != height) return nullptr;

		auto surface = std::make_shared<core::surface>();
		surface->alloc(width, height, core::pixel_format::bgra8);
		for (auto y = 0; y < height; ++y)
		{
			auto* const line = reinterpret_cast<uint32_t*>(surface->pixels_line(y));
			const auto* const source = pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
			for (auto x = 0; x < width; ++x) line[x] = source[x] | 0xff000000u;
		}
		return surface;
	}
};

// A picture offered as a PNG file - by a browser, Office or the Snipping Tool, beside a bitmap - is saved as it came,
// alpha and depth included, where the bitmap would lose both. A JPEG asked for is made from the bitmap, when there is
// one beside it.
class clipboard_png final : public platform::clipboard_bitmap
{
	std::vector<uint8_t> _png;
	platform::clipboard_bitmap_ptr _bitmap;

public:
	clipboard_png(std::vector<uint8_t> png, platform::clipboard_bitmap_ptr bitmap) :
		_png(std::move(png)), _bitmap(std::move(bitmap))
	{
	}

	platform::file_op_result save(const core::folder_path save_path, const std::string_view name,
	                              const bool as_png) override
	{
		if (!as_png && _bitmap) return _bitmap->save(save_path, name, false);
		return save_pasted_picture(save_path, name, "png", [this](const core::file_path stage)
		{ return platform::blob_save_to_file({_png.data(), _png.size()}, stage); });
	}

	// The PNG keeps the alpha the bitmap beside it loses; the bitmap is the picture where the PNG will not decode.
	core::surface_ptr image() const override
	{
		if (auto surface = platform::load_image_memory({_png.data(), _png.size()})) return surface;
		return _bitmap ? _bitmap->image() : nullptr;
	}
};

// CF_HDROP blocks come from another process, so pFiles and the double-NUL terminator are validated
// against the actual allocation before anything walks the list.
class locked_drop_files
{
public:
	explicit locked_drop_files(const HGLOBAL h) : _h(h)
	{
		if (!_h) return;

		const auto cb = GlobalSize(_h);
		_drop = static_cast<const DROPFILES*>(GlobalLock(_h));

		if (!_drop) return;

		_locked = true;

		if (cb < sizeof(DROPFILES) || _drop->pFiles < sizeof(DROPFILES) || _drop->pFiles >= cb) return;

		const auto* const list = std::bit_cast<const uint8_t*>(_drop) + _drop->pFiles;
		const auto char_size = _drop->fWide ? sizeof(wchar_t) : sizeof(char);
		const auto count = (cb - _drop->pFiles) / char_size;
		auto zeros = 0;

		for (size_t i = 0; i < count; ++i)
		{
			const auto is_zero = _drop->fWide ? std::bit_cast<const wchar_t*>(list)[i] == 0 : list[i] == 0;

			if (!is_zero)
			{
				zeros = 0;
			}
			else if (++zeros == 2)
			{
				_list = list;
				return;
			}
		}
	}

	~locked_drop_files()
	{
		if (_locked) GlobalUnlock(_h);
	}

	locked_drop_files(const locked_drop_files&) = delete;
	locked_drop_files& operator=(const locked_drop_files&) = delete;

	bool is_valid() const { return _list != nullptr; }
	bool is_wide() const { return _drop->fWide != 0; }
	const wchar_t* wide_list() const { return std::bit_cast<const wchar_t*>(_list); }
	const char* narrow_list() const { return std::bit_cast<const char*>(_list); }

private:
	HGLOBAL _h = nullptr;
	const DROPFILES* _drop = nullptr;
	const uint8_t* _list = nullptr;
	bool _locked = false;
};

bool data_object_client::has_data(FORMATETC* pf) const
{
	return _pData && _pData->QueryGetData(pf) == S_OK;
}

bool data_object_client::has_drop_files() const
{
	return has_data(&clipboard_formats::Drop);
}

bool data_object_client::has_bitmap() const
{
	return has_data(&clipboard_formats::Bitmap) || has_data(&clipboard_formats::Png);
}

DWORD data_object_client::preferred_drop_effect() const
{
	STGMEDIUM stgMedium;
	DWORD result = DROPEFFECT_COPY;

	if (_pData && SUCCEEDED(_pData->GetData(&clipboard_formats::PDE, &stgMedium)))
	{
		auto* const h = stgMedium.hGlobal;
		const auto cb = GlobalSize(h);
		const auto* const p = static_cast<DWORD*>(GlobalLock(h));

		if (p)
		{
			if (cb >= sizeof(DWORD)) result = *p;
			GlobalUnlock(h);
		}

		ReleaseStgMedium(&stgMedium);
	}

	return result;
}

static LCID g_lLangId = MAKELCID(LANG_NEUTRAL, SORT_DEFAULT);

static std::string format_os_error(const DWORD error)
{
	// FormatMessageW leaves the buffer untouched for codes with no system message, which is common
	// for the HRESULT-shaped values passed in here.
	wchar_t sz[1000]{};
	const auto len = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error,
	                                g_lLangId, sz, std::size(sz), nullptr);
	auto result = len == 0 ? std::string{} : core::utf16_to_utf8(sz);
	return result.empty() ? std::string(platform::text().error_unknown) : result;
}

static std::string last_os_error_impl()
{
	std::string result;
	const auto error = GetLastError();

	if (error != 0)
	{
		result = format_os_error(error);
	}

	return result;
}

static std::string shell_error_string(const int e)
{
	switch (e)
	{
	case 0x71: return std::string(platform::text().error_same_file);
	case 0x72: return std::string(platform::text().error_many_src_1_dest);
	case 0x73: return std::string(platform::text().error_diff_dir);
	case 0x74: return std::string(platform::text().error_src_root_dir);
	case 0x75: return std::string(platform::text().error_op_cancelled);
	case 0x76: return std::string(platform::text().error_dest_subtree);
	case 0x78: return std::string(platform::text().error_access_denied_src);
	case 0x79: return std::string(platform::text().error_path_too_deep);
	case 0x7A: return std::string(platform::text().error_many_dest);
	case 0x7C: return std::string(platform::text().error_invalid_files);
	case 0x7D: return std::string(platform::text().error_dest_same_tree);
	case 0x7E: return std::string(platform::text().error_fld_dest_is_file);
	case 0x80: return std::string(platform::text().error_file_dest_is_fld);
	case 0x81: return std::string(platform::text().error_filename_too_long);
	case 0x82: return std::string(platform::text().error_dest_is_cd_rom);
	case 0x83: return std::string(platform::text().error_dest_is_dvd);
	case 0x84: return std::string(platform::text().error_dest_is_cd_record);
	case 0x85: return std::string(platform::text().error_file_too_large);
	case 0x86: return std::string(platform::text().error_src_is_cdrom);
	case 0x87: return std::string(platform::text().error_src_is_dvd);
	case 0x88: return std::string(platform::text().error_src_is_cd_record);
	case 0xB7: return std::string(platform::text().error_max);
	case 0x402: return std::string(platform::text().error_unknown);
	case 0x10000: return std::string(platform::text().error_on_dest);
	case 0x10074: return std::string(platform::text().error_dst_root_dir);
	default: return format_os_error(e);
	}
}

platform::file_op_result to_file_op_result(const int res, const BOOL fAnyOperationsAborted = 0)
{
	static constexpr int FO_CANCELLED = 0x04c7;

	platform::file_op_result result;
	result.code = res == 0 ? platform::file_op_result_code::ok : platform::file_op_result_code::failed;
	if (res == FO_CANCELLED || fAnyOperationsAborted != 0) result.code = platform::file_op_result_code::cancelled;
	if (res != 0) result.error_message = shell_error_string(res);
	return result;
}

static std::wstring shell_destination_multi_string(const core::folder_path target)
{
	auto result = platform::to_shell_path(target);
	result.push_back(L'\0');
	result.push_back(L'\0');
	return result;
}

static std::string shell_destination_multi_string_a(const core::folder_path target)
{
	auto result = core::utf8_cast2(target.text());
	result.push_back('\0');
	result.push_back('\0');
	return result;
}

static platform::file_op_result perform_shell_file_operation(
	SHFILEOPSTRUCTW& shfo, const platform::shell_file_operation_w_fn op = SHFileOperationW)
{
	const auto shell_result = op(&shfo);
	return to_file_op_result(shell_result, shfo.fAnyOperationsAborted);
}

static platform::file_op_result perform_shell_file_operation(
	SHFILEOPSTRUCTA& shfo, const platform::shell_file_operation_a_fn op = SHFileOperationA)
{
	const auto shell_result = op(&shfo);
	return to_file_op_result(shell_result, shfo.fAnyOperationsAborted);
}

static FILEOP_FLAGS shell_delete_flags(const platform::delete_mode mode)
{
	switch (mode)
	{
	case platform::delete_mode::recycle:
		return static_cast<FILEOP_FLAGS>(FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | FOF_SILENT);
	case platform::delete_mode::recycle_where_possible:
		return static_cast<FILEOP_FLAGS>(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT);
	case platform::delete_mode::permanent: break;
	}
	return static_cast<FILEOP_FLAGS>(FOF_NOCONFIRMATION | FOF_SILENT);
}

FILEOP_FLAGS platform::probe_shell_delete_flags(const bool allow_undo)
{
	return shell_delete_flags(allow_undo ? delete_mode::recycle : delete_mode::permanent);
}

FILEOP_FLAGS platform::probe_shell_delete_flags(const delete_mode mode)
{
	return shell_delete_flags(mode);
}

using name_mapping_t = std::unordered_map<core::file_path, core::file_path, core::ihash, core::ieq>;

static core::paths dest_file_list(const core::folder_path target, const wchar_t* const file_list,
                                  const name_mapping_t& name_mapping)
{
	core::paths result;

	if (file_list)
	{
		const auto* sz = file_list;
		const auto* sz_start = sz;

		while (true)
		{
			if (*sz++ == 0)
			{
				auto src_path = core::file_path(core::utf16_to_utf8(std::wstring_view(sz_start, sz - sz_start - 1)));
				auto src_id = target.combine_file(src_path.name());
				const auto found = name_mapping.find(src_id);
				result.files.emplace_back(found == name_mapping.end() ? src_id : found->second);
				sz_start = sz;

				if (*sz == 0) break;
			}
		}
	}

	return result;
}

static core::paths dest_file_list(const core::folder_path target, const char* const file_list,
                                  const name_mapping_t& name_mapping)
{
	core::paths result;

	if (file_list)
	{
		const auto* sz = file_list;
		const auto* sz_start = sz;

		while (true)
		{
			if (*sz++ == 0)
			{
				auto src_path = core::file_path(std::string_view(sz_start, sz - sz_start - 1));
				auto src_id = target.combine_file(src_path.name());
				const auto found = name_mapping.find(src_id);
				result.files.emplace_back(found == name_mapping.end() ? src_id : found->second);
				sz_start = sz;

				if (*sz == 0) break;
			}
		}
	}

	return result;
}

struct HANDLETOMAPPINGSW
{
	UINT uNumberOfMappings;           // Number of mappings in the array.
	LPSHNAMEMAPPINGW lpSHNameMapping; // Pointer to the array of mappings.
};

struct HANDLETOMAPPINGSA
{
	UINT uNumberOfMappings;           // Number of mappings in the array.
	LPSHNAMEMAPPINGA lpSHNameMapping; // Pointer to the array of mappings.
};

static platform::file_op_result perform_hdrop2(HANDLE h, const core::folder_path target, bool is_move)
{
	const locked_drop_files drop(h);
	platform::file_op_result result;

	if (drop.is_valid())
	{
		const auto op_code = static_cast<UINT>(is_move ? FO_MOVE : FO_COPY);

		if (drop.is_wide())
		{
			const auto targetW = shell_destination_multi_string(target);
			const auto* const file_list = drop.wide_list();

			SHFILEOPSTRUCTW shfo =
				{app_wnd(), op_code, file_list, targetW.c_str(), FOF_RENAMEONCOLLISION | FOF_WANTMAPPINGHANDLE,
			     0,         nullptr, nullptr};

			result = perform_shell_file_operation(shfo);

			name_mapping_t name_mapping;
			auto* const s = std::bit_cast<HANDLETOMAPPINGSW*>(shfo.hNameMappings);

			if (s)
			{
				for (auto i = 0u; i < s->uNumberOfMappings; i++)
				{
					const auto& nm = s->lpSHNameMapping[i];
					name_mapping[to_file_path(std::wstring_view{nm.pszOldPath, static_cast<size_t>(nm.cchOldPath)})] =
						to_file_path(std::wstring_view{nm.pszNewPath, static_cast<size_t>(nm.cchNewPath)});
				}
			}

			SHFreeNameMappings(shfo.hNameMappings);

			result.created_files = dest_file_list(target, file_list, name_mapping);
		}
		else
		{
			const auto targetA = shell_destination_multi_string_a(target);
			const auto* const file_list = drop.narrow_list();

			SHFILEOPSTRUCTA shfo =
				{app_wnd(), op_code, file_list, targetA.c_str(), FOF_RENAMEONCOLLISION | FOF_WANTMAPPINGHANDLE,
			     0,         nullptr, nullptr};

			result = perform_shell_file_operation(shfo);

			name_mapping_t name_mapping;
			auto* const s = std::bit_cast<HANDLETOMAPPINGSA*>(shfo.hNameMappings);

			if (s)
			{
				for (auto i = 0u; i < s->uNumberOfMappings; i++)
				{
					const auto& nm = s->lpSHNameMapping[i];
					const auto old_path = core::utf8_cast2(
						std::string_view(nm.pszOldPath, static_cast<size_t>(nm.cchOldPath)));
					const auto new_path = core::utf8_cast2(
						std::string_view(nm.pszNewPath, static_cast<size_t>(nm.cchNewPath)));
					name_mapping[core::file_path(old_path)] = core::file_path(new_path);
				}
			}

			SHFreeNameMappings(shfo.hNameMappings);

			// The list is a double-NUL-terminated multi-string, and dest_file_list walks it as one.
			// Passing it through a std::string first stopped at the first NUL, so every file after
			// the first fell out of the created-file list the caller uses to select what it made.
			result.created_files = dest_file_list(target, file_list, name_mapping);
		}
	}

	return result;
}

platform::file_op_result data_object_client::drop_files(const core::folder_path target,
                                                        const platform::drop_effect effect)
{
	bool is_move = effect == platform::drop_effect::move;

	if (effect == platform::drop_effect::none)
	{
		is_move = preferred_drop_effect() == DROPEFFECT_MOVE;
	}

	STGMEDIUM stgMedium;
	platform::file_op_result result;

	if (_pData && SUCCEEDED(_pData->GetData(&clipboard_formats::Drop, &stgMedium)))
	{
		auto* const h = stgMedium.hGlobal;
		result = perform_hdrop2(h, target, is_move);
		ReleaseStgMedium(&stgMedium);
	}

	return result;
}

core::file_path data_object_client::first_path() const
{
	core::file_path result;
	STGMEDIUM stgMedium;

	if (_pData && SUCCEEDED(_pData->GetData(&clipboard_formats::Drop, &stgMedium)))
	{
		if (const locked_drop_files drop(stgMedium.hGlobal); drop.is_valid())
		{
			result = drop.is_wide() ? to_file_path(drop.wide_list()) : core::file_path(drop.narrow_list());
		}

		ReleaseStgMedium(&stgMedium);
	}

	return result;
}

std::vector<core::file_path> data_object_client::drop_paths() const
{
	std::vector<core::file_path> result;
	STGMEDIUM stgMedium;

	if (_pData && SUCCEEDED(_pData->GetData(&clipboard_formats::Drop, &stgMedium)))
	{
		if (const locked_drop_files drop(stgMedium.hGlobal); drop.is_valid())
		{
			if (drop.is_wide())
			{
				for (const auto* sz = drop.wide_list(); *sz != 0; sz += wcslen(sz) + 1)
				{
					result.emplace_back(to_file_path(sz));
				}
			}
			else
			{
				for (const auto* sz = drop.narrow_list(); *sz != 0; sz += strlen(sz) + 1)
				{
					result.emplace_back(core::file_path(sz));
				}
			}
		}

		ReleaseStgMedium(&stgMedium);
	}

	return result;
}

static platform::drop_effect to_drop_effect(const DWORD dwEffect)
{
	if (dwEffect == DROPEFFECT_COPY)
	{
		return platform::drop_effect::copy;
	}
	if (dwEffect == DROPEFFECT_MOVE)
	{
		return platform::drop_effect::move;
	}
	if (dwEffect == DROPEFFECT_LINK)
	{
		return platform::drop_effect::link;
	}
	return platform::drop_effect::none;
}

data_object_client::description data_object_client::files_description() const
{
	description result;
	STGMEDIUM stgMedium;

	if (_pData && SUCCEEDED(_pData->GetData(&clipboard_formats::Drop, &stgMedium)))
	{
		if (const locked_drop_files drop(stgMedium.hGlobal); drop.is_valid())
		{
			result.count = 1;

			if (drop.is_wide())
			{
				const auto* sz = drop.wide_list();
				result.first_name = core::utf16_to_utf8(sz);
				result.has_readonly |= (file_attributes(to_folder_path(sz)) & FILE_ATTRIBUTE_READONLY) != 0;

				while (sz[0] != 0 || sz[1] != 0)
				{
					if (*sz++ == 0)
					{
						++result.count;
					}
				}
			}
			else
			{
				const auto* sz = drop.narrow_list();
				result.first_name = core::utf8_cast(sz);
				result.has_readonly |= (file_attributes(core::folder_path(sz)) & FILE_ATTRIBUTE_READONLY) != 0;

				while (sz[0] != 0 || sz[1] != 0)
				{
					if (*sz++ == 0)
					{
						++result.count;
					}
				}
			}
		}

		ReleaseStgMedium(&stgMedium);
	}

	result.preferred_drop_effect = to_drop_effect(preferred_drop_effect());
	return result;
}

platform::file_op_result data_object_client::save_bitmap(const core::folder_path save_path, const std::string_view name,
                                                         const bool as_png)
{
	const auto bitmap = capture_bitmap();
	return bitmap ? bitmap->save(save_path, name, as_png) : platform::file_op_result{};
}

platform::clipboard_bitmap_ptr data_object_client::capture_bitmap()
{
	platform::clipboard_bitmap_ptr bitmap;
	STGMEDIUM stgMedium{};
	const HRESULT hr = _pData ? _pData->GetData(&clipboard_formats::Bitmap, &stgMedium) : E_POINTER;

	if (SUCCEEDED(hr) && stgMedium.tymed == TYMED_GDI && stgMedium.hBitmap)
	{
		bitmap = std::make_shared<clipboard_bitmap_medium>(stgMedium);
	}
	else if (SUCCEEDED(hr))
	{
		ReleaseStgMedium(&stgMedium);
	}

	// The PNG is copied out now: the source may change the clipboard before the picture is saved.
	STGMEDIUM png_medium{};
	if (_pData && SUCCEEDED(_pData->GetData(&clipboard_formats::Png, &png_medium)))
	{
		std::vector<uint8_t> png;

		if (png_medium.tymed == TYMED_HGLOBAL && png_medium.hGlobal)
		{
			const auto size = GlobalSize(png_medium.hGlobal);
			if (const auto* const bytes = static_cast<const uint8_t*>(GlobalLock(png_medium.hGlobal)))
			{
				png.assign(bytes, bytes + png_file_size({bytes, size}));
				GlobalUnlock(png_medium.hGlobal);
			}
		}

		ReleaseStgMedium(&png_medium);
		if (!png.empty()) return std::make_shared<clipboard_png>(std::move(png), std::move(bitmap));
	}

	return bitmap;
}

core::file_path platform::resolve_link(const core::file_path path)
{
	ComPtr<IShellLink> psl;
	core::file_path result;

	if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(psl.GetAddressOf()))))
	{
		ComPtr<IPersistFile> ppf;

		if (SUCCEEDED(psl.As(&ppf)))
		{
			// IPersistFile is a Shell binding and rejects the \\?\ prefix.
			const auto link = to_shell_path(path);

			if (ppf && SUCCEEDED(ppf->Load(link.c_str(), STGM_READ)))
			{
				wchar_t result_path[MAX_PATH];
				const auto success = SUCCEEDED(psl->GetPath(result_path, MAX_PATH, nullptr, 0));
				if (success) result = to_file_path(result_path);
			}
		}
	}

	return result;
}

std::string platform::OS()
{
#pragma warning(push)
#pragma warning(disable : 4996)
	OSVERSIONINFO osvi = {};
	osvi.dwOSVersionInfoSize = sizeof(OSVERSIONINFO);
	GetVersionEx(&osvi);
#pragma warning(pop)

	// make up major for windows 11
	if (osvi.dwMajorVersion == 10 && osvi.dwBuildNumber >= 22000)
	{
		osvi.dwMajorVersion = 11;
	}

	char result[64];
	sprintf_s(result, "%u.%u", osvi.dwMajorVersion, osvi.dwMinorVersion);
	return core::utf8_cast2(result);
}

static platform::machine_arch to_machine_arch(const USHORT image_file_machine)
{
	switch (image_file_machine)
	{
	case IMAGE_FILE_MACHINE_I386: return platform::machine_arch::x86;
	case IMAGE_FILE_MACHINE_AMD64: return platform::machine_arch::x64;
	case IMAGE_FILE_MACHINE_ARMNT: return platform::machine_arch::arm32;
	case IMAGE_FILE_MACHINE_ARM64: return platform::machine_arch::arm64;
	case IMAGE_FILE_MACHINE_UNKNOWN: return platform::machine_arch::unknown;
	default: return platform::machine_arch::other;
	}
}

// The build's own target, which is a compile-time fact and cannot be got wrong at runtime.
static platform::machine_arch process_arch()
{
#if defined(_M_ARM64) || defined(__aarch64__)
	return platform::machine_arch::arm64;
#elif defined(_M_ARM) || defined(__arm__)
	return platform::machine_arch::arm32;
#elif defined(_M_X64) || defined(__x86_64__)
	return platform::machine_arch::x64;
#elif defined(_M_IX86) || defined(__i386__)
	return platform::machine_arch::x86;
#else
	return platform::machine_arch::other;
#endif
}

// The *native* machine, which is the whole point of the field: a 32-bit process on a 64-bit machine
// is the number that decides whether the 32-bit build is still earning its place, and asking the
// process is what makes that question unanswerable. IsWow64Process2 is Windows 10 1511 and later, so
// an older system answers unknown rather than a guess.
static platform::machine_arch native_machine_arch()
{
	using pfnIsWow64Process2 = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);

	if (const auto kernel = GetModuleHandleW(L"kernel32.dll"))
	{
		if (const auto fn = std::bit_cast<pfnIsWow64Process2>(GetProcAddress(kernel, "IsWow64Process2")))
		{
			USHORT process_machine = IMAGE_FILE_MACHINE_UNKNOWN;
			USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;

			if (fn(GetCurrentProcess(), &process_machine, &native_machine))
			{
				return to_machine_arch(native_machine);
			}
		}
	}

	// Without IsWow64Process2 the native machine still has an honest source: GetNativeSystemInfo
	// reports the machine rather than the process, and it is correct under emulation, which is the
	// case worth knowing about. It exists on every supported Windows, so this is a fallback in
	// availability only.
	SYSTEM_INFO info = {};
	GetNativeSystemInfo(&info);

	switch (info.wProcessorArchitecture)
	{
	case PROCESSOR_ARCHITECTURE_INTEL: return platform::machine_arch::x86;
	case PROCESSOR_ARCHITECTURE_AMD64: return platform::machine_arch::x64;
	case PROCESSOR_ARCHITECTURE_ARM: return platform::machine_arch::arm32;
	case PROCESSOR_ARCHITECTURE_ARM64: return platform::machine_arch::arm64;
	case PROCESSOR_ARCHITECTURE_UNKNOWN: return platform::machine_arch::unknown;
	// The call answered with a machine this field has no member for, which is precisely what other
	// is for. Booking it as unknown would hide it among the readings that were never taken.
	default: return platform::machine_arch::other;
	}
}

platform::os_release windows_release()
{
#pragma warning(push)
#pragma warning(disable : 4996)
	OSVERSIONINFO osvi = {};
	osvi.dwOSVersionInfoSize = sizeof(OSVERSIONINFO);
	const auto read = GetVersionEx(&osvi) != 0;
#pragma warning(pop)

	// A reading we could not take is unknown, not other: other is the signal that the field has run
	// out of room, and a failed call booked there would look like one.
	if (!read || osvi.dwMajorVersion == 0) return platform::os_release::unknown;

	if (osvi.dwMajorVersion > 10) return platform::os_release::windows_later;

	if (osvi.dwMajorVersion == 10)
	{
		return osvi.dwBuildNumber >= 22000 ? platform::os_release::windows_11 : platform::os_release::windows_10;
	}

	// 6.0 is Vista and 6.2 is Windows 8.0. Neither has a value, and folding them into a neighbour
	// would fix a wrong meaning permanently - a value's meaning is fixed once assigned.
	if (osvi.dwMajorVersion == 6)
	{
		if (osvi.dwMinorVersion >= 3) return platform::os_release::windows_8_1;
		if (osvi.dwMinorVersion == 1) return platform::os_release::windows_7;
	}

	return platform::os_release::other;
}

// Where the running binary came from. The Store package is a full-trust desktop-bridge app, so
// nothing about its behaviour marks it out - only its install location does.
static platform::package_kind installed_package()
{
#ifdef WINSTORE
	return platform::package_kind::microsoft_store;
#else
	const auto app_folder = platform::known_path(platform::known_folder::running_app_folder);

	if (app_folder.is_empty()) return platform::package_kind::unknown;

	// The desktop installer puts the application in %LOCALAPPDATA%\<application>; anything running
	// from anywhere else was unpacked by hand. The boundary matters: a plain prefix compare reads
	// %LOCALAPPDATA%\<application>Portable as an install.
	const auto installed_root = platform::known_path(platform::known_folder::app_data);

	// A root we could not read is unknown, not portable. path_from_csidl fabricates a relative path
	// when the shell lookup fails, so an unqualified root means the comparison never happened -
	// booking that as portable would report every install on such a machine as unpacked by hand.
	if (!installed_root.is_qualified()) return platform::package_kind::unknown;

	const std::string_view app_text = app_folder.text();
	const std::string_view root_text = installed_root.text();

	if (core::path_text_starts(app_text, root_text) &&
	    (app_text.size() == root_text.size() || core::is_path_sep(app_text[root_text.size()])))
	{
		return platform::package_kind::installer;
	}

	return platform::package_kind::portable;
#endif
}

platform::environment_facts platform::environment()
{
	platform::environment_facts result;
	result.family = platform::os_family::windows;
	result.release = windows_release();
	result.process = process_arch();
	result.machine = native_machine_arch();
	result.package = installed_package();
	return result;
}

std::string platform::user_name()
{
	constexpr int size = 200;
	wchar_t w[size]{};
	DWORD len = size;

	if (!GetUserName(w, &len))
	{
		core::log(__FUNCTION__, last_os_error());
		return {};
	}

	return core::utf16_to_utf8(w);
}

std::string platform::last_os_error()
{
	return last_os_error_impl();
}

std::string platform::file_write_error(const core::file_path path)
{
	// Probe write access the same way a metadata writer would: open the existing file for
	// writing with no sharing. This surfaces the concrete, OS-localised reason - most often a
	// sharing violation ("being used by another process") from an AV scanner, search indexer,
	// cloud sync, or the app's own handle - instead of an opaque toolkit error (#231).
	const auto w = to_file_system_path(path);
	const auto h = CreateFileW(w.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

	if (h == INVALID_HANDLE_VALUE)
	{
		return format_os_error(GetLastError());
	}

	CloseHandle(h);
	return {};
}

bool platform::wait_for_unlocked_write(const core::file_path path)
{
	// A reader started by an earlier edit can still hold the file when the next write arrives. Only a
	// sharing or lock violation is worth waiting on; anything else will not clear by waiting.
	const auto w = to_file_system_path(path);

	for (auto attempt = 0; attempt < 5; ++attempt)
	{
		const auto h = CreateFileW(w.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

		if (h != INVALID_HANDLE_VALUE)
		{
			CloseHandle(h);
			return true;
		}

		const auto last_error = GetLastError();

		if (last_error != ERROR_SHARING_VIOLATION && last_error != ERROR_LOCK_VIOLATION)
		{
			return false;
		}

		Sleep(50 * (attempt + 1));
	}

	return false;
}

static platform::file_op_result last_op_result(const BOOL res)
{
	platform::file_op_result result;

	if (res == 0)
	{
		const auto error = GetLastError();
		result.code = error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS
		                  ? platform::file_op_result_code::already_exists
		                  : platform::file_op_result_code::failed;
		result.error_message = last_os_error_impl();
	}
	else
	{
		result.code = platform::file_op_result_code::ok;
	}

	return result;
}

platform::file_op_result platform::delete_file(const core::file_path path)
{
	const auto result = os::delete_file(path.pack());
	return file_operation_result(result);
}

platform::file_op_result platform::make_file_writable(const core::file_path path)
{
	const auto w = to_file_system_path(path);
	const auto attributes = GetFileAttributesW(w.c_str());

	if (attributes == INVALID_FILE_ATTRIBUTES)
	{
		return last_op_result(FALSE);
	}

	if ((attributes & FILE_ATTRIBUTE_READONLY) == 0)
	{
		return {file_op_result_code::ok};
	}

	return last_op_result(SetFileAttributesW(w.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY));
}

platform::file_op_result platform::set_file_attributes(const core::file_path path,
                                                       const std::optional<uint64_t> modified,
                                                       const std::optional<bool> readonly)
{
	const auto w = to_file_system_path(path);
	const auto current = GetFileAttributesW(w.c_str());
	if (current == INVALID_FILE_ATTRIBUTES) return last_op_result(FALSE);

	if (modified)
	{
		auto* const handle = CreateFileW(w.c_str(), FILE_WRITE_ATTRIBUTES,
		                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		                                 (current & FILE_ATTRIBUTE_DIRECTORY) ? FILE_FLAG_BACKUP_SEMANTICS
		                                                                      : FILE_ATTRIBUTE_NORMAL,
		                                 nullptr);
		if (handle == INVALID_HANDLE_VALUE) return last_op_result(FALSE);
		FILETIME time = {};
		time.dwLowDateTime = static_cast<DWORD>(*modified);
		time.dwHighDateTime = static_cast<DWORD>(*modified >> 32);
		const auto success = SetFileTime(handle, nullptr, nullptr, &time);
		const auto error = success ? ERROR_SUCCESS : GetLastError();
		CloseHandle(handle);
		if (!success)
		{
			SetLastError(error);
			return last_op_result(FALSE);
		}
	}

	if (readonly)
	{
		auto attributes = current;
		if (*readonly) attributes |= FILE_ATTRIBUTE_READONLY;
		else attributes &= ~FILE_ATTRIBUTE_READONLY;
		if (!SetFileAttributesW(w.c_str(), attributes)) return last_op_result(FALSE);
	}

	return {file_op_result_code::ok};
}

std::optional<double> platform::file_age_seconds(const core::file_path path)
{
	const auto attributes = file_attributes(path);
	if (!attributes.exists()) return {};

	FILETIME now = {};
	GetSystemTimeAsFileTime(&now);
	const auto current = (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
	if (current <= attributes.modified) return 0.0;
	return static_cast<double>(current - attributes.modified) / 10'000'000.0;
}

platform::file_op_result platform::copy_file(const core::file_path existing, const core::file_path destination,
                                             const bool fail_if_exists, const bool can_create_folder)
{
	if (can_create_folder && !platform::exists(destination.folder()))
	{
		const auto cf_res = create_folder(destination.folder());

		if (!cf_res.success())
		{
			return cf_res;
		}
	}

	const auto result = os::copy_file(existing.pack(), destination.pack(), fail_if_exists);
	return file_operation_result(result);
}

platform::file_op_result platform::move_file(const core::file_path existing, const core::file_path destination,
                                             const bool fail_if_exists)
{
	return move_file(existing, destination, fail_if_exists, true);
}

platform::file_op_result platform::move_file(const core::file_path existing, const core::file_path destination,
                                             const bool fail_if_exists, const bool allow_copy)
{
	return file_operation_result(os::move_file(existing.pack(), destination.pack(), fail_if_exists, allow_copy));
}

platform::file_op_result platform::move_file(const core::folder_path existing, const core::folder_path destination)
{
	const auto result = os::move_file(existing.text(), destination.text(), true);
	return file_operation_result(result);
}

// Commit any buffered writes for a file to the underlying volume. On network
// drives (SMB) writes are held in a write-behind cache; if we swap the file in
// before those bytes reach the server the destination can look unchanged even
// though every call "succeeded". Flushing here makes the replace durable.
// See issue #207 (updates to files on network drives do not always update).
static platform::file_op_result flush_file_to_disk(const core::file_path path)
{
	const auto w = platform::to_file_system_path(path);
	auto* const h = CreateFileW(w.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
	                            FILE_ATTRIBUTE_NORMAL, nullptr);

	if (h == INVALID_HANDLE_VALUE)
	{
		return platform::replacement_flush_result(false, format_os_error(GetLastError()));
	}

	const auto flushed = FlushFileBuffers(h) != 0;
	const auto flush_error = flushed ? ERROR_SUCCESS : GetLastError();
	CloseHandle(h);
	return platform::replacement_flush_result(flushed, flushed ? std::string{} : format_os_error(flush_error));
}

platform::file_op_result platform::replacement_flush_result(const bool flushed, std::string error_message)
{
	file_op_result result;
	result.code = flushed ? file_op_result_code::ok : file_op_result_code::failed;
	result.error_message = std::move(error_message);
	return result;
}

// Build the extended-length form of a path ("\\?\C:\..." for a drive, "\\?\UNC\server\share\..."
// for a UNC path). SetFileInformationByHandle with FILE_RENAME_INFO wants a fully-qualified target
// in this form; a plain "\\server\share\..." UNC target is rejected with ERROR_INVALID_NAME (123).
// Verified on Synology SMB3 (tmp/nas_rename_probe.py). Idempotent if already extended.
static std::wstring to_extended(const std::wstring& p)
{
	if (p.rfind(LR"(\\?\)", 0) == 0)
	{
		return p; // already extended
	}

	if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\')
	{
		return LR"(\\?\UNC\)" + p.substr(2); // \\server\share\... -> \\?\UNC\server\share\...
	}

	return LR"(\\?\)" + p; // C:\... -> \\?\C:\...
}

// Rename an open handle's file to targetW via SetFileInformationByHandle(FileRenameInfo), retrying
// the transient oplock/lease-break errors seen on a just-written SMB destination. Returns true on
// success; on failure last_error holds the final GetLastError().
static bool rename_by_handle(const HANDLE h, const std::wstring& targetW, const bool replace_if_exists,
                             DWORD& last_error, const std::function<platform::file_op_result()>& precondition,
                             platform::file_op_result& precondition_result)
{
	const auto name_bytes = targetW.size() * sizeof(wchar_t);
	std::vector<uint8_t> buffer(sizeof(FILE_RENAME_INFO) + name_bytes);
	auto* const info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
	info->ReplaceIfExists = replace_if_exists ? TRUE : FALSE;
	info->RootDirectory = nullptr;
	info->FileNameLength = static_cast<DWORD>(name_bytes);
	memcpy(info->FileName, targetW.c_str(), name_bytes);

	last_error = ERROR_SUCCESS;

	for (auto attempt = 0; attempt < 5; ++attempt)
	{
		if (precondition)
		{
			precondition_result = precondition();
			if (precondition_result.failed()) return false;
		}

		if (SetFileInformationByHandle(h, FileRenameInfo, info, static_cast<DWORD>(buffer.size())) != 0)
		{
			return true;
		}

		last_error = GetLastError();

		if (last_error != ERROR_SHARING_VIOLATION && last_error != ERROR_LOCK_VIOLATION &&
		    last_error != ERROR_ACCESS_DENIED)
		{
			break;
		}

		Sleep(50 * (attempt + 1));
	}

	return false;
}

// Replace `destination` with `existing` (a freshly-written temp file in the same folder). This is a
// clean-room reimplementation of ReplaceFileW's swap, used uniformly for local and network paths.
//
// Rather than call the Win32 ReplaceFileW (which cannot hand back an open handle and, on some SMB
// servers, leaves the caller reading a stale by-name data cache after the swap), we rename the
// replacement into place THROUGH a retained handle and return that same still-open, cache-coherent
// handle. The caller re-scans the edited file through this handle instead of a fresh by-name open,
// which is what fixes the SMB read-after-write staleness (proven in tmp/nas_handle_rename_test.py).
//
// Like ReplaceFileW we preserve ONLY the destination's creation time, set on the replacement BEFORE
// the rename. If the handle path cannot run (e.g. a filesystem that rejects rename-by-handle, or a
// read-only / reparse-point target) we fall back to MoveFileEx (which returns no coherent handle).
platform::file_op_result platform::replace_file(const core::file_path destination, const core::file_path existing,
                                                const bool create_originals,
                                                const std::optional<file_attributes_t> expected_destination)
{
	// Make sure the replacement's contents are actually on the volume before we swap it in
	// (network write-behind cache); this is what makes updates stick on network drives (issue #207).
	if (const auto flush_result = flush_file_to_disk(existing); flush_result.failed())
	{
		return flush_result;
	}

	// A failed query is not proof of absence: a share that dropped, or a denied query, leaves the
	// destination there, and treating it as absent skipped the backup that was asked for while the
	// rename below replaced the file anyway.
	const auto destination_presence = test_replace_destination_presence ? test_replace_destination_presence(destination)
	                                                                    : file_attributes(destination).presence;

	if (create_originals && destination_presence == file_presence::unknown)
	{
		file_op_result result;
		result.code = file_op_result_code::failed;
		result.error_message = std::format("Could not check {} before replacing it", destination.str());
		core::log(__FUNCTION__, result.error_message);
		return result;
	}

	const auto destination_exists = destination_presence == file_presence::found;

	core::file_path backup;

	if (destination_exists && create_originals)
	{
		const auto base_name = std::string(destination.file_name_without_extension()) + ".original"s;
		const auto extension = destination.extension();

		// A requested backup is part of the contract, so keep uniquifying instead of silently replacing
		// the destination with no new recovery point when an earlier .original is already there.
		for (auto attempt = 0; attempt < 1000 && backup.is_empty(); ++attempt)
		{
			const auto name = attempt == 0 ? base_name : std::format("{}.{}", base_name, attempt);
			const auto candidate = core::file_path(existing.folder(), name, extension);

			if (!platform::exists(candidate))
			{
				backup = candidate;
			}
		}

		if (backup.is_empty())
		{
			file_op_result result;
			result.code = file_op_result_code::failed;
			result.error_message = std::format("Could not create a backup of {}", destination.str());
			core::log(__FUNCTION__, result.error_message);
			return result;
		}
	}

	// A requested backup is part of the operation's contract. Create it before opening or renaming
	// the replacement so failure leaves both the destination and edited temporary file untouched.
	if (!backup.is_empty())
	{
		if (const auto backup_result = copy_file(destination, backup, true, false); backup_result.failed())
		{
			return backup_result;
		}
	}

	const auto existingW = to_extended(to_file_system_path(existing));
	const auto destinationW = to_extended(to_file_system_path(destination));
	const auto destination_changed = [&]
	{
		file_op_result result{file_op_result_code::ok};
		if (!expected_destination) return result;

		auto* const dh = CreateFileW(destinationW.c_str(), FILE_READ_ATTRIBUTES | DELETE,
		                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		                             FILE_FLAG_BACKUP_SEMANTICS, nullptr);

		if (dh == INVALID_HANDLE_VALUE)
		{
			result.code = file_op_result_code::already_exists;
			result.error_message = std::format("Destination changed since review: {}", destination.str());
			return result;
		}

		FILETIME modified{};
		LARGE_INTEGER size{};
		const auto ok = GetFileTime(dh, nullptr, nullptr, &modified) && GetFileSizeEx(dh, &size);
		CloseHandle(dh);

		if (!ok || ft_to_ts(modified) != expected_destination->modified ||
		    static_cast<uint64_t>(size.QuadPart) != expected_destination->size)
		{
			result.code = file_op_result_code::already_exists;
			result.error_message = std::format("Destination changed since review: {}", destination.str());
		}

		return result;
	};

	// Preserve the destination's creation time (ReplaceFileW semantics). Also decide whether the
	// handle-rename path is applicable: skip it for read-only or reparse-point (symlink/junction)
	// targets, which ReplaceFileW itself refuses - let the move fallback surface the same outcome.
	FILETIME dst_creation{};
	bool have_creation = false;
	bool can_handle_rename = true;

	if (destination_exists)
	{
		const auto dst_attr = GetFileAttributesW(destinationW.c_str());

		if (dst_attr == INVALID_FILE_ATTRIBUTES ||
		    (dst_attr & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0)
		{
			can_handle_rename = false;
		}
		else
		{
			auto* const dh = CreateFileW(destinationW.c_str(), FILE_READ_ATTRIBUTES,
			                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			                             FILE_FLAG_BACKUP_SEMANTICS, nullptr);
			if (dh != INVALID_HANDLE_VALUE)
			{
				have_creation = GetFileTime(dh, &dst_creation, nullptr, nullptr) != 0;
				CloseHandle(dh);
			}
		}
	}

	if (can_handle_rename)
	{
		// Open the replacement with DELETE (to rename it via SetFileInformationByHandle),
		// GENERIC_READ (so the caller can read it back through this handle), and
		// FILE_WRITE_ATTRIBUTES (to stamp the preserved creation time). Share every mode so a
		// concurrent oplock/lease break can proceed.
		auto* h = CreateFileW(existingW.c_str(), GENERIC_READ | DELETE | FILE_WRITE_ATTRIBUTES,
		                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		                      FILE_ATTRIBUTE_NORMAL, nullptr);

		if (h != INVALID_HANDLE_VALUE)
		{
			if (have_creation)
			{
				SetFileTime(h, &dst_creation, nullptr, nullptr);
			}

			DWORD rename_error = ERROR_SUCCESS;

			file_op_result precondition_result{file_op_result_code::ok};
			if (rename_by_handle(h, destinationW, true, rename_error, destination_changed, precondition_result))
			{
				file_op_result result;
				result.code = file_op_result_code::ok;

				// Authoritative modified time read back through the (renamed) handle. The caller
				// uses this as both file_modified and metadata_scanned so a later background
				// rescan is a no-op.
				FILETIME modified{};
				if (GetFileTime(h, nullptr, nullptr, &modified))
				{
					result.modified = ft_to_ts(modified);
				}

				// The rename needed DELETE access, and holding it blocks any later by-path reader
				// that does not itself share DELETE - LibRaw's RAW open is one. ReOpenFile drops
				// the access without a by-name reopen, so the handle stays cache-coherent.
				auto* const read_only = ReOpenFile(h, GENERIC_READ,
				                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);

				if (read_only != INVALID_HANDLE_VALUE)
				{
					CloseHandle(h);
					h = read_only;
				}

				result.coherent_handle = make_file_from_handle(h); // takes ownership of h
				return result;
			}

			if (precondition_result.failed())
			{
				CloseHandle(h);
				return precondition_result;
			}

			CloseHandle(h);
			core::log(__FUNCTION__, std::format("rename-by-handle failed with error {}, falling back to move",
			                                    static_cast<uint32_t>(rename_error)));
		}
	}

	// Fallback: MoveFileEx (no coherent handle). Move the replacement into place with write-through
	// so the new file is committed on network drives.
	if (const auto precondition_result = destination_changed(); precondition_result.failed())
	{
		return precondition_result;
	}

	const auto move_result = last_op_result(MoveFileExW(existingW.c_str(), destinationW.c_str(),
	                                                    MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH |
	                                                        (destination_exists ? MOVEFILE_REPLACE_EXISTING : 0)));

	// Preserve the replaced file's creation time on the fallback path too (ReplaceFileW semantics).
	// MoveFileEx gives the destination the replacement's creation time, so restore the captured one.
	if (move_result.success() && have_creation)
	{
		auto* const rh = CreateFileW(destinationW.c_str(), FILE_WRITE_ATTRIBUTES,
		                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		                             FILE_FLAG_BACKUP_SEMANTICS, nullptr);
		if (rh != INVALID_HANDLE_VALUE)
		{
			SetFileTime(rh, &dst_creation, nullptr, nullptr);
			CloseHandle(rh);
		}
	}

	return move_result;
}

bool platform::exists(const core::folder_path path)
{
	const auto attributes = os::query_file(path.text());
	return attributes.exists() && attributes.directory;
}

bool platform::exists(const core::file_path path)
{
	const auto attributes = os::query_file(path.pack());
	return attributes.exists() && !attributes.directory;
}

// SHCreateDirectoryExW refused a relative path; CreateDirectoryW would make one in the current directory.
static bool is_qualified_path(const std::wstring_view w)
{
	const auto slash = [](const wchar_t c)
	{
		return c == L'\\' || c == L'/';
	};
	return w.size() > 2 && ((slash(w[0]) && slash(w[1])) || (w[1] == L':' && slash(w[2])));
}

platform::file_op_result platform::create_folder(const core::folder_path path)
{
	file_op_result result;

	if (platform::exists(path))
	{
		result.code = file_op_result_code::ok;
		return result;
	}

	const auto parent = path.parent();

	// A server's name, or a single relative segment, is its own parent: there is nothing above it to
	// create, and asking again would recurse until the stack ran out.
	if (parent != path && !parent.is_root() && !platform::exists(parent))
	{
		auto parent_result = create_folder(parent);

		if (parent_result.failed())
		{
			return parent_result;
		}
	}

	// CreateDirectoryW takes the \\?\ form a long path needs, where the shell's SHCreateDirectoryExW
	// stopped short. It needs it 12 characters before MAX_PATH: without it, a folder must leave room for
	// an 8.3 name inside, so one of 248 characters or more is refused.
	const auto shell_path = to_shell_path(path);

	if (!is_qualified_path(shell_path))
	{
		result.error_message = format_os_error(ERROR_BAD_PATHNAME);
		return result;
	}

	const auto operation = os::create_folder(path.text());
	if (operation.success())
	{
		result.code = file_op_result_code::ok;
		return result;
	}

	const auto error = operation.error;

	// Made meanwhile by another thread or process is made.
	if (error == ERROR_ALREADY_EXISTS && platform::exists(path))
	{
		result.code = file_op_result_code::ok;
	}
	else
	{
		result.error_message = format_os_error(error);
	}

	if (result.error_message.empty()) result.error_message = operation.diagnostic;
	if (result.failed()) result.error = {static_cast<int>(operation.error), std::system_category()};
	return result;
}

bool platform::is_writable(const core::folder_path path)
{
	if (path.is_empty() || !exists(path))
	{
		return false;
	}

	// Directory attributes do not reflect ACL-based denial (a Store package folder looks normal),
	// so the only reliable probe is creating a file. The handle deletes itself when closed.
	for (auto attempt = 0; attempt < 32; ++attempt)
	{
		const auto pid = static_cast<uint32_t>(GetCurrentProcessId());
		const auto name = attempt == 0 ? std::format("df-write-probe-{:08x}.tmp", pid)
		                               : std::format("df-write-probe-{:08x}-{}.tmp", pid, attempt);
		const auto w = to_file_system_path(path.combine_file(name));
		const auto h = CreateFileW(w.c_str(), GENERIC_WRITE, FILE_SHARE_DELETE, nullptr, CREATE_NEW,
		                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);

		if (h != INVALID_HANDLE_VALUE)
		{
			CloseHandle(h);
			return true;
		}

		const auto error = GetLastError();
		if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return false;
	}

	return false;
}

bool platform::open(const core::file_path path)
{
	if (detail::agent_skips_opening(path.str())) return false;
	const auto w = to_file_system_path(path);
	return ShellExecute(app_wnd(), L"open", w.c_str(), L"", L"", SW_SHOWNORMAL) >
	       std::bit_cast<HINSTANCE>(static_cast<uintptr_t>(32));
}

bool platform::open(const std::string_view path)
{
	if (detail::agent_skips_opening(path)) return false;
	const auto w = core::utf8_to_utf16(path);
	return ShellExecute(app_wnd(), L"open", w.c_str(), L"", L"", SW_SHOWNORMAL) >
	       std::bit_cast<HINSTANCE>(static_cast<uintptr_t>(32));
}

// Resolves an executable in the Windows directory to an absolute path so CreateProcess never falls
// back to searching the current directory for it (untrusted search path, CWE-426).
static std::wstring windows_dir_executable_path(const std::wstring_view name)
{
	wchar_t dir[MAX_PATH]{};
	const auto len = GetWindowsDirectoryW(dir, std::size(dir));
	if (len == 0 || len >= std::size(dir)) return {};
	return std::wstring(dir, len) + L'\\' + std::wstring(name);
}

// application_path may be empty only for a caller-supplied command line that names its own
// executable; every in-app launch passes an absolute path.
static bool run_command_line(const std::wstring& application_path, const std::wstring& command_line)
{
	PROCESS_INFORMATION pi = {};
	STARTUPINFO si = {};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_SHOWNORMAL;

	// CreateProcess is documented to modify lpCommandLine, so hand it a mutable copy.
	std::vector<wchar_t> mutable_command_line(command_line.cbegin(), command_line.cend());
	mutable_command_line.push_back(0);

	if (CreateProcess(application_path.empty() ? nullptr : application_path.c_str(), mutable_command_line.data(),
	                  nullptr, nullptr, FALSE, CREATE_DEFAULT_ERROR_MODE, nullptr, nullptr, &si, &pi))
	{
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
		return true;
	}

	core::log(__FUNCTION__, platform::last_os_error());
	return false;
}

bool platform::run(const std::string_view cmd)
{
	if (detail::agent_skips_opening(cmd)) return false;
	return run_command_line({}, core::utf8_to_utf16(cmd));
}

bool platform::run(const core::file_path exe, const std::string_view cmd)
{
	if (exe.is_empty() || detail::agent_skips_opening(exe.str())) return false;
	return run_command_line(to_file_system_path(exe), core::utf8_to_utf16(cmd));
}

// The program's own name first, as CreateProcess's command line has it, and each argument quoted for the parser
// that splits it again.
bool platform::launch(const core::file_path exe, const std::span<const std::string> arguments)
{
	if (exe.is_empty() || detail::agent_skips_opening(exe.str())) return false;
	auto command_line = quote_command_arg(exe.str());
	for (const auto& argument : arguments)
	{
		if (argument.find('\0') != std::string::npos) return false;
		command_line += ' ';
		command_line += quote_command_arg(argument);
	}
	return run_command_line(to_file_system_path(exe), core::utf8_to_utf16(command_line));
}

static bool run_explorer(const std::wstring& path)
{
	const auto explorer = windows_dir_executable_path(L"explorer.exe");
	if (explorer.empty()) return false;
	return run_command_line(explorer, L"\""s + explorer + L"\" /select,\""s + path + L"\""s);
}

void platform::show_in_file_browser(const core::file_path path)
{
	if (detail::agent_skips_opening(path.str())) return;
	run_explorer(to_shell_path(path));
}

void platform::show_in_file_browser(const core::folder_path path)
{
	if (detail::agent_skips_opening(path.text().sv())) return;
	run_explorer(to_shell_path(path));
}

int platform::display_frequency()
{
	DEVMODE dm = {};
	dm.dmSize = sizeof(DEVMODE);
	dm.dmDriverExtra = 0;

	if (EnumDisplaySettings(nullptr, ENUM_CURRENT_SETTINGS, &dm))
	{
		if (dm.dmDisplayFrequency > 0)
		{
			return dm.dmDisplayFrequency;
		}
	}

	return 30; // Guess
}

bool platform::memory_usage(memory_usage_t& result)
{
	PROCESS_MEMORY_COUNTERS_EX mem{};
	mem.cb = sizeof(mem);

	if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem)))
	{
		return false;
	}

	result.working_set = mem.WorkingSetSize;
	result.peak_working_set = mem.PeakWorkingSetSize;
	result.commit = mem.PrivateUsage;

	// Only QueryWorkingSet reports the per-page share state that separates private from shared.
	// The working set can grow between sizing the buffer and filling it, so the retry is bounded
	// rather than a loop that a busy process could keep alive.
	SYSTEM_INFO si{};
	GetSystemInfo(&si);
	const int64_t page_size = si.dwPageSize;
	std::vector<ULONG_PTR> pages(1u << 16);

	for (auto attempt = 0; attempt < 8; ++attempt)
	{
		if (QueryWorkingSet(GetCurrentProcess(), pages.data(), static_cast<DWORD>(pages.size() * sizeof(ULONG_PTR))))
		{
			const auto count = std::min(static_cast<size_t>(pages[0]), pages.size() - 1u);

			for (auto i = 1u; i <= count; ++i)
			{
				// PSAPI_WORKING_SET_BLOCK bit 8 is Shared.
				if (pages[i] & (1ull << 8)) result.shared_working_set += page_size;
				else result.private_working_set += page_size;
			}

			return true;
		}

		if (GetLastError() != ERROR_BAD_LENGTH) break;
		pages.resize(pages.size() * 2);
	}

	// The totals are still good even when the private/shared split is not.
	return true;
}

core::folder_path platform::temp_folder()
{
	wchar_t path[MAX_PATH + 1]{};
	const auto len = ::GetTempPath(MAX_PATH, path);

	// Zero means failure; a value above the buffer size means the path was not written at all.
	if (len == 0 || len > MAX_PATH)
	{
		return known_path(known_folder::app_cache_data);
	}

	return to_folder_path(path);
}

bool platform::browse_for_folder(core::folder_path& path)
{
	if (detail::agent_skips("a folder picker")) return false;
	const auto result = os::folder_dialog(reinterpret_cast<uintptr_t>(app_wnd()), platform::text().select_folder,
	                                      path.text());
	if (!result.accepted()) return false;
	path = core::folder_path(result.paths.front());
	return true;
}

std::wstring platform::dialog_default_extension(const std::string_view extension)
{
	return core::utf8_to_utf16(extension.starts_with('.') ? extension.substr(1) : extension);
}

uint32_t platform::dialog_filter_index(const std::vector<file_dialog_filter>& filters, const std::string_view path)
{
	std::vector<os::file_dialog_filter> os_filters;
	os_filters.reserve(filters.size());
	for (const auto& filter : filters) os_filters.push_back({filter.text, filter.extensions});
	return os::file_dialog_filter_index(os_filters, path);
}


bool platform::prompt_for_open_paths(std::vector<core::file_path>& paths,
                                     const std::vector<file_dialog_filter>& filters, const bool allow_multiple)
{
	if (detail::agent_skips("an open picker")) return false;
	std::vector<os::file_dialog_filter> os_filters;
	os_filters.reserve(filters.size());
	for (const auto& filter : filters) os_filters.push_back({filter.text, filter.extensions});

	const auto result = os::open_file_dialog(reinterpret_cast<uintptr_t>(app_wnd()), {}, os_filters, allow_multiple);
	if (!result.accepted()) return false;
	paths.clear();
	for (const auto& selected : result.paths) paths.emplace_back(selected);
	return !paths.empty();
}

bool platform::prompt_for_save_path(core::file_path& path, const std::vector<file_dialog_filter>& filters)
{
	if (detail::agent_skips("a save picker")) return false;
	std::vector<os::file_dialog_filter> os_filters;
	os_filters.reserve(filters.size());
	for (const auto& filter : filters) os_filters.push_back({filter.text, filter.extensions});

	const auto result = os::save_file_dialog(reinterpret_cast<uintptr_t>(app_wnd()), {}, path.pack(), os_filters);
	if (!result.accepted()) return false;
	path = core::file_path(result.paths.front());
	return true;
}

// autocrop
// https://github.com/rajbot/autocrop

// Scanning example
// https://microsoft.visualstudio.com/OS/_git/os?path=%2Fprintscan%2Fui%2FDocCenter%2FScan%2Fmainfrmscan.cpp&version=GBofficial%2Frsmaster&_a=contents

platform::scan_result platform::scan(const core::folder_path save_path)
{
	scan_result result;

	LONG num_files = 0;
	BSTR* file_paths = nullptr;
	ComPtr<IWiaItem2> pItem;

	// Create the device manager
	ComPtr<IWiaDevMgr2> pWiaDevMgr2;
	auto hr = CoCreateInstance(CLSID_WiaDevMgr2, nullptr, CLSCTX_LOCAL_SERVER,
	                           IID_PPV_ARGS(pWiaDevMgr2.GetAddressOf()));

	if (SUCCEEDED(hr))
	{
		// create a scan dialog and a select device UI
		const bstr_t folder(to_shell_path(save_path).c_str());
		const bstr_t name(L"scan");

		hr = pWiaDevMgr2->GetImageDlg(0, nullptr, app_wnd(), folder, name, &num_files, &file_paths, &pItem);

		if (SUCCEEDED(hr) && num_files > 0 && file_paths)
		{
			result.saved_file_path = to_file_path(file_paths[0]);
			result.success = true;
		}

		if (SUCCEEDED(hr) && num_files && file_paths)
		{
			for (auto i = 0; i < num_files; i++)
			{
				SysFreeString(file_paths[i]);
			}

			CoTaskMemFree(file_paths);
		}
	}

	if (FAILED(hr))
	{
		if (WIA_S_NO_DEVICE_AVAILABLE == hr)
		{
			result.error_message = platform::text().error_connect_scanner;
		}
		else
		{
			result.error_message = platform::text().error_scanner;
		}
	}

	return result;
}

static bool invoke_assoc(const ComPtr<IAssocHandler>& handler, const std::vector<core::file_path>& files,
                         const std::vector<core::folder_path>& folders)
{
	if (platform::detail::agent_skips_opening(
			std::format("an Open with handler, for {} files", files.size() + folders.size())))
		return false;

	const ComPtr<items_data_object> data = new items_data_object();
	data->cache(files, folders);

	// The invoker first, and the handler's own Invoke when the invoker cannot be made or will not run.
	// An invoker that could not even be created used to leave nothing tried at all while the command
	// reported that the application had opened.
	ComPtr<IAssocHandlerInvoker> invoker;

	if (SUCCEEDED(handler->CreateInvoker(data.Get(), &invoker)) && SUCCEEDED(invoker->Invoke()))
	{
		return true;
	}

	return SUCCEEDED(handler->Invoke(data.Get()));
}

std::vector<platform::open_with_entry> platform::assoc_handlers(const std::string_view ext)
{
	ComPtr<IEnumAssocHandlers> handle_enum;
	core::hash_map<std::string, open_with_entry, core::ihash, core::ieq> handlers;
	const auto w = core::utf8_to_utf16(ext);

	if (SUCCEEDED(SHAssocEnumHandlers(w.c_str(), ASSOC_FILTER_RECOMMENDED, &handle_enum)))
	{
		ComPtr<IAssocHandler> handler;
		ULONG received = 0;

		while (S_OK == handle_enum->Next(1, &handler, &received))
		{
			if (received == 0) break;
			LPWSTR name = nullptr;

			if (SUCCEEDED(handler->GetUIName(&name)))
			{
				auto&& h = handlers[core::utf16_to_utf8(name)];
				h.invoke =
					[handler](const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
				{
					return invoke_assoc(handler, files, folders);
				};
				h.weight += 1;
				CoTaskMemFree(name);
			}

			handler = nullptr;
		}
	}

	std::vector<open_with_entry> result;

	for (const auto& h : handlers)
	{
		open_with_entry e;
		e.name = h.first;
		e.invoke = h.second.invoke;
		e.weight = h.second.weight;
		result.emplace_back(e);
	}

	return result;
}

#ifndef WINSTORE

static std::wstring read_cert_name(const std::wstring& path)
{
	std::wstring result;

	HCERTSTORE store = nullptr;
	HCRYPTMSG msg = nullptr;

	if (CryptQueryObject(CERT_QUERY_OBJECT_FILE, path.c_str(), CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
	                     CERT_QUERY_FORMAT_FLAG_BINARY, 0, nullptr, nullptr, nullptr, &store, &msg, nullptr))
	{
		DWORD infoSize = 0;
		if (CryptMsgGetParam(msg, CMSG_SIGNER_CERT_INFO_PARAM, 0, nullptr, &infoSize))
		{
			const auto info = core::unique_alloc<CERT_INFO>(infoSize);

			if (info)
			{
				if (CryptMsgGetParam(msg, CMSG_SIGNER_CERT_INFO_PARAM, 0, info.get(), &infoSize))
				{
					const auto* const cert_context = CertFindCertificateInStore(store, X509_ASN_ENCODING, 0,
					                                                            CERT_FIND_SUBJECT_CERT, info.get(),
					                                                            nullptr);

					if (cert_context)
					{
						wchar_t sz[1024] = {};
						if (CertGetNameString(cert_context, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, sz, 1024) > 1)
						{
							result = sz;
						}

						CertFreeCertificateContext(cert_context);
					}
				}
			}
		}

		if (store) CertCloseStore(store, 0);
		if (msg) CryptMsgClose(msg);
	}

	return result;
}

// CRYPT_E_SECURITY_SETTINGS

static bool verify_package(const core::file_path path_in)
{
	constexpr std::string_view expected_signer = "Zachariah Walker";

	const auto path = platform::to_file_system_path(path_in);
	const auto cert_name = core::trim(core::utf16_to_utf8(read_cert_name(path)));

	// Pin updates to the author. A suffix match keeps certificate renewals working when the subject
	// carries a prefix such as "Open Source Developer Zachariah Walker", while a plain substring
	// match would also accept an unrelated signer whose name merely contains the author's name.
	const auto signer_matches = cert_name == expected_signer ||
	                            core::ends(cert_name, std::string(" ").append(expected_signer));

	if (!signer_matches) return false;

	WINTRUST_FILE_INFO FileData = {sizeof(WINTRUST_FILE_INFO)};
	FileData.pcwszFilePath = path.c_str();

	WINTRUST_DATA WinTrustData = {sizeof(WinTrustData)};
	WinTrustData.dwUIChoice = WTD_UI_NONE;
	WinTrustData.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
	WinTrustData.dwUnionChoice = WTD_CHOICE_FILE;
	WinTrustData.dwProvFlags = WTD_SAFER_FLAG | WTD_REVOCATION_CHECK_CHAIN;
	WinTrustData.pFile = &FileData;

	GUID WVTPolicyGUID = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	const auto status = WinVerifyTrust(app_wnd(), &WVTPolicyGUID, &WinTrustData);

	// Accept a valid signature even when the revocation status can't be reached
	// (offline or the CA endpoint is down), but reject a certificate that is
	// actually revoked.
	return status == ERROR_SUCCESS || status == CRYPT_E_REVOCATION_OFFLINE || status == CRYPT_E_NO_REVOCATION_CHECK;
}

void platform::download_and_verify(const std::string_view host, const std::string_view file_name,
                                   const std::function<void(core::file_path)>& complete)
{
	const auto download_path = known_path(known_folder::downloads).combine_file(file_name);

	web_request req;
	req.path = file_name;
	req.download_file_path = download_path;

	const auto con = connect_to_host(host);
	const auto response = send_request(con, req);

	if (response.status_code == 200 && verify_package(download_path))
	{
		complete(download_path);
	}
	else
	{
		complete({});
	}
}

platform::file_op_result platform::install(const core::file_path installer_path,
                                           const core::folder_path destination_folder, const bool silent,
                                           const bool run_app_after_install)
{
	auto command_line = L"\""s + to_shell_path(installer_path) + L"\""s;
	if (silent) command_line += L" /S"s;
	if (run_app_after_install) command_line += L" /RR";
	command_line += L" /D="s + to_shell_path(destination_folder);

	const auto is_verified = verify_package(installer_path);
	const auto success = is_verified && run_command_line(to_shell_path(installer_path), command_line);

	file_op_result result;

	if (success)
	{
		result.code = file_op_result_code::ok;
	}
	else if (!is_verified)
	{
		// last_os_error() would report an unrelated stale error - nothing failed at the OS level.
		result.error_message = std::format("{} is not correctly signed", installer_path.name());
	}
	else
	{
		result.error_message = last_os_error();
	}

	return result;
}

#endif

core::file_path platform::temp_file(const std::string_view ext, const core::folder_path folder)
{
	// Any thread can stage a temp file, and files are staged beside the user's own files, so the seed
	// is randomised per process (a tick-based seed repeats across instances started in the same tick)
	// and the counter is atomic so two callers are never handed the same name.
	static const uint64_t seed = std::bit_cast<uint64_t>(core::now()) ^
	                             (static_cast<uint64_t>(GetCurrentProcessId()) << 32) ^ GetTickCount64();
	static std::atomic<uint64_t> counter = seed;

	const auto base = folder.is_empty() ? temp_folder() : folder;
	core::file_path result;

	for (auto attempt = 0; attempt < 100; ++attempt)
	{
		const auto value = counter.fetch_add(1) + 1;

		auto name = std::format("{}_", core::app_file_stem());
		name += core::to_hex(std::bit_cast<const uint8_t*>(&value), 8);

		if (!core::is_empty(ext))
		{
			if (ext[0] != '.') name += '.';
			name += ext;
		}

		result = core::file_path(base, name);

		if (!platform::exists(result))
		{
			return result;
		}
	}

	core::log(__FUNCTION__, std::format("could not find an unused temp name in {}", base.text()));
	return result;
}

// The shell sets the desktop background, shows the properties sheet, prints and drives a scanner on every Windows.
bool platform::can_set_desktop_wallpaper()
{
	return true;
}

bool platform::can_show_file_properties()
{
	return true;
}

bool platform::can_print()
{
	return true;
}

bool platform::can_scan()
{
	return true;
}

void platform::set_desktop_wallpaper(const core::file_path path)
{
	const auto path_w = to_shell_path(path);

	// IDesktopWallpaper new windows 10 API
	ComPtr<IActiveDesktop> sAD;
	const auto hr = CoCreateInstance(CLSID_ActiveDesktop, nullptr, CLSCTX_ALL, IID_PPV_ARGS(sAD.GetAddressOf()));

	if (SUCCEEDED(hr))
	{
		constexpr WALLPAPEROPT options = {sizeof(WALLPAPEROPT), WPSTYLE_CENTER};
		sAD->SetWallpaper(path_w.c_str(), 0);
		sAD->SetWallpaperOptions(&options, 0);
		sAD->ApplyChanges(AD_APPLY_ALL);
	}

	SystemParametersInfo(SPI_SETDESKWALLPAPER, 0, (LPVOID)path_w.c_str(), SPIF_SENDCHANGE);
}

void platform::show_file_properties(const std::vector<core::file_path>& files,
                                    const std::vector<core::folder_path>& folders)
{
	if (detail::agent_skips("the file properties")) return;
	const ComPtr<items_data_object> p = new items_data_object();
	p->cache(files, folders);
	SHMultiFileProperties(p.Get(), 0);
}

HRESULT GetPIDLFromPath(const LPCWSTR pszPath, __out PIDLIST_ABSOLUTE* ppidl) noexcept
{
	return SHParseDisplayName(pszPath, nullptr, ppidl, 0, nullptr);
}

bool platform::has_burner()
{
	bool result = false;

	ComPtr<ICDBurn> spBurn;
	const auto hr = CoCreateInstance(CLSID_CDBurn, nullptr, CLSCTX_ALL, IID_PPV_ARGS(spBurn.GetAddressOf()));

	if (SUCCEEDED(hr))
	{
		BOOL has_default_burner = FALSE;

		if (SUCCEEDED(spBurn->HasRecordableDrive(&has_default_burner)))
		{
			result = has_default_burner != FALSE;
		}
	}

	return result;
}

bool platform::burn_to_cd(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
{
	if (detail::agent_skips("the disc burner")) return false;
	bool result = false;

	ComPtr<ICDBurn> spBurn;
	const auto hr = CoCreateInstance(CLSID_CDBurn, nullptr, CLSCTX_ALL, IID_PPV_ARGS(spBurn.GetAddressOf()));

	if (SUCCEEDED(hr))
	{
		WCHAR szDefaultBurnerPath[4];
		if (SUCCEEDED(spBurn->GetRecorderDriveLetter(szDefaultBurnerPath, std::size(szDefaultBurnerPath))))
		{
			PIDLIST_ABSOLUTE pidlBurner = nullptr;

			// Convert the path to a PIDL
			if (SUCCEEDED(GetPIDLFromPath(szDefaultBurnerPath, &pidlBurner)))
			{
				// Get the IShellFolder for that PIDL
				ComPtr<IShellFolder> spShellFolder;
				if (SUCCEEDED(SHBindToObject(nullptr, pidlBurner, nullptr, IID_PPV_ARGS(&spShellFolder))))
				{
					// Get the IDropTarget for that IShellFolder
					ComPtr<IDropTarget> spDropTarget;
					if (SUCCEEDED(spShellFolder->CreateViewObject(app_wnd(), IID_PPV_ARGS(&spDropTarget))))
					{
						const ComPtr<items_data_object> data = new items_data_object();
						data->cache(files, folders);

						constexpr POINTL pt = {0};
						DWORD dwEffect = DROPEFFECT_LINK | DROPEFFECT_MOVE | DROPEFFECT_COPY;

						if (SUCCEEDED(spDropTarget->DragEnter(data.Get(), MK_LBUTTON, pt, &dwEffect)))
						{
							result = SUCCEEDED(spDropTarget->Drop(data.Get(), MK_LBUTTON, pt, &dwEffect));
						}
					}
				}
			}
		}
	}

	return result;
}

void platform::print(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
{
	static constexpr CLSID CLSID_PrintPhotosDropTarget = {0x60fd46de,
	                                                      0xf830,
	                                                      0x4894,
	                                                      {0xa6, 0x28, 0x6f, 0xa8, 0x1b, 0xc0, 0x19, 0x0d}};

	ComPtr<IDropTarget> drop_target;

	if (SUCCEEDED(CoCreateInstance(CLSID_PrintPhotosDropTarget, nullptr, CLSCTX_INPROC_SERVER,
	                               IID_PPV_ARGS(drop_target.GetAddressOf()))))
	{
		const ComPtr<items_data_object> data = new items_data_object();
		data->cache(files, folders);

		constexpr POINTL pt = {0, 0};
		DWORD drop_effect = DROPEFFECT_LINK | DROPEFFECT_MOVE | DROPEFFECT_COPY;

		drop_target->DragEnter(data.Get(), MK_LBUTTON, pt, &drop_effect);
		drop_target->Drop(data.Get(), MK_LBUTTON, pt, &drop_effect);
	}
}

platform::clipboard_data_ptr platform::clipboard()
{
	ComPtr<IDataObject> pdo;

	// Fails while another process holds the clipboard; every accessor tolerates the resulting null object. Each
	// command refresh asks, so each distinct failure is logged once rather than on every refresh.
	if (const auto hr = OleGetClipboard(&pdo); FAILED(hr))
	{
		core::log_once(__FUNCTION__, std::format("OleGetClipboard failed: {:x}", static_cast<uint32_t>(hr)));
	}

	return std::make_shared<data_object_client>(pdo.Get());
}

bool platform::set_clipboard(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders,
                             clipboard_image_ptr image, const bool is_move)
{
	const ComPtr<items_data_object> p = new items_data_object();
	p->set_for_move(is_move);
	p->cache(files, folders);
	p->cache(std::move(image));
	const auto hr = OleSetClipboard(p.Get());
	if (FAILED(hr))
	{
		core::log(__FUNCTION__, std::format("OleSetClipboard failed: {:x}", static_cast<uint32_t>(hr)));
		return false;
	}
	return true;
}

std::string clipboard_safe_text(const std::string_view text)
{
	std::string result(text);

	for (auto& c : result)
	{
		if (static_cast<unsigned char>(c) < 32 && c != '\t' && c != '\n' && c != '\r')
		{
			c = '.';
		}
	}

	return result;
}

bool platform::set_clipboard(const std::string_view text)
{
	switch (os::write_clipboard_text(reinterpret_cast<uintptr_t>(app_wnd()), clipboard_safe_text(text)))
	{
	case os::clipboard_write::ok: return true;
	case os::clipboard_write::too_large: core::log(__FUNCTION__, "Text too large for clipboard"); break;
	case os::clipboard_write::alloc_failed: core::log(__FUNCTION__, "GlobalAlloc failed"); break;
	case os::clipboard_write::lock_failed: core::log(__FUNCTION__, "GlobalLock failed"); break;
	case os::clipboard_write::open_failed: core::log(__FUNCTION__, "OpenClipboard failed"); break;
	case os::clipboard_write::empty_failed: core::log(__FUNCTION__, "EmptyClipboard failed"); break;
	case os::clipboard_write::set_failed: core::log(__FUNCTION__, "SetClipboardData failed"); break;
	}

	return false;
}

std::optional<std::string> platform::clipboard_text()
{
	auto result = os::read_clipboard_text(reinterpret_cast<uintptr_t>(app_wnd()));

	if (!result.opened)
	{
		core::log(__FUNCTION__, "OpenClipboard failed");
		return std::nullopt;
	}

	return std::move(result.text);
}

platform::drop_effect platform::perform_drag(const std::any& frame_handle, const std::vector<core::file_path>& files,
                                             const std::vector<core::folder_path>& folders)
{
	const ComPtr<items_drop_source> source = new items_drop_source();
	const ComPtr<items_data_object> data = new items_data_object();
	data->cache(files, folders);

	DWORD result_effect = DROPEFFECT_NONE;
	const auto hr = DoDragDrop(data.Get(), source.Get(), DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK,
	                           &result_effect);
	::PostMessage(std::any_cast<HWND>(frame_handle), WM_LBUTTONUP, 0, 0);
	return DRAGDROP_S_DROP == hr ? to_drop_effect(result_effect) : drop_effect::none;
}

static platform::data_object_probe probe_drag_data_object_impl(items_data_object* data);

platform::clipboard_contract_probe platform::probe_clipboard_contracts()
{
	clipboard_contract_probe result;
	ComPtr<IEnumFORMATETC> formats;
	formats.Attach(new CEnumFORMATETCImpl({clipboard_formats::Drop, clipboard_formats::Bitmap}));
	FORMATETC first{};
	FORMATETC next{};
	ComPtr<IEnumFORMATETC> clone;
	result.clone_keeps_position = formats->Next(1, &first, nullptr) == S_OK && formats->Clone(&clone) == S_OK &&
	                              clone->Next(1, &next, nullptr) == S_OK && next.cfFormat == CF_BITMAP;

	formats->Reset();
	result.skip_to_end = formats->Skip(2) == S_OK && formats->Next(1, &next, nullptr) == S_FALSE;
	formats->Reset();
	result.skip_past_end = formats->Skip(ULONG_MAX) == S_FALSE && formats->Next(1, &next, nullptr) == S_FALSE;

	const ComPtr<items_data_object> data = new items_data_object();
	data->set_for_move(true);
	auto preferred = clipboard_formats::PDE;
	result.preferred_effect = data->QueryGetData(&preferred) == S_OK;
	preferred.tymed = TYMED_GDI;
	STGMEDIUM medium{};
	result.rejects_wrong_medium = data->QueryGetData(&preferred) == DV_E_TYMED &&
	                              data->GetData(&preferred, &medium) == DV_E_TYMED;
	return result;
}

platform::data_object_probe platform::probe_drag_data_object(const std::vector<core::file_path>& files,
                                                             const std::vector<core::folder_path>& folders)
{
	const ComPtr<items_data_object> data = new items_data_object();
	data->cache(files, folders);
	return probe_drag_data_object_impl(data.Get());
}

static platform::data_object_probe probe_drag_data_object_impl(items_data_object* const data)
{
	platform::data_object_probe result;

	// 1. Enumerate advertised formats, preserving the source's order of preference.
	ComPtr<IEnumFORMATETC> en;
	if (SUCCEEDED(data->EnumFormatEtc(DATADIR_GET, &en)) && en)
	{
		FORMATETC fmt{};
		while (en->Next(1, &fmt, nullptr) == S_OK)
		{
			const auto index = static_cast<int>(result.enum_formats.size());

			if (fmt.cfFormat == CF_HDROP) result.hdrop_enum_index = index;
			if (fmt.cfFormat == clipboard_formats::SHELLIDLIST) result.shell_id_list_enum_index = index;
			if (fmt.cfFormat == CF_BITMAP || fmt.cfFormat == CF_DIB || fmt.cfFormat == clipboard_formats::PNG)
			{
				result.image_formats.emplace_back(fmt.cfFormat);
				result.image_tymed.emplace_back(fmt.tymed);
			}

			result.enum_formats.emplace_back(fmt.cfFormat);
		}
	}

	// 2. Which file-bearing formats does the object claim to support.
	FORMATETC fmt_drop = clipboard_formats::Drop;
	FORMATETC fmt_ids = clipboard_formats::DropShellItems;
	result.advertises_hdrop = data->QueryGetData(&fmt_drop) == S_OK;
	result.advertises_shell_id_list = data->QueryGetData(&fmt_ids) == S_OK;

	FORMATETC fmt_bitmap = clipboard_formats::Bitmap;
	FORMATETC fmt_dib = clipboard_formats::Dib;
	FORMATETC fmt_png = clipboard_formats::Png;
	result.advertises_bitmap = data->QueryGetData(&fmt_bitmap) == S_OK;
	result.advertises_dib = data->QueryGetData(&fmt_dib) == S_OK;
	result.advertises_png = data->QueryGetData(&fmt_png) == S_OK;

	{
		STGMEDIUM medium{};
		if (data->GetData(&fmt_png, &medium) == S_OK && medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
		{
			const auto size = GlobalSize(medium.hGlobal);
			if (const auto* const bytes = static_cast<const uint8_t*>(GlobalLock(medium.hGlobal)))
			{
				result.png.assign(bytes, bytes + size);
				GlobalUnlock(medium.hGlobal);
			}
			ReleaseStgMedium(&medium);
		}
	}

	{
		STGMEDIUM medium{};
		if (data->GetData(&fmt_bitmap, &medium) == S_OK && medium.tymed == TYMED_GDI && medium.hBitmap)
		{
			result.bitmap_retrieved = true;
			result.bitmap_dimensions = bitmap_dimensions(medium.hBitmap);
			ReleaseStgMedium(&medium);
		}
	}

	{
		STGMEDIUM medium{};
		if (data->GetData(&fmt_dib, &medium) == S_OK && medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
		{
			result.dib_retrieved = true;
			result.dib_dimensions = dib_dimensions(medium.hGlobal);
			ReleaseStgMedium(&medium);
		}
	}

	// 3. CF_HDROP -> parse DROPFILES and count the files it resolves to.
	{
		STGMEDIUM medium{};
		FORMATETC fmt = clipboard_formats::Drop;
		if (data->GetData(&fmt, &medium) == S_OK && medium.hGlobal)
		{
			auto* const hdrop = static_cast<HDROP>(medium.hGlobal);
			const auto count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
			result.hdrop_count = static_cast<int>(count);

			for (UINT i = 0; i < count; ++i)
			{
				wchar_t path[MAX_PATH * 4] = {};
				if (DragQueryFileW(hdrop, i, path, std::size(path)))
				{
					result.hdrop_paths.emplace_back(path);
				}
			}

			ReleaseStgMedium(&medium);
		}
	}

	// 4. CFSTR_SHELLIDLIST -> parse the CIDA and resolve each PIDL back to a path.
	{
		STGMEDIUM medium{};
		FORMATETC fmt = clipboard_formats::DropShellItems;
		if (data->GetData(&fmt, &medium) == S_OK && medium.hGlobal)
		{
			if (auto* const pida = static_cast<LPIDA>(GlobalLock(medium.hGlobal)))
			{
				// The CIDA is a foreign buffer, so cidl and every offset are validated against the allocation.
				const auto cb = GlobalSize(medium.hGlobal);
				constexpr auto header = sizeof(UINT) * 2;

				if (cb >= header && pida->cidl <= (cb - header) / sizeof(UINT))
				{
					result.shell_id_list_count = static_cast<int>(pida->cidl);

					auto* const base = std::bit_cast<uint8_t*>(pida);

					if (pida->aoffset[0] < cb)
					{
						auto* const folder = std::bit_cast<PCIDLIST_ABSOLUTE>(base + pida->aoffset[0]);

						for (uint32_t i = 0; i < pida->cidl; ++i)
						{
							if (pida->aoffset[i + 1] >= cb) continue;

							auto* const child = std::bit_cast<PCUIDLIST_RELATIVE>(base + pida->aoffset[i + 1]);

							if (auto* const full = ILCombine(folder, child))
							{
								wchar_t path[MAX_PATH * 4] = {};
								if (SHGetPathFromIDListW(full, path))
								{
									result.shell_id_list_paths.emplace_back(path);
								}
								ILFree(full);
							}
						}
					}
				}

				GlobalUnlock(medium.hGlobal);
			}

			ReleaseStgMedium(&medium);
		}
	}

	return result;
}

platform::data_object_probe platform::probe_drag_data_object(const clipboard_image_ptr& image)
{
	const ComPtr<items_data_object> data = new items_data_object();
	data->cache(image);
	return probe_drag_data_object_impl(data.Get());
}

platform::clipboard_bitmap_ptr platform::probe_paste_bitmap(const clipboard_image_ptr& image)
{
	const ComPtr<items_data_object> data = new items_data_object();
	data->cache(image);
	data_object_client client(data.Get());
	return client.has_bitmap() ? client.capture_bitmap() : nullptr;
}

platform::file_op_result platform::probe_paste_image(const clipboard_image_ptr& image, const core::folder_path folder,
                                                     const std::string_view name, const bool as_png)
{
	const auto bitmap = probe_paste_bitmap(image);
	return bitmap ? bitmap->save(folder, name, as_png) : file_op_result{};
}

std::wstring platform::probe_shell_destination_w(const core::folder_path target)
{
	return shell_destination_multi_string(target);
}

std::string platform::probe_shell_destination_a(const core::folder_path target)
{
	return shell_destination_multi_string_a(target);
}

platform::shell_operation_probe platform::probe_shell_file_operation_w(const shell_file_operation_w_fn op)
{
	SHFILEOPSTRUCTW shfo{};
	shfo.pTo = L"target\0\0";
	shell_operation_probe result;
	result.result = perform_shell_file_operation(shfo, op);
	return result;
}

platform::shell_operation_probe platform::probe_shell_file_operation_a(const shell_file_operation_a_fn op)
{
	SHFILEOPSTRUCTA shfo{};
	shfo.pTo = "target\0\0";
	shell_operation_probe result;
	result.result = perform_shell_file_operation(shfo, op);
	return result;
}

platform::shell_operation_probe platform::probe_shell_delete_operation(const shell_file_operation_w_fn op,
                                                                       const bool allow_undo)
{
	SHFILEOPSTRUCTW shfo{};
	// pFrom is a list ended by an empty name: the literal's own terminator is the second NUL.
	constexpr wchar_t from[] = L"source\0";
	shfo.pFrom = from;
	shfo.wFunc = FO_DELETE;
	shfo.fFlags = shell_delete_flags(allow_undo ? delete_mode::recycle : delete_mode::permanent);

	shell_operation_probe result;
	result.flags = shfo.fFlags;
	result.result = perform_shell_file_operation(shfo, op);
	return result;
}

std::string platform::file_op_result::format_error(const std::string_view text, const std::string_view more_text) const
{
	std::string result;
	result = text;

	if (!more_text.empty())
	{
		core::join(result, more_text, "\n", false);
	}

	if (error_message.empty())
	{
		if (more_text.empty())
		{
			core::join(result, platform::text().error_unknown, "\n", false);
		}
	}
	else
	{
		core::join(result, error_message, "\n", false);
	}

	return result;
}

// Recycling that never becomes a delete: each item through its folder's transfer source, which recycles it or fails
// and never destroys it - where SHFileOperation, asked to recycle what it cannot, destroys it or asks to. Every item
// is found before any is recycled, so a name that is not there recycles nothing.
static platform::file_op_result recycle_only(const std::vector<core::file_path>& files,
                                             const std::vector<core::folder_path>& folders)
{
	const auto failed = [](const HRESULT hr, const std::string_view what)
	{
		return platform::file_op_result{platform::file_op_result_code::failed,
		                                std::format("{}: {}", what, format_os_error(static_cast<DWORD>(hr)))};
	};

	// COM for the shell's items, on a thread that has none of its own; one in the other apartment can use them too.
	const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	const core::scope_exit uninitialize([initialized]
	{
		if (SUCCEEDED(initialized)) CoUninitialize();
	});

	ComPtr<IShellItem> bin;
	if (const auto hr = SHCreateItemInKnownFolder(FOLDERID_RecycleBinFolder, 0, nullptr, IID_PPV_ARGS(&bin));
	    FAILED(hr) || !bin)
		return failed(hr, "The Recycle Bin is not available");

	struct pending_item
	{
		ComPtr<IShellItem> item;
		ComPtr<ITransferSource> source;
	};

	std::vector<std::wstring> paths;
	paths.reserve(files.size() + folders.size());
	for (const auto& file : files) paths.push_back(platform::to_shell_path(file));
	for (const auto& folder : folders) paths.push_back(platform::to_shell_path(folder));

	std::vector<pending_item> pending;
	pending.reserve(paths.size());
	for (const auto& path : paths)
	{
		pending_item next;
		auto hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&next.item));
		SFGAOF attributes = 0;
		if (SUCCEEDED(hr) && next.item->GetAttributes(SFGAO_FILESYSTEM, &attributes) != S_OK) hr = E_INVALIDARG;
		if (FAILED(hr) || !next.item) return failed(hr, std::format("{} cannot be found", core::utf16_to_utf8(path)));

		ComPtr<IShellItem> parent;
		hr = next.item->GetParent(&parent);
		if (SUCCEEDED(hr) && parent) hr = parent->BindToHandler(nullptr, BHID_Transfer, IID_PPV_ARGS(&next.source));
		if (FAILED(hr) || !next.source) return failed(hr, std::format("{} cannot be recycled", core::utf16_to_utf8(path)));
		pending.push_back(std::move(next));
	}

	for (size_t i = 0; i < pending.size(); ++i)
	{
		ComPtr<IShellItem> recycled;
		const auto hr = pending[i].source->RecycleItem(pending[i].item.Get(), bin.Get(), TSF_NORMAL, &recycled);
		if (FAILED(hr) || !recycled)
			return failed(FAILED(hr) ? hr : E_FAIL, std::format("{} cannot be recycled", core::utf16_to_utf8(paths[i])));
	}
	return {platform::file_op_result_code::ok};
}

platform::file_op_result platform::delete_items(const std::vector<core::file_path>& files,
                                                const std::vector<core::folder_path>& folders, const delete_mode mode)
{
	if (mode == delete_mode::recycle_only) return recycle_only(files, folders);

	const auto paths = all_file_system_paths(files, folders);

	SHFILEOPSTRUCT shfo = {};
	shfo.hwnd = app_wnd();
	shfo.pFrom = paths.c_str();
	shfo.wFunc = FO_DELETE;
	shfo.fFlags = shell_delete_flags(mode);

	return perform_shell_file_operation(shfo);
}

// Files deleted from network locations bypass the Recycle Bin, including when
// the share is exposed through a mapped drive letter.
static bool fs_path_is_network(std::wstring_view w)
{
	if (w.starts_with(L"\\\\?\\UNC\\")) return true;   // extended-length UNC prefix
	if (w.starts_with(L"\\\\?\\")) w.remove_prefix(4); // strip extended-length prefix

	// A UNC path begins with two path separators (\\server\share).
	if (w.size() >= 2 && (w[0] == L'\\' || w[0] == L'/') && (w[1] == L'\\' || w[1] == L'/'))
	{
		return true;
	}

	if (w.size() >= 3 && w[1] == L':' && (w[2] == L'\\' || w[2] == L'/'))
	{
		const wchar_t root[]{w[0], L':', L'\\', L'\0'};
		if (GetDriveTypeW(root) == DRIVE_REMOTE) return true;
	}

	return false;
}

static bool fs_path_can_recycle(const std::wstring_view w)
{
	return !fs_path_is_network(w);
}

bool platform::is_network_location(const core::folder_path folder)
{
	return fs_path_is_network(to_file_system_path(folder));
}

bool platform::can_recycle(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
{
	for (const auto& f : files)
	{
		if (!fs_path_can_recycle(to_file_system_path(f))) return false;
	}

	for (const auto& f : folders)
	{
		if (!fs_path_can_recycle(to_file_system_path(f))) return false;
	}

	return true;
}

std::string_view platform::wastebasket_name()
{
	return "Recycle Bin";
}

platform::file_op_result platform::move_or_copy(const std::vector<core::file_path>& files,
                                                const std::vector<core::folder_path>& folders,
                                                const core::folder_path target, const bool is_move,
                                                const bool replace_existing)
{
	const auto paths = all_file_system_paths(files, folders);
	const auto to = shell_destination_multi_string(target);

	// Auto-rename is the default because it cannot destroy anything. Replace is only reached when the
	// caller has already named the colliding files and had the overwrite confirmed, so the shell must
	// not ask a second time in its own vocabulary.
	const FILEOP_FLAGS flags = replace_existing
	                               ? static_cast<FILEOP_FLAGS>(FOF_NOCONFIRMATION)
	                               : static_cast<FILEOP_FLAGS>(FOF_RENAMEONCOLLISION | FOF_WANTMAPPINGHANDLE);

	SHFILEOPSTRUCT shfo = {app_wnd(),     static_cast<uint32_t>(is_move ? FO_MOVE : FO_COPY),
	                       paths.c_str(), to.c_str(),
	                       flags,         0,
	                       nullptr,       nullptr};

	auto result = perform_shell_file_operation(shfo);
	std::vector<std::pair<std::wstring, std::wstring>> name_mappings;
	const auto* mappings = std::bit_cast<HANDLETOMAPPINGSW*>(shfo.hNameMappings);

	if (mappings)
	{
		name_mappings.reserve(mappings->uNumberOfMappings);
		for (auto i = 0u; i < mappings->uNumberOfMappings; ++i)
		{
			const auto& mapping = mappings->lpSHNameMapping[i];
			name_mappings.emplace_back(mapping.pszOldPath, mapping.pszNewPath);
		}
	}

	SHFreeNameMappings(shfo.hNameMappings);

	if (result.success())
	{
		const auto mapped_name = [&name_mappings](const std::wstring& source_path)
		{
			auto found = std::ranges::find_if(name_mappings, [&source_path](const auto& mapping)
			{ return _wcsicmp(mapping.first.c_str(), source_path.c_str()) == 0; });

			if (found == name_mappings.end())
			{
				const auto separator = source_path.find_last_of(L"\\/");
				const auto source_name = source_path.c_str() +
				                         (separator == std::wstring::npos ? std::wstring::size_type{} : separator + 1);
				found = std::ranges::find_if(name_mappings, [source_name](const auto& mapping)
				{
					const auto mapping_separator = mapping.first.find_last_of(L"\\/");
					const auto mapping_name = mapping.first.c_str() + (mapping_separator == std::wstring::npos
					                                                       ? std::wstring::size_type{}
					                                                       : mapping_separator + 1);
					return _wcsicmp(mapping_name, source_name) == 0;
				});
			}

			if (found == name_mappings.end()) return std::wstring{};
			auto result = std::move(found->second);
			name_mappings.erase(found);
			return result;
		};
		const auto mapped_path = [&mapped_name](const core::file_path source, const core::file_path requested)
		{
			auto mapped = mapped_name(core::utf8_to_utf16(source.pack()));
			if (mapped.empty()) mapped = mapped_name(core::utf8_to_utf16(requested.pack()));
			return mapped.empty() ? requested : core::file_path(core::utf16_to_utf8(mapped));
		};
		const auto mapped_folder = [&mapped_name](const core::folder_path source, const core::folder_path requested)
		{
			auto mapped = mapped_name(core::utf8_to_utf16(source.text()));
			if (mapped.empty()) mapped = mapped_name(core::utf8_to_utf16(requested.text()));
			return mapped.empty() ? requested : core::folder_path(core::utf16_to_utf8(mapped));
		};

		for (const auto& file : files)
		{
			const auto requested = target.combine_file(file.name());
			result.created_files.files.emplace_back(mapped_path(file, requested));
		}

		for (const auto& folder : folders)
		{
			const auto requested = target.combine(folder.name());
			result.created_files.folders.emplace_back(mapped_folder(folder, requested));
		}
	}

	return result;
}

static uint64_t fs_to_i64(const DWORD nFileSizeHigh, const DWORD nFileSizeLow)
{
	return static_cast<__int64>(nFileSizeHigh) << 32 | nFileSizeLow;
}

static __forceinline void populate_file_attributes(platform::file_attributes_t& fi,
                                                   const WIN32_FILE_ATTRIBUTE_DATA& fad)
{
	fi.presence = platform::file_presence::found;
	fi.created = ft_to_ts(fad.ftCreationTime);
	fi.modified = ft_to_ts(fad.ftLastWriteTime);
	fi.size = fs_to_i64(fad.nFileSizeHigh, fad.nFileSizeLow);
	fi.is_readonly = 0 != (fad.dwFileAttributes & FILE_ATTRIBUTE_READONLY);
	fi.is_hidden = 0 != (fad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN);
	fi.is_offline = 0 != is_offline_attribute(fad.dwFileAttributes);
}

static __forceinline void populate_file_attributes(platform::file_attributes_t& fi, const WIN32_FIND_DATA& fad)
{
	fi.presence = platform::file_presence::found;
	fi.created = ft_to_ts(fad.ftCreationTime);
	fi.modified = ft_to_ts(fad.ftLastWriteTime);
	fi.size = fs_to_i64(fad.nFileSizeHigh, fad.nFileSizeLow);
	fi.is_readonly = 0 != (fad.dwFileAttributes & FILE_ATTRIBUTE_READONLY);
	fi.is_hidden = 0 != (fad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN);
	fi.is_offline = 0 != is_offline_attribute(fad.dwFileAttributes);
}

platform::file_attributes_t platform::file_attributes(const core::file_path path)
{
	const auto source = os::query_file(path.pack());
	file_attributes_t result;
	result.presence = static_cast<file_presence>(source.presence);
	result.is_readonly = source.readonly;
	result.is_hidden = source.hidden;
	result.is_offline = source.offline;
	result.is_reparse = source.reparse;
	result.modified = source.modified;
	result.created = source.created;
	result.size = source.size;
	result.identity.volume = source.identity.volume;
	result.identity.index = source.identity.index;
	result.identity.valid = source.identity.valid;
	return result;
}

platform::file_attributes_t platform::file_attributes(const core::folder_path path)
{
	const auto source = os::query_file(path.text());
	file_attributes_t result;
	result.presence = static_cast<file_presence>(source.presence);
	result.is_readonly = source.readonly;
	result.is_hidden = source.hidden;
	result.is_offline = source.offline;
	result.is_reparse = source.reparse;
	result.modified = source.modified;
	result.created = source.created;
	result.size = source.size;
	result.identity.volume = source.identity.volume;
	result.identity.index = source.identity.index;
	result.identity.valid = source.identity.valid;
	return result;
}

std::vector<platform::folder_info> platform::select_folders(const core::item_selector& selector, const bool show_hidden)
{
	std::vector<folder_info> results;

	if (!selector.is_recursive())
	{
		WIN32_FIND_DATA fd;

		const auto root_folder = selector.folder();
		const auto root_path = to_file_system_path(root_folder);
		const auto file_search_path = root_path + L"\\*.*"s;
		auto* const files = FindFirstFileEx(file_search_path.c_str(), FindExInfoBasic, &fd,
		                                    FindExSearchLimitToDirectories, nullptr, FIND_FIRST_EX_LARGE_FETCH);

		if (files != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (is_folder(fd.dwFileAttributes))
				{
					if (can_show_file_or_folder(fd.cFileName, fd.dwFileAttributes, show_hidden))
					{
						folder_info i;
						i.name = core::cache(core::utf16_to_utf8(fd.cFileName));
						populate_file_attributes(i.attributes, fd);
						results.emplace_back(i);
					}
				}
			} while (FindNextFile(files, &fd) != 0);

			FindClose(files);
		}
	}

	return results;
}

static core::count_and_size calc_folder_summary_impl(const std::wstring& root_path, const bool show_hidden,
                                                     const core::cancel_token& token)
{
	core::count_and_size result;
	WIN32_FIND_DATA fd;

	std::vector<std::wstring> folder_paths = {root_path};

	while (!folder_paths.empty())
	{
		const auto path = folder_paths.back();
		folder_paths.pop_back();

		const auto find_path = path + L"\\*.*"s;
		auto* const files = FindFirstFileEx(find_path.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
		                                    FIND_FIRST_EX_LARGE_FETCH);

		if (files != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (token.is_cancelled())
				{
					FindClose(files);
					return {};
				}

				if (is_folder(fd.dwFileAttributes))
				{
					if (can_descend_into_folder(fd.cFileName, fd.dwFileAttributes, show_hidden))
					{
						auto child_path = path;
						child_path += '\\';
						child_path += fd.cFileName;
						folder_paths.emplace_back(child_path);
					}
				}
				else
				{
					if (can_show_file(fd.cFileName, fd.dwFileAttributes, show_hidden))
					{
						++result.count;
						result.size += core::file_size(fs_to_i64(fd.nFileSizeHigh, fd.nFileSizeLow));
					}
				}
			} while (FindNextFile(files, &fd) != 0 && !token.is_cancelled());

			FindClose(files);
		}
	}

	return result;
}

core::count_and_size platform::calc_folder_summary(const core::folder_path folder, const bool show_hidden,
                                                   const core::cancel_token& token)
{
	const auto root_path = to_file_system_path(folder);
	return calc_folder_summary_impl(root_path, show_hidden, token);
}

// ERROR_PATH_NOT_FOUND is also what an ejected volume or a dropped network mapping reports, so a
// folder only counts as deleted while its parent is still enumerable.
static bool parent_folder_is_available(const core::folder_path folder)
{
	if (folder.is_root())
	{
		return false;
	}

	const auto attributes = GetFileAttributesW(platform::to_file_system_path(folder.parent()).c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

platform::folder_contents platform::iterate_file_items(const core::folder_path folder, bool show_hidden)
{
	if (!core::is_server(folder.text()))
	{
		const auto source = os::enumerate_files(folder.text(), show_hidden);
		folder_contents results;
		results.files.reserve(source.entries.size());
		results.folders.reserve(source.entries.size());
		for (const auto& entry : source.entries)
		{
			if (entry.attributes.directory)
			{
				folder_info item;
				item.name = core::cache(entry.name);
				item.attributes.presence = static_cast<file_presence>(entry.attributes.presence);
				item.attributes.is_readonly = entry.attributes.readonly;
				item.attributes.is_hidden = entry.attributes.hidden;
				item.attributes.is_offline = entry.attributes.offline;
				item.attributes.is_reparse = entry.attributes.reparse;
				item.attributes.modified = entry.attributes.modified;
				item.attributes.created = entry.attributes.created;
				item.attributes.size = entry.attributes.size;
				item.attributes.identity.volume = entry.attributes.identity.volume;
				item.attributes.identity.index = entry.attributes.identity.index;
				item.attributes.identity.valid = entry.attributes.identity.valid;
				item.can_recurse = entry.can_recurse;
				results.folders.push_back(item);
			}
			else
			{
				file_info item;
				item.folder = folder;
				item.name = core::cache(entry.name);
				item.attributes.presence = static_cast<file_presence>(entry.attributes.presence);
				item.attributes.is_readonly = entry.attributes.readonly;
				item.attributes.is_hidden = entry.attributes.hidden;
				item.attributes.is_offline = entry.attributes.offline;
				item.attributes.is_reparse = entry.attributes.reparse;
				item.attributes.modified = entry.attributes.modified;
				item.attributes.created = entry.attributes.created;
				item.attributes.size = entry.attributes.size;
				item.attributes.identity.volume = entry.attributes.identity.volume;
				item.attributes.identity.index = entry.attributes.identity.index;
				item.attributes.identity.valid = entry.attributes.identity.valid;
				if (test_offline_predicate && test_offline_predicate(folder.combine_file(item.name)))
					item.attributes.is_offline = true;
				results.files.push_back(item);
			}
		}

		if (source.success)
		{
			results.success = true;
		}
		else if ((source.error == ERROR_FILE_NOT_FOUND || source.error == ERROR_PATH_NOT_FOUND) &&
		         parent_folder_is_available(folder))
		{
			results.success = true;
		}
		else
		{
			core::log(__FUNCTION__, std::format("enumeration of {} failed: {}", folder.text(), source.error));
			results.files.clear();
			results.folders.clear();
		}
		return results;
	}

	folder_contents results;
	WIN32_FIND_DATA fd;

	const auto root_path = to_file_system_path(folder);
	const auto file_search_path = root_path + L"\\*.*"s;
	auto* const files = FindFirstFileEx(file_search_path.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
	                                    FIND_FIRST_EX_LARGE_FETCH);

	// Read before the allocations below, which are not required to preserve the thread last error.
	const auto enumerate_error = GetLastError();

	results.files.reserve(256);
	results.folders.reserve(64);

	if (files != INVALID_HANDLE_VALUE)
	{
		do
		{
			if (is_folder(fd.dwFileAttributes))
			{
				if (can_show_file_or_folder(fd.cFileName, fd.dwFileAttributes, show_hidden))
				{
					folder_info i;
					i.name = core::cache(core::utf16_to_utf8(fd.cFileName));
					populate_file_attributes(i.attributes, fd);
					results.folders.emplace_back(i);
				}
			}
			else
			{
				if (can_show_file(fd.cFileName, fd.dwFileAttributes, show_hidden))
				{
					file_info i;
					i.folder = folder;
					i.name = core::cache(core::utf16_to_utf8(fd.cFileName));
					populate_file_attributes(i.attributes, fd);

					if (test_offline_predicate && test_offline_predicate(folder.combine_file(i.name)))
					{
						i.attributes.is_offline = true;
					}

					results.files.emplace_back(i);
				}
			}
		} while (FindNextFile(files, &fd) != 0);

		// The loop ends on any failure, not only on the end of the listing. A share that dropped
		// mid-enumeration would otherwise report a short listing as a complete one, and the index
		// expires every entry a complete listing did not mention.
		const auto walk_error = GetLastError();

		FindClose(files);

		if (walk_error == ERROR_NO_MORE_FILES)
		{
			results.success = true;
		}
		else
		{
			core::log(__FUNCTION__, std::format("enumeration of {} failed: {}", folder.text(), walk_error));
			results.files.clear();
			results.folders.clear();
		}
	}
	else if (core::is_server(folder.text()))
	{
		NET_API_STATUS res;
		auto path = to_file_system_path(folder);
		DWORD resume = 0;

		do // begin do
		{
			PSHARE_INFO_1 BufPtr = nullptr;
			DWORD er = 0, tr = 0;
			res = NetShareEnum(const_cast<wchar_t*>(path.c_str()), 1, std::bit_cast<LPBYTE*>(&BufPtr),
			                   MAX_PREFERRED_LENGTH, &er, &tr, &resume);
			const core::scope_exit free_shares([BufPtr]
			{
				if (BufPtr) NetApiBufferFree(BufPtr);
			});

			if (res == ERROR_SUCCESS || res == ERROR_MORE_DATA)
			{
				auto* p = BufPtr;

				for (auto i = 1u; i <= er; i++)
				{
					if (STYPE_DISKTREE == p->shi1_type)
					{
						folder_info info;
						info.name = core::cache(core::utf16_to_utf8(p->shi1_netname));
						info.attributes.presence = file_presence::found;
						info.attributes.is_readonly = true;
						results.folders.emplace_back(info);
					}

					p++;
				}
			}
		} while (res == ERROR_MORE_DATA);
		results.success = res == ERROR_SUCCESS;
		if (!results.success)
		{
			results.folders.clear();
			core::log(__FUNCTION__, std::format("Share enumeration of {} failed: {}", folder.text(), res));
		}
	}
	else if (enumerate_error == ERROR_FILE_NOT_FOUND ||
	         (enumerate_error == ERROR_PATH_NOT_FOUND && parent_folder_is_available(folder)))
	{
		// The folder is genuinely gone, so an empty listing is the truth. Every other failure
		// (offline volume, denied access, network drop) leaves success false so callers keep
		// what they already know instead of treating the folder as emptied.
		results.success = true;
	}

	return results;
}

std::vector<platform::file_info> platform::select_files(const core::item_selector& selector, const bool show_hidden)
{
	std::vector<file_info> results;

	const auto recursive = selector.is_recursive();
	const auto has_wild = selector.has_wildcard();

	WIN32_FIND_DATA fd;

	const auto root_folder = selector.folder();
	std::deque<core::folder_path> folders = {root_folder};

	while (!folders.empty())
	{
		const auto current_folder = folders.back();
		folders.pop_back();

		auto root_path = to_file_system_path(current_folder);
		auto file_search_path = root_path + L"\\*.*"s;
		auto* const files = FindFirstFileEx(file_search_path.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
		                                    nullptr, FIND_FIRST_EX_LARGE_FETCH);

		if (files != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (is_folder(fd.dwFileAttributes))
				{
					if (recursive && can_descend_into_folder(fd.cFileName, fd.dwFileAttributes, show_hidden))
					{
						folders.emplace_back(current_folder.combine(core::utf16_to_utf8(fd.cFileName)));
					}
				}
				else
				{
					if (can_show_file_or_folder(fd.cFileName, fd.dwFileAttributes, show_hidden))
					{
						const auto name = core::utf16_to_utf8(fd.cFileName);

						if (!has_wild || core::wildcard_icmp(name, selector.wildcard()))
						{
							file_info i;
							i.folder = current_folder;
							i.name = core::cache(name);
							populate_file_attributes(i.attributes, fd);
							results.emplace_back(i);
						}
					}
				}
			} while (FindNextFile(files, &fd) != 0);

			FindClose(files);
		}
	}

	return results;
}

platform::file_op_result platform::write_shell_tags(const core::file_path path, const std::vector<std::string>& tags)
{
	const auto fail = [](const std::string_view step, const HRESULT hr)
	{
		return file_op_result{file_op_result_code::failed,
		                      std::format("{} failed: {}", step, format_os_error(static_cast<DWORD>(hr)))};
	};

	ComPtr<IPropertyStore> propStore;
	const auto w = to_shell_path(path);
	HRESULT hr = SHGetPropertyStoreFromParsingName(w.c_str(), nullptr, GPS_READWRITE, IID_PPV_ARGS(&propStore));

	if (FAILED(hr)) return fail("SHGetPropertyStoreFromParsingName"sv, hr);

	PROPVARIANT propVar;
	PropVariantInit(&propVar);

	if (tags.empty())
	{
		propVar.vt = VT_EMPTY;
	}
	else
	{
		std::vector<std::wstring> wide_tags;
		wide_tags.reserve(tags.size());
		for (const auto& t : tags) wide_tags.emplace_back(core::utf8_to_utf16(t));

		std::vector<PCWSTR> ptrs;
		ptrs.reserve(wide_tags.size());
		for (const auto& wt : wide_tags) ptrs.push_back(wt.c_str());

		hr = InitPropVariantFromStringVector(ptrs.data(), static_cast<ULONG>(ptrs.size()), &propVar);

		if (FAILED(hr)) return fail("InitPropVariantFromStringVector"sv, hr);
	}

	hr = propStore->SetValue(PKEY_Keywords, propVar);
	PropVariantClear(&propVar);

	if (FAILED(hr)) return fail("IPropertyStore::SetValue"sv, hr);

	hr = propStore->Commit();

	if (FAILED(hr)) return fail("IPropertyStore::Commit"sv, hr);

	return {file_op_result_code::ok};
}

platform::metadata_result platform::read_shell_metadata(const core::file_path path)
{
	metadata_result result;

	ComPtr<IPropertyStore> propStore;
	const auto w = to_shell_path(path);
	HRESULT hr = SHGetPropertyStoreFromParsingName(w.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&propStore));

	if (FAILED(hr)) return result;

	PROPVARIANT propVar;
	PropVariantInit(&propVar);

	if (SUCCEEDED(propStore->GetValue(PKEY_Keywords, &propVar)))
	{
		if (propVar.vt == (VT_VECTOR | VT_LPWSTR))
		{
			for (ULONG i = 0; i < propVar.calpwstr.cElems; ++i)
			{
				result.tags.emplace_back(core::utf16_to_utf8(propVar.calpwstr.pElems[i]));
			}
		}
		PropVariantClear(&propVar);
	}

	PropVariantInit(&propVar);
	if (SUCCEEDED(propStore->GetValue(PKEY_Title, &propVar)))
	{
		if (propVar.vt == VT_LPWSTR && propVar.pwszVal)
		{
			result.title = core::utf16_to_utf8(propVar.pwszVal);
		}
		PropVariantClear(&propVar);
	}

	PropVariantInit(&propVar);
	if (SUCCEEDED(propStore->GetValue(PKEY_Rating, &propVar)))
	{
		if (propVar.vt == VT_UI4)
		{
			result.rating = static_cast<int>(propVar.ulVal);
		}
		PropVariantClear(&propVar);
	}

	return result;
}
